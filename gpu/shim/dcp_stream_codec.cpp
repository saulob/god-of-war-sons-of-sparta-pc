// SPDX-License-Identifier: GPL-2.0-or-later
#include "dcp_stream_codec.h"

#include <algorithm>
#include <chrono>
#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

#ifdef _WIN32
#include <objbase.h>
#endif

namespace DcpStreamCodec {
namespace {

struct EncoderChoice {
    const char* name;
    bool hardware_only;
    bool software;
};

// Hardware first; the build's own software encoder last. Encoders the pinned FFmpeg was not built with are skipped.
constexpr EncoderChoice kEncoders[] = {
    {"h264_nvenc", false, false}, {"h264_amf", false, false}, {"h264_qsv", false, false},
    {"h264_vaapi", false, false}, {"h264_mf", true, false},     {"h264_mf", false, true},
};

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

void LowLatencyOptions(AVCodecContext* context, const EncoderChoice& choice) {
    const std::string name = choice.name;
    if (name == "h264_mf") {
        SetOption(context, "rate_control", choice.hardware_only ? "cbr" : "ld_vbr");
        SetOption(context, "scenario", choice.hardware_only ? "display_remoting" : "live_streaming");
        SetOption(context, "hw_encoding", choice.hardware_only ? "1" : "0");
    } else if (name == "h264_nvenc") {
        SetOption(context, "preset", "p1");
        SetOption(context, "tune", "ull");
        SetOption(context, "zerolatency", "1");
        SetOption(context, "rc", "cbr");
    } else if (name == "h264_amf") {
        SetOption(context, "usage", "ultralowlatency");
        SetOption(context, "rc", "cbr");
    } else if (name == "h264_qsv") {
        SetOption(context, "preset", "veryfast");
        SetOption(context, "low_power", "1");
    }
}

bool HasParameterSets(const std::vector<uint8_t>& data) {
    for (size_t i = 0; i + 4 < data.size(); ++i) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1 && (data[i + 3] & 0x1f) == 7) return true;
    }
    return false;
}

bool IsKeyUnit(const std::vector<uint8_t>& data) {
    for (size_t i = 0; i + 4 < data.size(); ++i) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1 && (data[i + 3] & 0x1f) == 5) return true;
    }
    return false;
}

} // namespace

struct Encoder::Impl {
    AVCodecContext* context = nullptr;
    SwsContext* scaler = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* packet = nullptr;
    std::string name;
    std::vector<uint8_t> parameter_sets;
    int width = 0;
    int height = 0;
    int64_t pts = 0;
    double convert_ms = 0;
    double codec_ms = 0;

    void Release() {
        avcodec_free_context(&context);
        sws_freeContext(scaler);
        scaler = nullptr;
        av_frame_free(&frame);
        av_packet_free(&packet);
        parameter_sets.clear();
        name.clear();
    }
};

Encoder::Encoder() : impl_(std::make_unique<Impl>()) {}
Encoder::~Encoder() {
    Close();
}

bool Encoder::is_open() const { return impl_->context != nullptr; }
const std::string& Encoder::name() const { return impl_->name; }
int Encoder::width() const { return impl_->width; }
int Encoder::height() const { return impl_->height; }
double Encoder::last_convert_ms() const { return impl_->convert_ms; }
double Encoder::last_codec_ms() const { return impl_->codec_ms; }

void Encoder::Close() {
    impl_->Release();
}

bool Encoder::Open(int width, int height, int fps, int kbps, std::string* why, Preference preference) {
    Close();
    if (width < 64 || height < 64 || (width & 1) || (height & 1) || fps < 1 || fps > 240 || kbps < 100) {
        if (why) *why = "invalid stream profile";
        return false;
    }
#ifdef _WIN32
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
    std::string last = "no H.264 encoder in this build";
    for (const EncoderChoice& choice : kEncoders) {
        if (preference == Preference::SoftwareOnly && !choice.software) continue;
        const AVCodec* codec = avcodec_find_encoder_by_name(choice.name);
        if (!codec) continue;
        AVCodecContext* context = avcodec_alloc_context3(codec);
        if (!context) continue;
        context->width = width;
        context->height = height;
        context->time_base = {1, fps};
        context->framerate = {fps, 1};
        context->pix_fmt = AV_PIX_FMT_NV12;
        context->bit_rate = int64_t(kbps) * 1000;
        context->rc_max_rate = context->bit_rate;
        context->rc_buffer_size = int(context->bit_rate / fps * 3);
        context->gop_size = fps * 10;
        context->max_b_frames = 0;
        context->thread_count = 1;
        context->flags |= AV_CODEC_FLAG_LOW_DELAY;
        context->colorspace = AVCOL_SPC_BT709;
        context->color_range = AVCOL_RANGE_MPEG;
        LowLatencyOptions(context, choice);
        const int result = avcodec_open2(context, codec, nullptr);
        if (result < 0) {
            last = std::string(choice.name) + ": " + ErrorText(result);
            avcodec_free_context(&context);
            continue;
        }
        impl_->context = context;
        impl_->name = std::string(choice.name) + (std::string(choice.name) == "h264_mf" ? (choice.hardware_only ? " (hardware)" : " (software)") : "");
        break;
    }
    if (!impl_->context) {
        if (why) *why = last;
        return false;
    }
    Impl& impl = *impl_;
    impl.width = width;
    impl.height = height;
    impl.pts = 0;
    impl.frame = av_frame_alloc();
    impl.packet = av_packet_alloc();
    if (!impl.frame || !impl.packet) {
        if (why) *why = "out of memory";
        Close();
        return false;
    }
    impl.frame->format = AV_PIX_FMT_NV12;
    impl.frame->width = width;
    impl.frame->height = height;
    impl.frame->colorspace = AVCOL_SPC_BT709;
    impl.frame->color_range = AVCOL_RANGE_MPEG;
    if (av_frame_get_buffer(impl.frame, 32) < 0) {
        if (why) *why = "out of memory";
        Close();
        return false;
    }
    impl.scaler = sws_getContext(width, height, AV_PIX_FMT_BGRA, width, height, AV_PIX_FMT_NV12, SWS_FAST_BILINEAR, nullptr,
                                 nullptr, nullptr);
    if (!impl.scaler) {
        if (why) *why = "pixel conversion is unavailable";
        Close();
        return false;
    }
    sws_setColorspaceDetails(impl.scaler, sws_getCoefficients(SWS_CS_DEFAULT), 1, sws_getCoefficients(SWS_CS_ITU709), 0, 0,
                             1 << 16, 1 << 16);
    if (impl.context->extradata_size > 0) {
        impl.parameter_sets.assign(impl.context->extradata, impl.context->extradata + impl.context->extradata_size);
    }
    return true;
}

bool Encoder::Encode(const uint8_t* bgra, int stride, bool force_key, std::vector<EncodedPacket>& out, std::string* why) {
    Impl& impl = *impl_;
    if (!impl.context || !bgra) {
        if (why) *why = "encoder is not open";
        return false;
    }
    if (av_frame_make_writable(impl.frame) < 0) {
        if (why) *why = "frame buffer is busy";
        return false;
    }
    const uint8_t* source[1] = {bgra};
    const int strides[1] = {stride};
    const auto converting = Clock::now();
    sws_scale(impl.scaler, source, strides, 0, impl.height, impl.frame->data, impl.frame->linesize);
    const auto converted = Clock::now();
    impl.convert_ms = Millis(converting, converted);
    impl.frame->pts = impl.pts++;
    impl.frame->pict_type = force_key ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
    if (force_key) impl.frame->flags |= AV_FRAME_FLAG_KEY;
    else impl.frame->flags &= ~AV_FRAME_FLAG_KEY;
    int result = avcodec_send_frame(impl.context, impl.frame);
    if (result < 0 && result != AVERROR(EAGAIN)) {
        if (why) *why = ErrorText(result);
        return false;
    }
    for (;;) {
        result = avcodec_receive_packet(impl.context, impl.packet);
        if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) break;
        if (result < 0) {
            if (why) *why = ErrorText(result);
            return false;
        }
        EncodedPacket packet;
        packet.data.assign(impl.packet->data, impl.packet->data + impl.packet->size);
        packet.key = (impl.packet->flags & AV_PKT_FLAG_KEY) != 0 || IsKeyUnit(packet.data);
        if (packet.key && !HasParameterSets(packet.data) && !impl.parameter_sets.empty()) {
            packet.data.insert(packet.data.begin(), impl.parameter_sets.begin(), impl.parameter_sets.end());
        }
        av_packet_unref(impl.packet);
        out.push_back(std::move(packet));
    }
    impl.codec_ms = Millis(converted, Clock::now());
    return true;
}

struct Decoder::Impl {
    AVCodecContext* context = nullptr;
    SwsContext* scaler = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* packet = nullptr;
    int scaled_width = 0;
    int scaled_height = 0;
    int scaled_format = -1;
    double convert_ms = 0;
    double codec_ms = 0;

    void Release() {
        avcodec_free_context(&context);
        sws_freeContext(scaler);
        scaler = nullptr;
        av_frame_free(&frame);
        av_packet_free(&packet);
        scaled_width = scaled_height = 0;
        scaled_format = -1;
    }
};

Decoder::Decoder() : impl_(std::make_unique<Impl>()) {}
Decoder::~Decoder() {
    Close();
}

void Decoder::Close() {
    impl_->Release();
}

double Decoder::last_convert_ms() const { return impl_->convert_ms; }
double Decoder::last_codec_ms() const { return impl_->codec_ms; }

bool Decoder::Open(std::string* why) {
    Close();
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) {
        if (why) *why = "this build has no H.264 decoder";
        return false;
    }
    Impl& impl = *impl_;
    impl.context = avcodec_alloc_context3(codec);
    if (!impl.context) {
        if (why) *why = "out of memory";
        return false;
    }
    impl.context->flags |= AV_CODEC_FLAG_LOW_DELAY;
    impl.context->flags2 |= AV_CODEC_FLAG2_FAST;
    impl.context->thread_count = 1;
    const int result = avcodec_open2(impl.context, codec, nullptr);
    if (result < 0) {
        if (why) *why = ErrorText(result);
        Close();
        return false;
    }
    impl.frame = av_frame_alloc();
    impl.packet = av_packet_alloc();
    if (!impl.frame || !impl.packet) {
        if (why) *why = "out of memory";
        Close();
        return false;
    }
    return true;
}

void Decoder::Reset() {
    if (impl_->context) avcodec_flush_buffers(impl_->context);
}

bool Decoder::Decode(const uint8_t* data, size_t size, DecodedPicture& out, std::string* why) {
    Impl& impl = *impl_;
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
    AVFrame& frame = *impl.frame;
    if (frame.flags & AV_FRAME_FLAG_CORRUPT) {
        av_frame_unref(&frame);
        if (why) *why = "corrupt picture";
        return false;
    }
    if (!impl.scaler || impl.scaled_width != frame.width || impl.scaled_height != frame.height ||
        impl.scaled_format != frame.format) {
        sws_freeContext(impl.scaler);
        impl.scaler = sws_getContext(frame.width, frame.height, AVPixelFormat(frame.format), frame.width, frame.height,
                                     AV_PIX_FMT_BGRA, SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
        impl.scaled_width = frame.width;
        impl.scaled_height = frame.height;
        impl.scaled_format = frame.format;
        if (!impl.scaler) {
            av_frame_unref(&frame);
            if (why) *why = "pixel conversion is unavailable";
            return false;
        }
        const bool full_range = frame.color_range == AVCOL_RANGE_JPEG;
        sws_setColorspaceDetails(impl.scaler, sws_getCoefficients(SWS_CS_ITU709), full_range ? 1 : 0,
                                 sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
    }
    out.width = frame.width;
    out.height = frame.height;
    out.bgra.resize(size_t(frame.width) * size_t(frame.height) * 4);
    uint8_t* destination[1] = {out.bgra.data()};
    const int strides[1] = {frame.width * 4};
    sws_scale(impl.scaler, frame.data, frame.linesize, 0, frame.height, destination, strides);
    impl.convert_ms = Millis(decoded, Clock::now());
    av_frame_unref(&frame);
    return true;
}

} // namespace DcpStreamCodec
