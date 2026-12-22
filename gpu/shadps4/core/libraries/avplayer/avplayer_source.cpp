// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/alignment.h"
#include "common/thread.h"
#include "core/libraries/avplayer/avplayer_error.h"
#include "core/libraries/avplayer/avplayer_file_streamer.h"
#include "core/libraries/avplayer/avplayer_source.h"
#include "core/libraries/avplayer/avplayer_tuning.h"
#include "core/libraries/avplayer/avplayer_video_watch.h"
#include "dcp_startup_watch.h"
#include "core/libraries/videodec/video_utils.h"
#include "core/memory.h"

#include <cstdlib>
#include <magic_enum/magic_enum.hpp>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavformat/avio.h>
#include <libavutil/mathematics.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include "common/support/avdec.h"

extern "C" int runtime_file_translate(const char* guest, char* out, size_t size);
extern "C" void runtime_thread_host_counts(size_t* live, size_t* released, size_t* records);

namespace Libraries::AvPlayer {

static AvPlayerStreamType CodecTypeToStreamType(AVMediaType codec_type) {
    switch (codec_type) {
    case AVMediaType::AVMEDIA_TYPE_VIDEO:
        return AvPlayerStreamType::Video;
    case AVMediaType::AVMEDIA_TYPE_AUDIO:
        return AvPlayerStreamType::Audio;
    case AVMediaType::AVMEDIA_TYPE_SUBTITLE:
        return AvPlayerStreamType::TimedText;
    default:
        LOG_ERROR(Lib_AvPlayer, "Unexpected AVMediaType {}", magic_enum::enum_name(codec_type));
        return AvPlayerStreamType::Unknown;
    }
}

static bool IsStreamSupported(AVStream* stream) {
    const auto codec_id = stream->codecpar->codec_id;
    return codec_id == AV_CODEC_ID_H264 || codec_id == AV_CODEC_ID_HEVC ||
           codec_id == AV_CODEC_ID_AAC;
}

AvPlayerSource::AvPlayerSource(AvPlayerStateCallback& state) : m_state(state) {}

AvPlayerSource::~AvPlayerSource() {
    std::unique_lock lock(m_state_mutex);
    if (HasRunningThreads() || m_start_time.has_value()) {
        StopWorkers();
    }
}

bool AvPlayerSource::Init(const AvPlayerInitData& init_data, std::string_view path) {
    m_memory_replacement = init_data.memory_replacement;
    m_max_num_video_framebuffers =
        std::min(std::max(2, init_data.num_output_video_framebuffers), 16);

    AVFormatContext* context = avformat_alloc_context();
    if (context == nullptr) {
        LOG_ERROR(Lib_AvPlayer, "Could not allocate AVFormatContext for {}", path);
        return false;
    }

    const auto attach_custom_io = [&]() {
        context->pb = m_up_data_streamer->GetContext();
        context->flags |= AVFMT_FLAG_CUSTOM_IO;
    };

    if (init_data.file_replacement.open != nullptr) {
        LOG_INFO(Lib_AvPlayer, "Opening {} through the game-provided file replacement", path);
        m_up_data_streamer =
            std::make_unique<AvPlayerFileStreamer>(init_data.file_replacement, &m_stats);
        if (!m_up_data_streamer->Init(path)) {
            avformat_free_context(context);
            return false;
        }
        attach_custom_io();
        const auto open_result = avformat_open_input(&context, nullptr, nullptr, nullptr);
        if (AVPLAYER_IS_ERROR(open_result)) {
            return false;
        }
    } else {
        char host[4096];
        if (runtime_file_translate(std::string(path).c_str(), host, sizeof(host)) != 0) {
            LOG_ERROR(Lib_AvPlayer, "No host file for {}", path);
            avformat_free_context(context);
            return false;
        }
        LOG_INFO(Lib_AvPlayer, "Opening {} from {}", path, host);
        const auto open_result = avformat_open_input(&context, host, nullptr, nullptr);
        if (AVPLAYER_IS_ERROR(open_result)) {
            return false;
        }
    }
    m_avformat_context = AVFormatContextPtr(context, &ReleaseAVFormatContext);

    return true;
}

bool AvPlayerSource::FindStreams() {
    if (avformat_find_stream_info(m_avformat_context.get(), nullptr) >= 0) {
        m_streams.reserve(m_avformat_context->nb_streams);
        for (u32 idx = 0; idx < m_avformat_context->nb_streams; ++idx) {
            if (!IsStreamSupported(m_avformat_context->streams[idx])) {
                continue;
            }
            m_streams.push_back({idx, CreateStreamInfo(idx)});
        }
    }
    m_duration = DurationMillis();
    return m_streams.size() > 0;
}

s32 AvPlayerSource::GetStreamCount() {
    LOG_INFO(Lib_AvPlayer, "Stream Count: {}", m_streams.size());
    return m_streams.size();
}

static u64 TimestampToMillis(s64 timestamp, AVRational time_base) {
    if (timestamp == AV_NOPTS_VALUE || timestamp <= 0 || time_base.num <= 0 || time_base.den <= 0) {
        return 0;
    }

    const auto millis = av_rescale_q(timestamp, time_base, AVRational{1, 1000});
    return millis > 0 ? u64(millis) : 0;
}

static u64 StreamDurationMillis(const AVFormatContext& context, const AVStream& stream) {
    const auto stream_duration = TimestampToMillis(stream.duration, stream.time_base);
    if (stream_duration != 0) {
        return stream_duration;
    }
    return TimestampToMillis(context.duration, AVRational{1, AV_TIME_BASE});
}

AvPlayerStreamInfo AvPlayerSource::CreateStreamInfo(u32 stream_index) {
    AvPlayerStreamInfo info = {};
    const auto p_stream = m_avformat_context->streams[stream_index];
    info.type = CodecTypeToStreamType(p_stream->codecpar->codec_type);
    info.start_time = 0; // start_time is currently unused and defaults to 0.
    info.duration = StreamDurationMillis(*m_avformat_context, *p_stream);
    const auto p_lang_node = av_dict_get(p_stream->metadata, "language", nullptr, 0);
    if (p_lang_node != nullptr) {
        LOG_INFO(Lib_AvPlayer, "Stream {} language = {}", stream_index, p_lang_node->value);
    } else {
        LOG_WARNING(Lib_AvPlayer, "Stream {} language is unknown", stream_index);
    }
    switch (info.type) {
    case AvPlayerStreamType::Video: {
        LOG_INFO(Lib_AvPlayer, "Stream {} is a video stream.", stream_index);
        info.details.video.aspect_ratio =
            f32(p_stream->codecpar->width) / p_stream->codecpar->height;
        const auto width = Common::AlignUp<u32>(p_stream->codecpar->width, 16);
        const auto height = Common::AlignUp<u32>(p_stream->codecpar->height, 16);
        info.details.video.width = width;
        info.details.video.height = height;
        if (p_lang_node != nullptr) {
            std::memcpy(info.details.video.language_code, p_lang_node->value,
                        std::min(strlen(p_lang_node->value), size_t(3)));
        }
        break;
    }
    case AvPlayerStreamType::Audio: {
        LOG_INFO(Lib_AvPlayer, "Stream {} is an audio stream.", stream_index);
        info.details.audio.channel_count = p_stream->codecpar->ch_layout.nb_channels;
        info.details.audio.sample_rate = p_stream->codecpar->sample_rate;
        info.details.audio.size = 0; // sceAvPlayerGetStreamInfo() is expected to set this to 0
        if (p_lang_node != nullptr) {
            std::memcpy(info.details.audio.language_code, p_lang_node->value,
                        std::min(strlen(p_lang_node->value), size_t(3)));
        }
        break;
    }
    case AvPlayerStreamType::TimedText: {
        info.details.subs.font_size = 12;
        info.details.subs.text_size = 12;
        if (p_lang_node != nullptr) {
            std::memcpy(info.details.subs.language_code, p_lang_node->value,
                        std::min(strlen(p_lang_node->value), size_t(3)));
        }
        break;
    }
    default: {
        UNREACHABLE_MSG("Unknown stream type, codec id {}",
                        magic_enum::enum_name(p_stream->codecpar->codec_type));
    }
    }
    return info;
}

bool AvPlayerSource::GetStreamInfo(u32 stream_index, AvPlayerStreamInfo& info) {
    if (stream_index >= m_streams.size()) {
        LOG_ERROR(Lib_AvPlayer, "Could not get stream {} info.", stream_index);
        return false;
    }
    info = m_streams[stream_index].info;
    return true;
}

bool AvPlayerSource::EnableStream(u32 stream_index) {
    if (m_avformat_context == nullptr || stream_index >= m_streams.size()) {
        return false;
    }
    const auto ffmpeg_index = m_streams[stream_index].ffmpeg_index;
    const auto stream = m_avformat_context->streams[ffmpeg_index];
    switch (stream->codecpar->codec_type) {
    case AVMediaType::AVMEDIA_TYPE_VIDEO: {
        m_video_stream_index = s32(stream_index);
        LOG_INFO(Lib_AvPlayer, "Video stream {} enabled", stream_index);
        break;
    }
    case AVMediaType::AVMEDIA_TYPE_AUDIO: {
        m_audio_stream_index = s32(stream_index);
        LOG_INFO(Lib_AvPlayer, "Audio stream {} enabled", stream_index);
        break;
    }
    default:
        LOG_WARNING(Lib_AvPlayer, "Unknown stream type {} for stream {}",
                    magic_enum::enum_name(stream->codecpar->codec_type), stream_index);
        break;
    }
    return true;
}

void AvPlayerSource::SetLooping(bool is_looping) {
    m_is_looping = is_looping;
}

std::optional<bool> AvPlayerSource::HasFrames(u32 num_frames) {
    return m_video_packets.Size() > num_frames || m_demux_ended;
}

bool AvPlayerSource::Start() {
    std::unique_lock lock(m_state_mutex);
    return StartLocked();
}

bool AvPlayerSource::StartLocked() {
    if (!m_video_stream_index && !m_audio_stream_index) {
        LOG_ERROR(Lib_AvPlayer, "Could not start playback. No streams.");
        return false;
    }
    if (m_video_stream_index) {
        const auto stream_index = m_streams[m_video_stream_index.value()].ffmpeg_index;
        const auto stream = m_avformat_context->streams[stream_index];
        avformat_seek_file(m_avformat_context.get(), int(stream_index), 0, 0, stream->duration, 0);
        const auto decoder = avcodec_find_decoder(stream->codecpar->codec_id);
        if (decoder == nullptr) {
            return false;
        }
        m_video_codec_context =
            AVCodecContextPtr(avcodec_alloc_context3(decoder), &ReleaseAVCodecContext);
        if (avcodec_parameters_to_context(m_video_codec_context.get(), stream->codecpar) < 0) {
            LOG_ERROR(Lib_AvPlayer, "Could not copy stream {} avcodec parameters to context.",
                      m_video_stream_index.value());
            return false;
        }
        // Frame threads delay output by thread_count - 1 frames, inside the decode-ahead queue; timestamps and order
        // are the codec's either way.
        m_video_codec_context->thread_count = VideoDecoderThreads(
            std::thread::hardware_concurrency(),
            (decoder->capabilities & (AV_CODEC_CAP_FRAME_THREADS | AV_CODEC_CAP_SLICE_THREADS)) != 0);
        m_video_codec_context->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
        if (avcodec_open2(m_video_codec_context.get(), decoder, nullptr) < 0) {
            LOG_ERROR(Lib_AvPlayer, "Could not open avcodec for video stream {}.",
                      m_video_stream_index.value());
            return false;
        }
        const int active = m_video_codec_context->active_thread_type;
        m_stats_facts = {decoder->name, (decoder->capabilities & AV_CODEC_CAP_HARDWARE) ? "hardware" : "software",
                         m_video_codec_context->width, m_video_codec_context->height,
                         stream->avg_frame_rate.den > 0 ? av_q2d(stream->avg_frame_rate) : 0.0,
                         active ? m_video_codec_context->thread_count : 1,
                         (active & FF_THREAD_FRAME) ? "frame" : (active & FF_THREAD_SLICE) ? "slice" : "single",
                         kAvioBufferSize / 1024};
        const auto pitch = Common::AlignUp<u32>(m_video_codec_context->width, 64);
        const auto height = Common::AlignUp<u32>(m_video_codec_context->height, 16);
        const auto size = (pitch * height * 3) / 2;
        for (u64 index = 0; index < m_max_num_video_framebuffers; ++index) {
            GuestBuffer buffer(m_memory_replacement, 0x100, size, true);
            const auto address = reinterpret_cast<VAddr>(buffer.GetBuffer());
            VideoWatch::Register(address, size);
            m_watched_video_buffers.push_back(address);
            m_video_buffers.Push(std::move(buffer));
        }
    }
    if (m_audio_stream_index) {
        const auto stream_index = m_streams[m_audio_stream_index.value()].ffmpeg_index;
        const auto stream = m_avformat_context->streams[stream_index];
        avformat_seek_file(m_avformat_context.get(), int(stream_index), 0, 0, stream->duration, 0);
        const auto decoder = avcodec_find_decoder(stream->codecpar->codec_id);
        if (decoder == nullptr) {
            return false;
        }
        m_audio_codec_context =
            AVCodecContextPtr(avcodec_alloc_context3(decoder), &ReleaseAVCodecContext);
        if (avcodec_parameters_to_context(m_audio_codec_context.get(), stream->codecpar) < 0) {
            LOG_ERROR(Lib_AvPlayer, "Could not copy stream {} avcodec parameters to context.",
                      m_audio_stream_index.value());
            return false;
        }
        if (avcodec_open2(m_audio_codec_context.get(), decoder, nullptr) < 0) {
            LOG_ERROR(Lib_AvPlayer, "Could not open avcodec for audio stream {}.",
                      m_audio_stream_index.value());
            return false;
        }
        constexpr u8 max_channels = 8;
        constexpr size_t max_sample_size = sizeof(s32);
        const auto size = max_channels * max_sample_size * 1024;
        for (u64 index = 0; index < (m_max_num_video_framebuffers * 2); ++index) {
            m_audio_buffers.Push(GuestBuffer(m_memory_replacement, 0x10, size, false));
        }
    }
    m_demuxer_thread.Run([this](std::stop_token stop) { this->DemuxerThread(stop); });
    // A decoder without a codec context would drain a null context at the end of the file.
    if (m_video_stream_index) {
        m_video_decoder_thread.Run([this](std::stop_token stop) { this->VideoDecoderThread(stop); });
    }
    if (m_audio_stream_index) {
        m_audio_decoder_thread.Run([this](std::stop_token stop) { this->AudioDecoderThread(stop); });
    }
    m_start_time = std::chrono::high_resolution_clock::now();
    {
        std::scoped_lock stats_lock(m_stats_mutex);
        m_stats_since = std::chrono::steady_clock::now();
        m_last_shown.store(0, std::memory_order_relaxed);
        m_first_empty_poll.store(0, std::memory_order_relaxed);
        m_sync.Reset(s64(m_duration));
    }
    return true;
}

bool AvPlayerSource::Stop() {
    std::unique_lock lock(m_state_mutex);

    // The demuxer releases its own thread at the end of the file, but the player still has to be stopped.
    if (!HasRunningThreads() && !m_start_time.has_value()) {
        return false;
    }

    StopWorkers();

    m_last_audio_ts.reset();
    m_last_data_time.reset();
    m_start_time.reset();
    m_pause_time = {};
    m_pause_duration = {};

    m_is_paused = false;
    m_demux_ended = false;
    m_is_eof = false;

    return true;
}

void AvPlayerSource::StopWorkers() {
    ReportStats(true);
    dcpgpu_startup_video_ended(this);
    m_video_decoder_thread.Stop();
    m_audio_decoder_thread.Stop();
    m_demuxer_thread.Stop();

    if (m_up_data_streamer) {
        m_up_data_streamer->Reset();
    }

    m_current_audio_frame.reset();
    m_current_video_frame.reset();

    for (const VAddr address : m_watched_video_buffers) {
        VideoWatch::Unregister(address);
    }
    m_watched_video_buffers.clear();
    m_held_video_buffers.Clear();
    m_video_buffers.Clear();
    m_audio_buffers.Clear();
    m_audio_packets.Clear();
    m_video_packets.Clear();
    m_audio_frames.Clear();
    m_video_frames.Clear();
}

void AvPlayerSource::Pause() {
    m_pause_time = std::chrono::high_resolution_clock::now();
    m_is_paused = true;
}

void AvPlayerSource::Resume() {
    if (!m_is_paused) {
        return;
    }
    m_pause_duration += std::chrono::high_resolution_clock::now() - m_pause_time;
    m_is_paused = false;
}

bool AvPlayerSource::GetVideoData(AvPlayerFrameInfo& video_info) {
    AvPlayerFrameInfoEx info{};
    if (!GetVideoData(info)) {
        return false;
    }
    video_info = {};
    video_info.timestamp = u64(info.timestamp);
    video_info.p_data = reinterpret_cast<u8*>(info.p_data);
    video_info.details.video.aspect_ratio = info.details.video.aspect_ratio;
    video_info.details.video.width = info.details.video.width;
    video_info.details.video.height = info.details.video.height;
    return true;
}

bool AvPlayerSource::GetVideoData(AvPlayerFrameInfoEx& video_info) {
    if (!IsActive()) {
        return false;
    }
    if (m_is_paused) {
        return false;
    }

    ReleaseHeldBuffers();
    if (m_video_frames.Size() == 0) {
        m_stats.empty_polls.fetch_add(1, std::memory_order_relaxed);
        std::chrono::steady_clock::rep none = 0;
        m_first_empty_poll.compare_exchange_strong(none, std::chrono::steady_clock::now().time_since_epoch().count(),
                                                   std::memory_order_relaxed);
        ReportStats(false);
        return false;
    }

    const auto current_time = CurrentTime();
    const auto& new_frame = m_video_frames.Front();
    if (m_state.GetSyncMode() == AvPlayerAvSyncMode::Default) {
        if (new_frame.info.timestamp > current_time) {
            return false;
        }
    }

    if (m_current_video_frame.has_value()) {
        HoldShownBuffer(std::move(m_current_video_frame->buffer));
        m_current_video_frame.reset();
    }

    auto frame = m_video_frames.Pop();
    video_info = frame->info;
    VideoWatch::Set(reinterpret_cast<VAddr>(frame->buffer.GetBuffer()), VideoWatch::State::Shown);
    CaptureShownFrame(frame->buffer, frame->info);

    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto previous = m_last_shown.exchange(now, std::memory_order_relaxed);
    const auto first_empty = m_first_empty_poll.exchange(0, std::memory_order_relaxed);
    if (previous != 0) {
        const auto since = [now](std::chrono::steady_clock::rep then) {
            return u64(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::duration(now - then)).count());
        };
        m_stats.OnGap(since(previous), first_empty != 0 ? since(first_empty) : 0);
    }
    m_stats.shown.fetch_add(1, std::memory_order_relaxed);
    m_sync.OnVideo(s64(video_info.timestamp));
    m_current_video_frame = std::move(frame);
    dcpgpu_startup_video_frame(this);
    ReportStats(false);
    return true;
}

void AvPlayerSource::HoldShownBuffer(GuestBuffer buffer) {
    VideoWatch::Set(reinterpret_cast<VAddr>(buffer.GetBuffer()), VideoWatch::State::Held);
    m_held_video_buffers.Push(HeldBuffer{std::move(buffer), dcpgpu_frames_prepared() + kHeldFrames});
}

void AvPlayerSource::ReleaseHeldBuffers() {
    const u64 prepared = dcpgpu_frames_prepared();
    bool released = false;
    while (m_held_video_buffers.Size() != 0) {
        // Never starve the decoder: while it waits for a buffer with nothing decoded, the oldest held one goes back.
        const bool starving = m_video_decoder_waits.load(std::memory_order_acquire) && m_video_frames.Size() == 0 &&
                              m_video_buffers.Size() == 0;
        if (m_held_video_buffers.Front().release_at > prepared && !starving) {
            break;
        }
        auto held = m_held_video_buffers.Pop();
        if (!held.has_value()) {
            break;
        }
        if (held->release_at > prepared) {
            m_stats.forced_releases.fetch_add(1, std::memory_order_relaxed);
        }
        VideoWatch::Set(reinterpret_cast<VAddr>(held->buffer.GetBuffer()), VideoWatch::State::Decoder);
        m_video_buffers.Push(std::move(held->buffer));
        released = true;
    }
    if (released) {
        m_video_buffers_cv.Notify();
    }
}

// SOS_PIXEL_DIAG=1 (Recovery: capture next start): one line for each of the first frames the game takes, to tell a
// repeated or out-of-order frame from a torn upload when video flickers.
void AvPlayerSource::CaptureShownFrame(const GuestBuffer& buffer, const AvPlayerFrameInfoEx& info) {
    constexpr u64 kCapturedFrames = 120;
    static const bool enabled = [] {
        const char* value = std::getenv("SOS_PIXEL_DIAG");
        return value != nullptr && value[0] == '1';
    }();
    if (!enabled || m_captured_frames >= kCapturedFrames) {
        return;
    }
    ++m_captured_frames;
    const u32 pitch = info.details.video.pitch;
    const u32 height = info.details.video.height;
    const u64 luma = u64(pitch) * height;
    const auto* bytes = buffer.GetBuffer();
    // A sampled FNV-1a over the luma plane: equal frames give equal values, the cost stays under 64 KiB per frame.
    u64 hash = 1469598103934665603ull;
    const u64 step = luma > 65536 ? luma / 65536 : 1;
    for (u64 offset = 0; offset < luma && offset < buffer.Size(); offset += step) {
        hash = (hash ^ bytes[offset]) * 1099511628211ull;
    }
    std::printf("AvPlayer frame: #%llu pts %llu ms buffer 0x%llx luma %016llx | prepared %llu, held %zu, decoded "
                "queue %zu, free %zu, gpu uploads %llu held %llu reused %llu\n",
                static_cast<unsigned long long>(m_captured_frames), static_cast<unsigned long long>(info.timestamp),
                static_cast<unsigned long long>(reinterpret_cast<VAddr>(bytes)), static_cast<unsigned long long>(hash),
                static_cast<unsigned long long>(dcpgpu_frames_prepared()), m_held_video_buffers.Size(),
                m_video_frames.Size(), m_video_buffers.Size(),
                static_cast<unsigned long long>(VideoWatch::g_counters.uploads.load(std::memory_order_relaxed)),
                static_cast<unsigned long long>(VideoWatch::g_counters.held_uploads.load(std::memory_order_relaxed)),
                static_cast<unsigned long long>(VideoWatch::g_counters.reused_uploads.load(std::memory_order_relaxed)));
    std::fflush(stdout);
}

bool AvPlayerSource::GetAudioData(AvPlayerFrameInfo& audio_info) {
    if (!IsActive() || m_is_paused) {
        return false;
    }

    if (m_audio_frames.Size() == 0) {
        m_stats.audio_empty_polls.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    if (m_current_audio_frame.has_value()) {
        m_audio_buffers.Push(std::move(m_current_audio_frame->buffer));
        m_current_audio_frame.reset();
        m_audio_buffers_cv.Notify();
    }

    auto frame = m_audio_frames.Pop();
    m_last_audio_ts = frame->info.timestamp;
    m_stats.audio_shown.fetch_add(1, std::memory_order_relaxed);
    m_sync.OnAudio(s64(frame->info.timestamp), std::chrono::duration_cast<std::chrono::milliseconds>(
                                                   std::chrono::steady_clock::now().time_since_epoch())
                                                   .count());
    m_last_data_time = std::chrono::high_resolution_clock::now();
    m_pause_duration = std::chrono::high_resolution_clock::duration(0);

    audio_info = {};
    audio_info.timestamp = frame->info.timestamp;
    audio_info.p_data = reinterpret_cast<u8*>(frame->info.p_data);
    audio_info.details.audio.sample_rate = frame->info.details.audio.sample_rate;
    audio_info.details.audio.size = frame->info.details.audio.size;
    audio_info.details.audio.channel_count = frame->info.details.audio.channel_count;
    m_current_audio_frame = std::move(frame);
    return true;
}

u64 AvPlayerSource::DurationMillis() const {
    if (m_avformat_context == nullptr) {
        return 0;
    }

    u64 duration = 0;
    const auto add_stream_duration = [&](std::optional<s32> stream_index) {
        if (!stream_index.has_value()) {
            return;
        }
        if (stream_index.value() < 0) {
            return;
        }
        const auto index = m_streams[stream_index.value()].ffmpeg_index;
        if (index >= m_streams.size()) {
            return;
        }
        const auto stream = m_avformat_context->streams[index];
        if (stream == nullptr) {
            return;
        }
        duration = std::max(duration, StreamDurationMillis(*m_avformat_context, *stream));
    };

    add_stream_duration(m_video_stream_index);
    add_stream_duration(m_audio_stream_index);

    if (duration == 0) {
        for (u32 index = 0; index < m_avformat_context->nb_streams; ++index) {
            const auto stream = m_avformat_context->streams[index];
            if (stream != nullptr) {
                duration = std::max(duration, StreamDurationMillis(*m_avformat_context, *stream));
            }
        }
    }

    return duration;
}

u64 AvPlayerSource::CurrentTime() {
    if (!m_start_time.has_value()) {
        return 0;
    }

    if (m_is_eof && !IsActive()) {
        return m_duration;
    }
    if (!IsActive()) {
        return 0;
    }

    using namespace std::chrono;
    const auto now = m_is_paused.load() ? m_pause_time : high_resolution_clock::now();
    if (m_audio_stream_index) {
        const auto last_audio = m_last_data_time.value_or(now);
        const auto elapsed =
            duration_cast<milliseconds>(now - last_audio - m_pause_duration).count();
        return m_last_audio_ts.value_or(0) + elapsed;
    }

    const auto elapsed =
        duration_cast<milliseconds>(now - m_start_time.value() - m_pause_duration).count();
    if (elapsed <= 0) {
        return 0;
    }
    const auto current_time = u64(elapsed);
    return m_duration != 0 && current_time > m_duration ? m_duration : current_time;
}

bool AvPlayerSource::IsActive() {
    return !m_is_eof || m_audio_packets.Size() != 0 || m_video_packets.Size() != 0 ||
           m_video_frames.Size() != 0 || m_audio_frames.Size() != 0;
}

void AvPlayerSource::ReleaseAVPacket(AVPacket* packet) {
    if (packet != nullptr) {
        av_packet_free(&packet);
    }
}

void AvPlayerSource::ReleaseAVFrame(AVFrame* frame) {
    if (frame != nullptr) {
        av_frame_free(&frame);
    }
}

void AvPlayerSource::ReleaseAVCodecContext(AVCodecContext* context) {
    if (context != nullptr) {
        avcodec_free_context(&context);
    }
}

void AvPlayerSource::ReleaseSWRContext(SwrContext* context) {
    if (context != nullptr) {
        swr_free(&context);
    }
}

void AvPlayerSource::ReleaseSWSContext(SwsContext* context) {
    if (context != nullptr) {
        sws_freeContext(context);
    }
}

void AvPlayerSource::ReleaseAVFormatContext(AVFormatContext* context) {
    if (context != nullptr) {
        avformat_close_input(&context);
    }
}

void AvPlayerSource::DemuxerThread(std::stop_token stop) {
    using namespace std::chrono;
    Common::SetCurrentThreadName("shadPS4:AvDemuxer");

    if (!m_audio_stream_index.has_value() && !m_video_stream_index.has_value()) {
        LOG_WARNING(Lib_AvPlayer, "Could not start DEMUXER thread. No streams enabled.");
        return;
    }
    LOG_INFO(Lib_AvPlayer, "Demuxer Thread started");
    const int video_ffmpeg_index =
        m_video_stream_index ? int(m_streams[m_video_stream_index.value()].ffmpeg_index) : -1;
    const int audio_ffmpeg_index =
        m_audio_stream_index ? int(m_streams[m_audio_stream_index.value()].ffmpeg_index) : -1;

    bool natural_eof = false;
    u64 packets_since_start = 0;
    while (!stop.stop_requested()) {
        if (DemuxQueuesFull()) {
            // A decoder taking a packet wakes it; the timeout covers queues emptied any other way.
            m_demux_space_cv.WaitFor(stop, milliseconds(50), [this] { return !DemuxQueuesFull(); });
            continue;
        }
        AVPacketPtr up_packet(av_packet_alloc(), &ReleaseAVPacket);
        const auto res = av_read_frame(m_avformat_context.get(), up_packet.get());
        if (res < 0) {
            if (res == AVERROR_EOF) {
                // A pass that read nothing cannot loop: looping it again would only repeat the warning.
                if (m_is_looping && packets_since_start != 0 && SeekToStart()) {
                    LOG_INFO(Lib_AvPlayer, "EOF reached in demuxer. Looping the source...");
                    m_state.OnWarning(ORBIS_AVPLAYER_ERROR_WAR_LOOPING_BACK);
                    m_stats.loops.fetch_add(1, std::memory_order_relaxed);
                    packets_since_start = 0;
                    continue;
                } else {
                    if (m_is_looping) {
                        LOG_ERROR(Lib_AvPlayer, "Could not loop the source back to its start ({} packets read).",
                                  packets_since_start);
                    }
                    LOG_INFO(Lib_AvPlayer, "EOF reached in demuxer. Exiting.");
                    natural_eof = true;
                    break;
                }
            } else {
                LOG_ERROR(Lib_AvPlayer, "Could not read AV frame: error = {}", res);
                m_state.OnError();
                return;
            }
            break;
        }
        ++packets_since_start;
        if (up_packet->stream_index == video_ffmpeg_index) {
            m_video_packets.Push(std::move(up_packet));
            m_video_packets_cv.Notify();
        } else if (up_packet->stream_index == audio_ffmpeg_index) {
            m_audio_packets.Push(std::move(up_packet));
            m_audio_packets_cv.Notify();
        }
    }

    if (!natural_eof) {
        return;
    }
    m_demux_ended = true;

    m_video_packets_cv.Notify();
    m_audio_packets_cv.Notify();
    m_video_frames_cv.Notify();
    m_audio_frames_cv.Notify();
    m_video_buffers_cv.Notify();
    m_audio_buffers_cv.Notify();

    m_video_decoder_thread.Join();
    m_audio_decoder_thread.Join();
    m_is_eof = true;
    m_state.OnEOF();

    LOG_INFO(Lib_AvPlayer, "Demuxer Thread exited normally");
    m_demuxer_thread.Join();
}

// The game takes audio frames faster than they play: with only the joint limit the demuxer followed the audio, queued
// the rest of the video's packets and looped the file seconds before the game had shown its end.
bool AvPlayerSource::DemuxQueuesFull() {
    const auto video = m_video_packets.Size();
    return video >= kMaxVideoPackets ||
           (video > 30 && (!m_audio_stream_index.has_value() || m_audio_packets.Size() > 8));
}

void AvPlayerSource::ReportStats(bool final) {
    constexpr auto kInterval = std::chrono::seconds(5);
    std::unique_lock lock(m_stats_mutex, std::try_to_lock);
    if (!lock.owns_lock() || m_stats_since == std::chrono::steady_clock::time_point{}) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!final && now - m_stats_since < kInterval) {
        return;
    }
    PlaybackSample sample = m_stats_totals.Take(m_stats);
    if (final && sample.shown == 0 && sample.decoded == 0) {
        m_stats_since = {};
        return;
    }
    sample.sync = m_sync.Take();
    sample.video_frames = m_video_frames.Size();
    sample.video_packets = m_video_packets.Size();
    sample.audio_frames = m_audio_frames.Size();
    sample.audio_packets = m_audio_packets.Size();
    sample.held_buffers = m_held_video_buffers.Size();
    m_stats_totals.TakeUploads(VideoWatch::g_counters.uploads, VideoWatch::g_counters.held_uploads,
                               VideoWatch::g_counters.reused_uploads, sample);
    size_t host_records = 0;
    runtime_thread_host_counts(&sample.guest.host_threads_live, &sample.guest.host_threads_released, &host_records);
    guest_cpu_stats(&sample.guest.cpu);
    // A player the game stopped polling is closed later: its last line covers the time up to the last frame.
    auto until = now;
    const std::chrono::steady_clock::time_point last_shown{
        std::chrono::steady_clock::duration(m_last_shown.load(std::memory_order_relaxed))};
    if (final && sample.shown != 0 && last_shown > m_stats_since) {
        until = last_shown;
    }
    const double seconds = std::chrono::duration<double>(until - m_stats_since).count();
    const double idle = std::chrono::duration<double>(now - until).count();
    m_stats_since = final ? std::chrono::steady_clock::time_point{} : now;
    const std::string line = FormatPlaybackStats(m_stats_facts, sample, seconds);
    if (final) {
        std::printf("%s (end, %.1f s after the last frame)\n", line.c_str(), idle);
    } else {
        std::printf("%s\n", line.c_str());
    }
    std::fflush(stdout);
}

// Through the demuxer's index only. An avio_seek to byte 0 first makes FFmpeg's mov demuxer restart its root atom parse:
// it drops the sample index, skips the moov it already read and reports the end of the file on every later read.
bool AvPlayerSource::SeekToStart() {
    bool seeked = true;
    for (const auto& stream_index : {m_video_stream_index, m_audio_stream_index}) {
        if (!stream_index.has_value()) {
            continue;
        }
        const auto index = m_streams[stream_index.value()].ffmpeg_index;
        const auto stream = m_avformat_context->streams[index];
        if (avformat_seek_file(m_avformat_context.get(), int(index), 0, 0, stream->duration, 0) < 0) {
            seeked = false;
        }
    }
    return seeked;
}

static void RepeatLastRow(u8* plane, u32 pitch, u32 width, u32 rows, u32 padded_rows) {
    for (u32 y = rows; y < padded_rows && rows != 0; ++y) {
        std::memcpy(plane + u64(y) * pitch, plane + u64(rows - 1) * pitch, width);
    }
}

// Into the guest buffer in the layout CopyNV12Data writes, so a frame costs no intermediate NV12 picture and copy.
bool AvPlayerSource::ConvertVideoFrame(const AVFrame& frame, GuestBuffer& buffer) {
    const auto pitch = Common::AlignUp<u32>(frame.width, 64);
    const auto height = Common::AlignUp<u32>(frame.height, 16);
    if ((u64(pitch) * height * 3) / 2 > buffer.Size()) {
        LOG_ERROR(Lib_AvPlayer, "A {}x{} frame does not fit its video buffer", frame.width, frame.height);
        return false;
    }
    if (m_sws_context == nullptr) {
        m_sws_context =
            SWSContextPtr(sws_getContext(frame.width, frame.height, AVPixelFormat(frame.format), frame.width,
                                         frame.height, AV_PIX_FMT_NV12, SWS_FAST_BILINEAR, nullptr, nullptr, nullptr),
                          &ReleaseSWSContext);
        if (m_sws_context == nullptr) {
            LOG_ERROR(Lib_AvPlayer, "No NV12 conversion from pixel format {}", frame.format);
            return false;
        }
    }
    u8* const luma = buffer.GetBuffer();
    u8* const chroma = luma + u64(pitch) * height;
    u8* const planes[4] = {luma, chroma, nullptr, nullptr};
    const int strides[4] = {int(pitch), int(pitch), 0, 0};
    const auto res = sws_scale(m_sws_context.get(), frame.data, frame.linesize, 0, frame.height, planes, strides);
    if (res < 0) {
        LOG_ERROR(Lib_AvPlayer, "Could not convert to NV12: {}", av_err2str(res));
        return false;
    }
    RepeatLastRow(luma, pitch, u32(frame.width), u32(frame.height), height);
    RepeatLastRow(chroma, pitch, u32(frame.width), u32(frame.height) / 2, height / 2);
    return true;
}

static u64 FrameTimestampMillis(const AVFrame& frame, AVRational time_base) {
    auto timestamp = frame.best_effort_timestamp;
    if (timestamp == AV_NOPTS_VALUE) {
        timestamp = frame.pts;
    }
    if (timestamp == AV_NOPTS_VALUE) {
        timestamp = frame.pkt_dts;
    }
    if (timestamp == AV_NOPTS_VALUE || timestamp < 0 || time_base.den <= 0) {
        return 0;
    }

    const auto millis = av_rescale_q(timestamp, time_base, AVRational{1, 1000});
    return millis > 0 ? u64(millis) : 0;
}

Frame AvPlayerSource::PrepareVideoFrame(GuestBuffer buffer, const AVFrame& frame) {
    ASSERT(frame.format == AV_PIX_FMT_NV12);
    Videodec::CopyNV12Data(buffer.GetBuffer(), buffer.Size(), frame);
    return DescribeVideoFrame(std::move(buffer), frame);
}

// `frame` is the decoded picture; the guest buffer already holds it as NV12.
Frame AvPlayerSource::DescribeVideoFrame(GuestBuffer buffer, const AVFrame& frame) {
    auto p_buffer = buffer.GetBuffer();
    const auto stream_index = m_streams[m_video_stream_index.value()].ffmpeg_index;
    const auto stream = m_avformat_context->streams[stream_index];
    const auto timestamp = FrameTimestampMillis(frame, stream->time_base);

    const auto width = Common::AlignUp<u32>(frame.width, 16);
    const auto pitch = Common::AlignUp<u32>(frame.width, 64);
    const auto height = Common::AlignUp<u32>(frame.height, 16);
    Core::Memory::Instance()->InvalidateMemory(reinterpret_cast<VAddr>(p_buffer),
                                               (u64(pitch) * height * 3) / 2);

    return Frame{
        .buffer = std::move(buffer),
        .info =
            {
                .p_data = p_buffer,
                .timestamp = timestamp,
                .details =
                    {
                        .video =
                            {
                                .width = width,
                                .height = height,
                                .aspect_ratio = (float)av_q2d(frame.sample_aspect_ratio),
                                .crop_left_offset = u32(frame.crop_left),
                                .crop_right_offset = u32(frame.crop_right + (pitch - frame.width)),
                                .crop_top_offset = u32(frame.crop_top),
                                .crop_bottom_offset =
                                    u32(frame.crop_bottom + (height - frame.height)),
                                .pitch = pitch,
                                .luma_bit_depth = 8,
                                .chroma_bit_depth = 8,
                            },
                    },
            },
    };
}

void AvPlayerSource::VideoDecoderThread(std::stop_token stop) {
    using namespace std::chrono;
    Common::SetCurrentThreadName("shadPS4:AvVideoDecoder");

    LOG_INFO(Lib_AvPlayer, "Video Decoder Thread started");
    int res = 0;
    // Time in the codec since the last frame it gave: the packets sent for it and the polls that found none.
    u64 decode_ns = 0;
    // avcodec_receive_frame unreferences it first, so one frame serves the whole stream.
    const auto up_frame = AVFramePtr(av_frame_alloc(), &ReleaseAVFrame);
    if (up_frame == nullptr) {
        m_state.OnError();
        return;
    }
    // False when the thread must leave because of a codec error.
    const auto receive_frames = [&]() {
        while (res >= 0) {
            if (m_video_buffers.Size() == 0) {
                m_video_decoder_waits.store(true, std::memory_order_release);
                const bool got_buffer = m_video_buffers_cv.Wait(stop, [this] { return m_video_buffers.Size() != 0; });
                m_video_decoder_waits.store(false, std::memory_order_release);
                if (!got_buffer) {
                    break;
                }
            }
            const auto receive_started = steady_clock::now();
            res = avcodec_receive_frame(m_video_codec_context.get(), up_frame.get());
            decode_ns += u64(duration_cast<nanoseconds>(steady_clock::now() - receive_started).count());
            if (res < 0) {
                if (res == AVERROR_EOF) {
                    LOG_INFO(Lib_AvPlayer, "EOF reached in video decoder");
                } else if (res != AVERROR(EAGAIN)) {
                    LOG_ERROR(Lib_AvPlayer,
                              "Could not receive frame from the video codec. Error = {}",
                              av_err2str(res));
                    m_state.OnError();
                    return false;
                }
            } else {
                auto buffer = m_video_buffers.Pop();
                if (!buffer.has_value()) {
                    // Video buffers queue was cleared. This means that player was stopped.
                    break;
                }
                m_stats.decoded.fetch_add(1, std::memory_order_relaxed);
                m_stats.decode_ns.fetch_add(decode_ns, std::memory_order_relaxed);
                RaiseTo(m_stats.decode_peak_ns, decode_ns);
                decode_ns = 0;
                const auto convert_started = steady_clock::now();
                const auto address = reinterpret_cast<VAddr>(buffer->GetBuffer());
                if (up_frame->format != AV_PIX_FMT_NV12) {
                    if (!ConvertVideoFrame(*up_frame, buffer.value())) {
                        m_state.OnError();
                        return false;
                    }
                    auto frame = DescribeVideoFrame(std::move(buffer.value()), *up_frame);
                    VideoWatch::Set(address, VideoWatch::State::Queued);
                    m_video_frames.Push(std::move(frame));
                } else {
                    auto frame = PrepareVideoFrame(std::move(buffer.value()), *up_frame);
                    VideoWatch::Set(address, VideoWatch::State::Queued);
                    m_video_frames.Push(std::move(frame));
                }
                av_frame_unref(up_frame.get());
                m_stats.convert_ns.fetch_add(u64(duration_cast<nanoseconds>(steady_clock::now() - convert_started).count()),
                                             std::memory_order_relaxed);
                m_video_frames_cv.Notify();
            }
        }
        return true;
    };

    bool flushed = false;
    while (!stop.stop_requested()) {
        if (m_video_packets.Size() == 0) {
            if (m_demux_ended) {
                // The decoder holds delayed frames until it is told that no more packets come.
                if (!flushed) {
                    flushed = true;
                    res = avcodec_send_packet(m_video_codec_context.get(), nullptr);
                    if (!receive_frames()) {
                        return;
                    }
                }
                break;
            }
            m_video_packets_cv.Wait(stop, [this] { return m_video_packets.Size() != 0 || m_demux_ended; });
            continue;
        }
        const auto packet = m_video_packets.Pop();
        if (!packet.has_value()) {
            continue;
        }
        m_demux_space_cv.Notify();

        const auto send_started = steady_clock::now();
        res = avcodec_send_packet(m_video_codec_context.get(), packet->get());
        decode_ns += u64(duration_cast<nanoseconds>(steady_clock::now() - send_started).count());
        if (res < 0 && res != AVERROR(EAGAIN)) {
            m_state.OnError();
            LOG_ERROR(Lib_AvPlayer, "Could not send packet to the video codec. Error = {}",
                      av_err2str(res));
            return;
        }
        if (!receive_frames()) {
            return;
        }
    }

    LOG_INFO(Lib_AvPlayer, "Video Decoder Thread exited normally");
    m_video_decoder_thread.Join();
}

AvPlayerSource::AVFramePtr AvPlayerSource::ConvertAudioFrame(const AVFrame& frame) {
    auto pcm16_frame = AVFramePtr{av_frame_alloc(), &ReleaseAVFrame};
    pcm16_frame->best_effort_timestamp = frame.best_effort_timestamp;
    pcm16_frame->pts = frame.pts;
    pcm16_frame->pkt_dts = frame.pkt_dts < 0 ? 0 : frame.pkt_dts;
    pcm16_frame->format = AV_SAMPLE_FMT_S16;
    pcm16_frame->ch_layout = frame.ch_layout;
    pcm16_frame->sample_rate = frame.sample_rate;

    if (m_swr_context == nullptr) {
        SwrContext* swr_context = nullptr;
        AVChannelLayout in_ch_layout = frame.ch_layout;
        AVChannelLayout out_ch_layout = frame.ch_layout;
        swr_alloc_set_opts2(&swr_context, &out_ch_layout, AV_SAMPLE_FMT_S16, frame.sample_rate,
                            &in_ch_layout, AVSampleFormat(frame.format), frame.sample_rate, 0,
                            nullptr);
        m_swr_context = SWRContextPtr(swr_context, &ReleaseSWRContext);
        swr_init(m_swr_context.get());
    }
    const auto res = swr_convert_frame(m_swr_context.get(), pcm16_frame.get(), &frame);
    if (res < 0) {
        LOG_ERROR(Lib_AvPlayer, "Could not convert to NV12: {}", av_err2str(res));
        return AVFramePtr{nullptr, &ReleaseAVFrame};
    }
    return pcm16_frame;
}

Frame AvPlayerSource::PrepareAudioFrame(GuestBuffer buffer, const AVFrame& frame) {
    ASSERT(frame.format == AV_SAMPLE_FMT_S16);
    ASSERT(frame.nb_samples <= 1024);

    auto p_buffer = buffer.GetBuffer();
    const auto size = frame.ch_layout.nb_channels * frame.nb_samples * sizeof(u16);
    std::memcpy(p_buffer, frame.data[0], size);

    const auto stream_index = m_streams[m_audio_stream_index.value()].ffmpeg_index;
    const auto stream = m_avformat_context->streams[stream_index];
    const auto timestamp = FrameTimestampMillis(frame, stream->time_base);

    return Frame{
        .buffer = std::move(buffer),
        .info =
            {
                .p_data = p_buffer,
                .timestamp = timestamp,
                .details =
                    {
                        .audio =
                            {
                                .channel_count = u16(frame.ch_layout.nb_channels),
                                .sample_rate = u32(frame.sample_rate),
                                .size = u32(size),
                            },
                    },
            },
    };
}

void AvPlayerSource::AudioDecoderThread(std::stop_token stop) {
    using namespace std::chrono;
    Common::SetCurrentThreadName("shadPS4:AvAudioDecoder");

    LOG_INFO(Lib_AvPlayer, "Audio Decoder Thread started");
    int res = 0;
    // False when the thread must leave because of a codec error.
    const auto receive_frames = [&]() {
        while (res >= 0) {
            if (m_audio_buffers.Size() == 0 &&
                !m_audio_buffers_cv.Wait(stop, [this] { return m_audio_buffers.Size() != 0; })) {
                break;
            }

            auto up_frame = AVFramePtr(av_frame_alloc(), &ReleaseAVFrame);
            res = avcodec_receive_frame(m_audio_codec_context.get(), up_frame.get());
            if (res < 0) {
                if (res == AVERROR_EOF) {
                    LOG_INFO(Lib_AvPlayer, "EOF reached in audio decoder");
                } else if (res != AVERROR(EAGAIN)) {
                    m_state.OnError();
                    LOG_ERROR(Lib_AvPlayer,
                              "Could not receive frame from the audio codec. Error = {}",
                              av_err2str(res));
                    return false;
                }
            } else {
                auto buffer = m_audio_buffers.Pop();
                if (!buffer.has_value()) {
                    // Audio buffers queue was cleared. This means that player was stopped.
                    break;
                }
                if (up_frame->format != AV_SAMPLE_FMT_S16) {
                    const auto pcm16_frame = ConvertAudioFrame(*up_frame);
                    m_audio_frames.Push(PrepareAudioFrame(std::move(buffer.value()), *pcm16_frame));
                } else {
                    m_audio_frames.Push(PrepareAudioFrame(std::move(buffer.value()), *up_frame));
                }
                m_audio_frames_cv.Notify();
            }
        }
        return true;
    };

    bool flushed = false;
    while (!stop.stop_requested()) {
        if (m_audio_packets.Size() == 0) {
            if (m_demux_ended) {
                if (!flushed) {
                    flushed = true;
                    res = avcodec_send_packet(m_audio_codec_context.get(), nullptr);
                    if (!receive_frames()) {
                        return;
                    }
                }
                break;
            }
            m_audio_packets_cv.Wait(stop, [this] { return m_audio_packets.Size() != 0 || m_demux_ended; });
            continue;
        }
        const auto packet = m_audio_packets.Pop();
        if (!packet.has_value()) {
            continue;
        }
        m_demux_space_cv.Notify();
        res = avcodec_send_packet(m_audio_codec_context.get(), packet->get());
        if (res < 0 && res != AVERROR(EAGAIN)) {
            m_state.OnError();
            LOG_ERROR(Lib_AvPlayer, "Could not send packet to the audio codec. Error = {}",
                      av_err2str(res));
            return;
        }
        if (!receive_frames()) {
            return;
        }
    }

    LOG_INFO(Lib_AvPlayer, "Audio Decoder Thread exited normally");
    m_audio_decoder_thread.Join();
}

bool AvPlayerSource::HasRunningThreads() const {
    return m_demuxer_thread.Joinable() || m_video_decoder_thread.Joinable() ||
           m_audio_decoder_thread.Joinable();
}

} // namespace Libraries::AvPlayer
