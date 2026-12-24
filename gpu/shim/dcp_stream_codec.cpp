// SPDX-License-Identifier: GPL-2.0-or-later
#include "dcp_stream_codec.h"
#include "online/stream_protocol.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#ifdef _WIN32
#include <objbase.h>
#endif

namespace DcpStreamCodec {
namespace {

struct Backend {
    const char* name;
    AVHWDeviceType upload; // AV_HWDEVICE_TYPE_NONE: the encoder takes NV12 from system memory
};

// Hardware first, x264 last. Media Foundation's software encoder buffers ~16 frames and is never used.
#ifdef _WIN32
constexpr Backend kEncoders[] = {
    {"h264_nvenc", AV_HWDEVICE_TYPE_NONE},
    {"h264_amf", AV_HWDEVICE_TYPE_NONE},
    {"h264_mf", AV_HWDEVICE_TYPE_NONE},
    {"libx264", AV_HWDEVICE_TYPE_NONE},
};
constexpr AVHWDeviceType kDecodeDevice = AV_HWDEVICE_TYPE_D3D11VA;
#elif defined(__ANDROID__)
// The device's MediaCodec H.264 encoder through the NDK, then x264 when no hardware encoder proves itself.
constexpr Backend kEncoders[] = {
    {"h264_mediacodec", AV_HWDEVICE_TYPE_NONE},
    {"libx264", AV_HWDEVICE_TYPE_NONE},
};
// Not in the Android FFmpeg: the hardware attempt fails and guests decode in software, as before.
constexpr AVHWDeviceType kDecodeDevice = AV_HWDEVICE_TYPE_VAAPI;
#else
constexpr Backend kEncoders[] = {
    {"h264_nvenc", AV_HWDEVICE_TYPE_NONE},
    {"h264_vaapi", AV_HWDEVICE_TYPE_VAAPI},
    {"libx264", AV_HWDEVICE_TYPE_NONE},
};
constexpr AVHWDeviceType kDecodeDevice = AV_HWDEVICE_TYPE_VAAPI;
#endif

bool IsSoftware(const Backend& backend) {
    return std::strcmp(backend.name, "libx264") == 0;
}

using Clock = std::chrono::steady_clock;

double Millis(Clock::time_point from, Clock::time_point to) {
    return std::chrono::duration<double, std::milli>(to - from).count();
}

std::string ErrorText(int code) {
    char text[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, text, sizeof(text));
    return text;
}

void SetOption(AVCodecContext* context, const char* name, const char* value) {
    av_opt_set(context->priv_data, name, value, 0);
}

void LowLatencyOptions(AVCodecContext* context, const Backend& backend) {
    const std::string name = backend.name;
    if (name == "h264_nvenc") {
        SetOption(context, "preset", "p3");
        SetOption(context, "tune", "ull");
        SetOption(context, "profile", "high");
        SetOption(context, "zerolatency", "1");
        SetOption(context, "rc", "cbr");
        SetOption(context, "delay", "0");
        SetOption(context, "forced-idr", "1");
    } else if (name == "h264_amf") {
        SetOption(context, "usage", "ultralowlatency");
        SetOption(context, "quality", "balanced");
        SetOption(context, "profile", "high");
        SetOption(context, "rc", "cbr");
        SetOption(context, "forced_idr", "1");
    } else if (name == "h264_mf") {
        SetOption(context, "rate_control", "cbr");
        SetOption(context, "scenario", "display_remoting");
        SetOption(context, "hw_encoding", "1");
    } else if (name == "h264_vaapi") {
        SetOption(context, "rc_mode", "CBR");
        SetOption(context, "profile", "high");
        SetOption(context, "async_depth", "1");
    } else if (name == "h264_mediacodec") {
        // NDK AMediaCodec (FFmpeg has no JavaVM here). VBR is the one rate mode every Android encoder must offer.
        SetOption(context, "ndk_codec", "1");
        SetOption(context, "bitrate_mode", "vbr");
        SetOption(context, "operating_rate", std::to_string(context->framerate.num).c_str());
        // Whole seconds only: the recovery point when no key frame is asked for.
        context->gop_size = context->framerate.num;
    } else if (name == "libx264") {
        // zerolatency: no lookahead, no B-frames, sliced threads that add no frame of delay.
        SetOption(context, "preset", "ultrafast");
        SetOption(context, "tune", "zerolatency");
        SetOption(context, "forced-idr", "1");
        context->thread_count = 4;
    }
}

bool HasNal(const std::vector<uint8_t>& data, int type) {
    for (size_t i = 0; i + 4 < data.size(); ++i) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1 && (data[i + 3] & 0x1f) == type) return true;
    }
    return false;
}

// The SPS and PPS NAL units of an Annex B access unit, with their start codes.
std::vector<uint8_t> ParameterSets(const std::vector<uint8_t>& data) {
    std::vector<uint8_t> sets;
    size_t start = 0;
    int type = -1;
    const auto keep = [&](size_t end) {
        if (type == 7 || type == 8) sets.insert(sets.end(), data.begin() + start, data.begin() + end);
    };
    for (size_t i = 0; i + 3 < data.size(); ++i) {
        if (data[i] != 0 || data[i + 1] != 0 || data[i + 2] != 1) continue;
        const size_t begin = i > 0 && data[i - 1] == 0 ? i - 1 : i;
        keep(begin);
        start = begin;
        type = data[i + 3] & 0x1f;
        i += 2;
    }
    keep(data.size());
    return sets;
}

} // namespace

std::vector<std::string> EncoderCandidates() {
    std::vector<std::string> names;
    for (const Backend& backend : kEncoders) {
        if (avcodec_find_encoder_by_name(backend.name)) names.emplace_back(backend.name);
    }
    return names;
}

// FFmpeg's MediaCodec encoder ignores a requested key frame; only a new codec is certain to begin with one.
bool RenewsForKey(const Backend& backend) {
    return std::string_view(backend.name) == "h264_mediacodec";
}
constexpr int kRenewGapFrames = 20;

struct Encoder::Impl {
    const Backend* backend = nullptr;
    AVCodecContext* context = nullptr;
    AVBufferRef* device = nullptr;
    AVBufferRef* frames = nullptr;
    SwsContext* scaler = nullptr;
    SwsContext* scaler_rgba = nullptr;
    AVFrame* frame = nullptr;
    AVFrame* upload = nullptr;
    AVPacket* packet = nullptr;
    std::string name;
    bool hardware = false;
    bool pending_key = false;
    int since_key = 0;
    // How long Run waits for this frame's packet: MediaCodec output is only polled, never awaited, by FFmpeg.
    double output_wait_ms = 0;
    std::vector<uint8_t> parameter_sets;
    std::vector<Attempt> attempts;
    int width = 0;
    int height = 0;
    int fps = 0;
    int kbps = 0;
    int64_t pts = 0;
    double convert_ms = 0;
    double upload_ms = 0;
    double codec_ms = 0;

    void Release() {
        avcodec_free_context(&context);
        av_buffer_unref(&frames);
        av_buffer_unref(&device);
        sws_freeContext(scaler);
        scaler = nullptr;
        sws_freeContext(scaler_rgba);
        scaler_rgba = nullptr;
        av_frame_free(&frame);
        av_frame_free(&upload);
        av_packet_free(&packet);
        parameter_sets.clear();
        name.clear();
        hardware = false;
        pending_key = false;
        since_key = 0;
        output_wait_ms = 0;
    }

    bool Start(const Backend& chosen, std::string* why);
    bool OpenCodec(std::string* why);
    bool Renew(std::string* why);
    bool Run(const uint8_t* bgra, int stride, bool force_key, std::vector<EncodedPacket>& out, std::string* why,
             bool rgba = false);
    bool Prove(Attempt& attempt);
    SwsContext* Converter(AVPixelFormat source);
};

bool Encoder::Impl::Start(const Backend& chosen, std::string* why) {
    backend = &chosen;
    if (!avcodec_find_encoder_by_name(chosen.name)) {
        *why = "not in this FFmpeg";
        return false;
    }
    if (chosen.upload != AV_HWDEVICE_TYPE_NONE) {
        int result = av_hwdevice_ctx_create(&device, chosen.upload, nullptr, nullptr, 0);
        if (result < 0) {
            *why = "no " + std::string(av_hwdevice_get_type_name(chosen.upload)) + " device: " + ErrorText(result);
            return false;
        }
        frames = av_hwframe_ctx_alloc(device);
        if (!frames) {
            *why = "out of memory";
            return false;
        }
        auto* pool = reinterpret_cast<AVHWFramesContext*>(frames->data);
        pool->format = AV_PIX_FMT_VAAPI;
        pool->sw_format = AV_PIX_FMT_NV12;
        pool->width = width;
        pool->height = height;
        pool->initial_pool_size = 8;
        result = av_hwframe_ctx_init(frames);
        if (result < 0) {
            *why = "no NV12 surfaces: " + ErrorText(result);
            return false;
        }
    }
    if (!OpenCodec(why)) return false;
    frame = av_frame_alloc();
    packet = av_packet_alloc();
    if (frames) upload = av_frame_alloc();
    if (!frame || !packet || (frames && !upload)) {
        *why = "out of memory";
        return false;
    }
    frame->format = AV_PIX_FMT_NV12;
    frame->width = width;
    frame->height = height;
    if (av_frame_get_buffer(frame, 32) < 0) {
        *why = "out of memory";
        return false;
    }
    if (!Converter(AV_PIX_FMT_BGRA)) {
        *why = "pixel conversion is unavailable";
        return false;
    }
    name = chosen.name;
    hardware = !IsSoftware(chosen);
    output_wait_ms = name == "h264_mediacodec" ? 1000.0 / fps : 0.0;
    return true;
}

bool Encoder::Impl::OpenCodec(std::string* why) {
    const AVCodec* codec = avcodec_find_encoder_by_name(backend->name);
    context = avcodec_alloc_context3(codec);
    if (!context) {
        *why = "out of memory";
        return false;
    }
    context->width = width;
    context->height = height;
    context->time_base = {1, fps};
    context->framerate = {fps, 1};
    context->pix_fmt = frames ? AV_PIX_FMT_VAAPI : AV_PIX_FMT_NV12;
    if (frames) context->hw_frames_ctx = av_buffer_ref(frames);
    context->bit_rate = int64_t(kbps) * 1000;
    context->rc_max_rate = context->bit_rate;
    // Two frames of VBV: a key frame may be about twice a delta frame without the rate control stalling.
    context->rc_buffer_size = int(context->bit_rate / fps * 2);
    context->gop_size = fps * 10;
    context->max_b_frames = 0;
    context->thread_count = 1;
    context->flags |= AV_CODEC_FLAG_LOW_DELAY;
    context->colorspace = AVCOL_SPC_BT709;
    context->color_primaries = AVCOL_PRI_BT709;
    context->color_trc = AVCOL_TRC_BT709;
    context->color_range = AVCOL_RANGE_MPEG;
    LowLatencyOptions(context, *backend);
    const int result = avcodec_open2(context, codec, nullptr);
    if (result < 0) {
        *why = ErrorText(result);
        return false;
    }
    if (context->extradata_size > 0) parameter_sets.assign(context->extradata, context->extradata + context->extradata_size);
    return true;
}

bool Encoder::Impl::Renew(std::string* why) {
    avcodec_free_context(&context);
    parameter_sets.clear();
    pts = 0;
    since_key = 0;
    std::string reason;
    if (OpenCodec(&reason)) return true;
    if (why) *why = "the encoder does not start again: " + reason;
    avcodec_free_context(&context);
    return false;
}

// Full-range RGB to BT.709 limited-range NV12 at the picture's own size; bilinear keeps the chroma of text and edges.
SwsContext* Encoder::Impl::Converter(AVPixelFormat source) {
    SwsContext*& slot = source == AV_PIX_FMT_RGBA ? scaler_rgba : scaler;
    if (slot) return slot;
    slot = sws_getContext(width, height, source, width, height, AV_PIX_FMT_NV12, SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (slot) {
        sws_setColorspaceDetails(slot, sws_getCoefficients(SWS_CS_DEFAULT), 1, sws_getCoefficients(SWS_CS_ITU709), 0, 0,
                                 1 << 16, 1 << 16);
    }
    return slot;
}

bool Encoder::Impl::Run(const uint8_t* bgra, int stride, bool force_key, std::vector<EncodedPacket>& out,
                        std::string* why, bool rgba) {
    if (force_key && RenewsForKey(*backend) && since_key >= kRenewGapFrames && !Renew(why)) return false;
    ++since_key;
    if (av_frame_make_writable(frame) < 0) {
        if (why) *why = "frame buffer is busy";
        return false;
    }
    const uint8_t* source[1] = {bgra};
    const int strides[1] = {stride};
    SwsContext* converter = Converter(rgba ? AV_PIX_FMT_RGBA : AV_PIX_FMT_BGRA);
    if (!converter) {
        if (why) *why = "pixel conversion is unavailable";
        return false;
    }
    const auto converting = Clock::now();
    sws_scale(converter, source, strides, 0, height, frame->data, frame->linesize);
    const auto converted = Clock::now();
    convert_ms = Millis(converting, converted);
    AVFrame* input = frame;
    if (frames) {
        av_frame_unref(upload);
        int result = av_hwframe_get_buffer(frames, upload, 0);
        if (result >= 0) result = av_hwframe_transfer_data(upload, frame, 0);
        if (result < 0) {
            if (why) *why = "GPU upload failed: " + ErrorText(result);
            return false;
        }
        input = upload;
    }
    const auto uploaded = Clock::now();
    upload_ms = Millis(converted, uploaded);
    force_key = force_key || pending_key;
    pending_key = false;
    input->pts = pts++;
    input->pict_type = force_key ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
    if (force_key) input->flags |= AV_FRAME_FLAG_KEY;
    else input->flags &= ~AV_FRAME_FLAG_KEY;
    int result = avcodec_send_frame(context, input);
    if (result < 0 && result != AVERROR(EAGAIN)) {
        if (why) *why = ErrorText(result);
        return false;
    }
    const size_t before = out.size();
    for (;;) {
        result = avcodec_receive_packet(context, packet);
        if (result == AVERROR(EAGAIN) && out.size() == before && Millis(uploaded, Clock::now()) < output_wait_ms) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) break;
        if (result < 0) {
            if (why) *why = ErrorText(result);
            return false;
        }
        EncodedPacket encoded;
        encoded.data.assign(packet->data, packet->data + packet->size);
        encoded.key = (packet->flags & AV_PKT_FLAG_KEY) != 0 || HasNal(encoded.data, 5);
        // MediaCodec hands its SPS and PPS over once, ahead of the first frame: later key frames need them repeated.
        if (parameter_sets.empty() && HasNal(encoded.data, 7)) parameter_sets = ParameterSets(encoded.data);
        if (encoded.key && !HasNal(encoded.data, 7) && !parameter_sets.empty()) {
            encoded.data.insert(encoded.data.begin(), parameter_sets.begin(), parameter_sets.end());
        }
        av_packet_unref(packet);
        if (encoded.key) since_key = 0;
        out.push_back(std::move(encoded));
    }
    codec_ms = Millis(uploaded, Clock::now());
    return true;
}

// A session that opens may still refuse frames (a busy or missing engine) or hold them back: a mid-grey test picture
// has to come out within kMaxDelayFrames before the backend is chosen. The stream then starts on a key frame.
bool Encoder::Impl::Prove(Attempt& attempt) {
    std::vector<uint8_t> grey(size_t(width) * size_t(height) * 4, 128);
    std::vector<EncodedPacket> out;
    for (int i = 0; i <= kMaxDelayFrames; ++i) {
        if (!Run(grey.data(), width * 4, i == 0, out, &attempt.why)) return false;
        if (!out.empty()) {
            attempt.delay_frames = i;
            if (RenewsForKey(*backend)) return Renew(&attempt.why);
            pending_key = true;
            return true;
        }
    }
    attempt.why = "no output after " + std::to_string(kMaxDelayFrames + 1) + " frames (buffering)";
    return false;
}

Encoder::Encoder() : impl_(std::make_unique<Impl>()) {}
Encoder::~Encoder() {
    Close();
}

bool Encoder::is_open() const { return impl_->context != nullptr; }
bool Encoder::hardware() const { return impl_->hardware; }
const std::string& Encoder::name() const { return impl_->name; }
int Encoder::width() const { return impl_->width; }
int Encoder::height() const { return impl_->height; }
int Encoder::kbps() const { return impl_->kbps; }
const std::vector<Attempt>& Encoder::attempts() const { return impl_->attempts; }
double Encoder::last_convert_ms() const { return impl_->convert_ms; }
double Encoder::last_upload_ms() const { return impl_->upload_ms; }
double Encoder::last_codec_ms() const { return impl_->codec_ms; }

void Encoder::Close() {
    impl_->Release();
}

bool Encoder::Open(int width, int height, int fps, int kbps, std::string* why, Preference preference,
                   const std::string& only) {
    Close();
    Impl& impl = *impl_;
    impl.attempts.clear();
    if (width < 64 || height < 64 || (width & 1) || (height & 1) || fps < 1 || fps > 240 || kbps < 100) {
        if (why) *why = "invalid stream profile";
        return false;
    }
#ifdef _WIN32
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
    impl.width = width;
    impl.height = height;
    impl.fps = fps;
    impl.kbps = kbps;
    for (const Backend& backend : kEncoders) {
        if (!only.empty() && only != backend.name) continue;
        if (preference == Preference::SoftwareOnly && !IsSoftware(backend)) continue;
        if (preference == Preference::HardwareOnly && IsSoftware(backend)) continue;
        Attempt attempt;
        attempt.name = backend.name;
        impl.pts = 0;
        attempt.opened = impl.Start(backend, &attempt.why);
        attempt.working = attempt.opened && impl.Prove(attempt);
        impl.attempts.push_back(attempt);
        if (attempt.working) return true;
        impl.Release();
    }
    if (why) {
        std::string reasons;
        for (const Attempt& attempt : impl.attempts) {
            reasons += (reasons.empty() ? "" : "; ") + attempt.name + ": " + attempt.why;
        }
        *why = reasons.empty() ? (only.empty() ? "no H.264 encoder in this build" : only + " is not an encoder of this build")
                               : reasons;
    }
    return false;
}

bool Encoder::Encode(const uint8_t* bgra, int stride, bool force_key, std::vector<EncodedPacket>& out, std::string* why,
                     bool rgba) {
    if (!impl_->context || !bgra) {
        if (why) *why = "encoder is not open";
        return false;
    }
    return impl_->Run(bgra, stride, force_key, out, why, rgba);
}

bool Encoder::SetBitrate(int kbps) {
    Impl& impl = *impl_;
    if (!impl.context || kbps < 100) return false;
    if (impl.name != "h264_nvenc" && impl.name != "libx264") return false;
    // Both encoders compare these fields with their running configuration on the next frame and reconfigure in place.
    impl.context->bit_rate = int64_t(kbps) * 1000;
    impl.context->rc_max_rate = impl.context->bit_rate;
    impl.context->rc_buffer_size = int(impl.context->bit_rate / impl.fps * 2);
    impl.kbps = kbps;
    return true;
}

struct Decoder::Impl {
    AVCodecContext* context = nullptr;
    AVBufferRef* device = nullptr;
    AVPixelFormat hw_format = AV_PIX_FMT_NONE;
    SwsContext* scaler = nullptr;
    AVFrame* frame = nullptr;
    AVFrame* download = nullptr;
    AVPacket* packet = nullptr;
    std::string name;
    std::vector<Attempt> attempts;
    int scaled_width = 0;
    int scaled_height = 0;
    int scaled_format = -1;
    double convert_ms = 0;
    double download_ms = 0;
    double codec_ms = 0;

    // A GPU device takes longer to create than a stream may wait: a decoder that is only opened again keeps it.
    void Release(bool keep_device = false) {
        avcodec_free_context(&context);
        if (!keep_device) av_buffer_unref(&device);
        hw_format = AV_PIX_FMT_NONE;
        sws_freeContext(scaler);
        scaler = nullptr;
        av_frame_free(&frame);
        av_frame_free(&download);
        av_packet_free(&packet);
        scaled_width = scaled_height = 0;
        scaled_format = -1;
        name.clear();
    }

    bool Start(bool hardware, std::string* why);
};

namespace {

AVPixelFormat PickFormat(AVCodecContext* context, const AVPixelFormat* formats) {
    const auto wanted = static_cast<AVPixelFormat>(reinterpret_cast<intptr_t>(context->opaque));
    for (const AVPixelFormat* format = formats; *format != AV_PIX_FMT_NONE; ++format) {
        if (*format == wanted) return wanted;
    }
    // The device cannot decode this stream: the software path in the list keeps the picture coming.
    for (const AVPixelFormat* format = formats; *format != AV_PIX_FMT_NONE; ++format) {
        const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(*format);
        if (descriptor && !(descriptor->flags & AV_PIX_FMT_FLAG_HWACCEL)) return *format;
    }
    return AV_PIX_FMT_NONE;
}

} // namespace

bool Decoder::Impl::Start(bool hardware, std::string* why) {
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) {
        *why = "this build has no H.264 decoder";
        return false;
    }
    if (hardware) {
        for (int i = 0;; ++i) {
            const AVCodecHWConfig* config = avcodec_get_hw_config(codec, i);
            if (!config) break;
            if (config->device_type == kDecodeDevice && (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) {
                hw_format = config->pix_fmt;
                break;
            }
        }
        if (hw_format == AV_PIX_FMT_NONE) {
            *why = "not in this FFmpeg";
            return false;
        }
        const int result = device ? 0 : av_hwdevice_ctx_create(&device, kDecodeDevice, nullptr, nullptr, 0);
        if (result < 0) {
            *why = "no device: " + ErrorText(result);
            return false;
        }
    }
    context = avcodec_alloc_context3(codec);
    if (!context) {
        *why = "out of memory";
        return false;
    }
    context->flags |= AV_CODEC_FLAG_LOW_DELAY;
    context->flags2 |= AV_CODEC_FLAG2_FAST;
    context->thread_count = 1;
    if (device) {
        context->hw_device_ctx = av_buffer_ref(device);
        context->opaque = reinterpret_cast<void*>(intptr_t(hw_format));
        context->get_format = PickFormat;
    }
    const int result = avcodec_open2(context, codec, nullptr);
    if (result < 0) {
        *why = ErrorText(result);
        return false;
    }
    frame = av_frame_alloc();
    download = av_frame_alloc();
    packet = av_packet_alloc();
    if (!frame || !download || !packet) {
        *why = "out of memory";
        return false;
    }
    name = std::string("h264 (") + (device ? av_hwdevice_get_type_name(kDecodeDevice) : "software") + ")";
    return true;
}

Decoder::Decoder() : impl_(std::make_unique<Impl>()) {}
Decoder::~Decoder() {
    Close();
}

void Decoder::Close() {
    impl_->Release();
}

const std::string& Decoder::name() const { return impl_->name; }
bool Decoder::hardware() const { return impl_->device != nullptr; }
const std::vector<Attempt>& Decoder::attempts() const { return impl_->attempts; }
double Decoder::last_convert_ms() const { return impl_->convert_ms; }
double Decoder::last_download_ms() const { return impl_->download_ms; }
double Decoder::last_codec_ms() const { return impl_->codec_ms; }

bool Decoder::Open(std::string* why, Preference preference) {
    Impl& impl = *impl_;
    impl.Release(preference != Preference::SoftwareOnly);
    impl.attempts.clear();
    for (const bool hardware : {true, false}) {
        if (hardware && preference == Preference::SoftwareOnly) continue;
        if (!hardware && preference == Preference::HardwareOnly) continue;
        Attempt attempt;
        attempt.name = hardware ? std::string("h264 (") + av_hwdevice_get_type_name(kDecodeDevice) + ")" : "h264 (software)";
        attempt.opened = attempt.working = impl.Start(hardware, &attempt.why);
        impl.attempts.push_back(attempt);
        if (attempt.working) return true;
        impl.Release();
    }
    if (why) {
        why->clear();
        for (const Attempt& attempt : impl.attempts) *why += (why->empty() ? "" : "; ") + attempt.name + ": " + attempt.why;
    }
    return false;
}

void Decoder::Reset() {
    if (impl_->context) avcodec_flush_buffers(impl_->context);
}

bool Decoder::Decode(const uint8_t* data, size_t size, DecodedPicture& out, std::string* why) {
    Impl& impl = *impl_;
    if (why) why->clear();
    if (!impl.context || !data || size == 0) {
        if (why) *why = "decoder is not open";
        return false;
    }
    if (av_new_packet(impl.packet, int(size)) < 0) {
        if (why) *why = "out of memory";
        return false;
    }
    std::memcpy(impl.packet->data, data, size);
    const auto started = Clock::now();
    int result = avcodec_send_packet(impl.context, impl.packet);
    av_packet_unref(impl.packet);
    if (result < 0) {
        if (why) *why = ErrorText(result);
        return false;
    }
    result = avcodec_receive_frame(impl.context, impl.frame);
    if (result == AVERROR(EAGAIN)) return false;
    if (result < 0) {
        if (why) *why = ErrorText(result);
        return false;
    }
    const auto decoded = Clock::now();
    impl.codec_ms = Millis(started, decoded);
    AVFrame* picture = impl.frame;
    if (picture->flags & AV_FRAME_FLAG_CORRUPT) {
        av_frame_unref(picture);
        if (why) *why = "corrupt picture";
        return false;
    }
    if (picture->format == impl.hw_format && impl.hw_format != AV_PIX_FMT_NONE) {
        av_frame_unref(impl.download);
        result = av_hwframe_transfer_data(impl.download, picture, 0);
        if (result < 0) {
            av_frame_unref(picture);
            if (why) *why = "GPU download failed: " + ErrorText(result);
            return false;
        }
        av_frame_copy_props(impl.download, picture);
        av_frame_unref(picture);
        picture = impl.download;
    }
    const auto downloaded = Clock::now();
    impl.download_ms = Millis(decoded, downloaded);
    constexpr int kMaxPicture = sos::online::stream::kMaxDimension;
    if (picture->width <= 0 || picture->height <= 0 || picture->width > kMaxPicture || picture->height > kMaxPicture) {
        av_frame_unref(picture);
        if (why) *why = "picture size outside the stream limits";
        return false;
    }
    if (!impl.scaler || impl.scaled_width != picture->width || impl.scaled_height != picture->height ||
        impl.scaled_format != picture->format) {
        sws_freeContext(impl.scaler);
        impl.scaler = sws_getContext(picture->width, picture->height, AVPixelFormat(picture->format), picture->width,
                                     picture->height, AV_PIX_FMT_BGRA, SWS_BILINEAR, nullptr, nullptr, nullptr);
        impl.scaled_width = picture->width;
        impl.scaled_height = picture->height;
        impl.scaled_format = picture->format;
        if (!impl.scaler) {
            av_frame_unref(picture);
            if (why) *why = "pixel conversion is unavailable";
            return false;
        }
        const bool full_range = picture->color_range == AVCOL_RANGE_JPEG;
        sws_setColorspaceDetails(impl.scaler, sws_getCoefficients(SWS_CS_ITU709), full_range ? 1 : 0,
                                 sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
    }
    out.width = picture->width;
    out.height = picture->height;
    out.bgra.resize(size_t(picture->width) * size_t(picture->height) * 4);
    uint8_t* destination[1] = {out.bgra.data()};
    const int strides[1] = {picture->width * 4};
    sws_scale(impl.scaler, picture->data, picture->linesize, 0, picture->height, destination, strides);
    impl.convert_ms = Millis(downloaded, Clock::now());
    av_frame_unref(picture);
    return true;
}

} // namespace DcpStreamCodec
