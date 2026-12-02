// SPDX-License-Identifier: GPL-2.0-or-later
#include "dcp_stream.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#include "dcp_stream_codec.h"
#include "online/stream_audio.h"
#include "online/stream_playout.h"
#include "online/stream_protocol.h"
#include "online/stream_rate.h"
#include "online/stream_video.h"
#include "runtime.h"
#include "runtime_stream.h"

namespace {

namespace stream = sos::online::stream;
using Clock = std::chrono::steady_clock;

constexpr double kReportSeconds = 0.25;
constexpr double kHelloKeepAliveSeconds = 1.0;
constexpr double kGuestSilentSeconds = 6.0;
constexpr double kHostSilentSeconds = 8.0;
constexpr double kFirstPictureSeconds = 15.0;
constexpr double kStatsSeconds = 5.0;
constexpr double kReopenGapSeconds = 2.0;
constexpr int kMaxDecoderFailures = 3;

double Now() {
    return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
}

uint32_t EnvKbps() {
    const char* text = std::getenv("SOS_STREAM_KBPS");
    const long value = text ? std::strtol(text, nullptr, 10) : 0;
    return value >= long(stream::kMinKbps) && value <= long(stream::kMaxKbps) ? uint32_t(value) : stream::kStartKbps;
}

bool EnvSoftware() {
    const char* text = std::getenv("SOS_STREAM_SOFTWARE");
    return text && *text == '1';
}

void SleepUntil(double when) {
    const double wait = when - Now();
    if (wait > 0.0008) std::this_thread::sleep_for(std::chrono::duration<double>(wait - 0.0005));
}

// ---- Host -------------------------------------------------------------------------------------------------------------

class HostStream {
public:
    bool Start(uint32_t session, RuntimeStreamSend send, void* user) {
        Stop();
        std::lock_guard lifecycle(lifecycle_mutex_);
        session_ = session;
        send_ = send;
        user_ = user;
        origin_ = Now();
        congestion_ = stream::CongestionControl(EnvKbps());
        keys_ = stream::KeyFramePolicy{};
        pacer_ = stream::Pacer{};
        pacer_.SetRate(congestion_.kbps());
        mixer_ = stream::AudioMixer{};
        guest_seen_ = 0;
        fail_reason_.clear();
        guest_width_ = 1280;
        guest_height_ = 720;
        profile_ = stream::ProfileFor(congestion_.kbps(), 1280, 720);
        PublishProfile();
        mailbox_full_ = false;
        stream_id_ = uint16_t(stream_id_ + 1);
        frame_number_ = 0;
        packets_sent_ = bytes_sent_ = 0;
        send_failures_ = 0;
        state_ = RUNTIME_STREAM_CONNECTING;
        running_ = true;
        worker_ = std::thread([this] { EncodeLoop(); });
        std::printf("[ONLINE-STREAM] host started session=%08x\n", session);
        return true;
    }

    void Stop() {
        std::lock_guard lifecycle(lifecycle_mutex_);
        if (!running_.exchange(false) && !worker_.joinable()) return;
        wake_.notify_all();
        if (worker_.joinable()) worker_.join();
        {
            std::lock_guard lock(send_mutex_);
            stream::AudioMixer::Sink rest;
            mixer_.Finish(rest);
            send_ = nullptr;
        }
        state_ = RUNTIME_STREAM_IDLE;
        wants_frame_ = false;
        std::printf("[ONLINE-STREAM] host stopped\n");
    }

    void OnGuestPacket(const uint8_t* data, size_t size) {
        if (!running_) return;
        const auto type = stream::TypeOf(data, size);
        if (!type) return;
        const double now = Now();
        std::lock_guard lock(state_mutex_);
        if (*type == stream::PacketType::kHello) {
            const auto hello = stream::DecodeHello(data, size);
            if (!hello || hello->session != session_) return;
            guest_seen_ = now;
            guest_width_ = hello->width;
            guest_height_ = hello->height;
        } else if (*type == stream::PacketType::kReport) {
            const auto report = stream::DecodeReport(data, size);
            if (!report || report->session != session_ || report->stream != stream_id_) return;
            guest_seen_ = now;
            last_report_ = *report;
            if (congestion_.OnReport(*report, now)) {
                profile_request_ = true;
                std::printf("[ONLINE-STREAM] rate control kbps=%u loss=%u/%u queue=%ums\n", congestion_.kbps(), report->lost,
                            unsigned(report->received) + report->lost, report->queue_ms);
            }
        } else if (*type == stream::PacketType::kKeyRequest) {
            const auto request = stream::DecodeKeyRequest(data, size);
            if (!request || request->session != session_ || request->stream != stream_id_) return;
            guest_seen_ = now;
            keys_.Request(request->reason);
        }
    }

    void OnAudio(bool music, const int16_t* stereo, uint32_t frames) {
        if (!wants_frame_ || frames == 0) return;
        std::lock_guard lock(send_mutex_);
        if (!send_ || !running_) return;
        stream::AudioMixer::Sink chunks;
        mixer_.Add(music ? stream::PortRole::kMusic : stream::PortRole::kMain, stereo, frames, Now() - origin_, chunks);
        for (auto& chunk : chunks) {
            chunk.session = session_;
            SendLocked(stream::Encode(chunk));
        }
    }

    bool WantsFrame() const { return wants_frame_.load(); }
    bool WantsAudio() const { return wants_frame_.load(); }

    void CaptureSize(uint32_t& width, uint32_t& height) const {
        const uint64_t packed = capture_size_.load();
        width = uint32_t(packed & 0xffffffffu);
        height = uint32_t(packed >> 32);
    }

    void Submit(const uint8_t* bgra, uint32_t width, uint32_t height, uint32_t stride) {
        if (!running_ || !wants_frame_ || !bgra || width == 0 || height == 0) return;
        {
            std::lock_guard lock(mailbox_mutex_);
            frame_.resize(size_t(width) * size_t(height) * 4);
            for (uint32_t y = 0; y < height; ++y) {
                std::memcpy(frame_.data() + size_t(y) * width * 4, bgra + size_t(y) * stride, size_t(width) * 4);
            }
            frame_width_ = width;
            frame_height_ = height;
            frame_time_ = Now();
            mailbox_full_ = true;
        }
        wake_.notify_one();
    }

    RuntimeStreamState state() const { return state_.load(); }

private:
    void SetFailure(const std::string& why) {
        {
            std::lock_guard lock(state_mutex_);
            fail_reason_ = why;
        }
        state_ = RUNTIME_STREAM_FAILED;
    }

    void PublishProfile() {
        capture_size_ = uint64_t(profile_.width) | (uint64_t(profile_.height) << 32);
    }

    // Spoken for by the audio thread and the encoder thread, which both send.
    void SendLocked(const std::vector<uint8_t>& datagram) {
        if (!send_) return;
        if (send_(user_, datagram.data(), datagram.size())) {
            ++packets_sent_;
            bytes_sent_ += datagram.size();
        } else {
            ++send_failures_;
        }
    }

    void Reopen(const stream::Profile& wanted, double now) {
        std::string why;
        encoder_.Close();
        const auto preference = EnvSoftware() ? DcpStreamCodec::Preference::SoftwareOnly : DcpStreamCodec::Preference::Automatic;
        if (!encoder_.Open(wanted.width, wanted.height, wanted.fps, int(wanted.kbps), &why, preference)) {
            if (!failure_logged_) std::printf("[ONLINE-STREAM] host encoder unavailable: %s\n", why.c_str());
            failure_logged_ = true;
            SetFailure(why);
            return;
        }
        failure_logged_ = false;
        profile_ = wanted;
        stream_id_ = uint16_t(stream_id_ + 1);
        frame_number_ = 0;
        last_open_ = now;
        pacer_.SetRate(wanted.kbps);
        frame_clock_ = sos::online::SendClock(wanted.fps);
        keys_.Request(stream::KeyReason::kResize);
        std::printf("[ONLINE-STREAM] host encoder %s %ux%u %u fps %u kbps stream=%u\n", encoder_.name().c_str(), wanted.width,
                    wanted.height, wanted.fps, wanted.kbps, stream_id_);
        if (encoder_.name().find("(software)") != std::string::npos) {
            std::printf("[ONLINE-STREAM] the system's software H.264 encoder holds about 16 frames: expect extra delay\n");
        }
        PublishProfile();
    }

    void EncodeLoop() {
        std::vector<uint8_t> local;
        std::vector<DcpStreamCodec::EncodedPacket> packets;
        std::vector<std::vector<uint8_t>> datagrams;
        double next_stats = Now() + kStatsSeconds;
        uint64_t encoded = 0;
        while (running_) {
            const double now = Now();
            stream::Profile wanted;
            bool resize = false;
            {
                std::lock_guard lock(state_mutex_);
                const bool fresh = guest_seen_ > 0 && now - guest_seen_ <= kGuestSilentSeconds;
                const bool wants = fresh && state_ != RUNTIME_STREAM_FAILED;
                if (wants && !wants_frame_) std::printf("[ONLINE-STREAM] guest is watching: capture starts\n");
                if (!wants && wants_frame_) std::printf("[ONLINE-STREAM] guest is silent: capture stops\n");
                wants_frame_ = wants;
                wanted = stream::ProfileFor(congestion_.kbps(), std::min<uint16_t>(guest_width_, 1280),
                                            std::min<uint16_t>(guest_height_, 720));
                resize = profile_request_ || !encoder_.is_open();
                profile_request_ = false;
            }
            if (state_ == RUNTIME_STREAM_FAILED) {
                std::unique_lock lock(mailbox_mutex_);
                wake_.wait_for(lock, std::chrono::milliseconds(200));
                continue;
            }
            if (wants_frame_ && (resize || !encoder_.is_open()) && now - last_open_ >= kReopenGapSeconds) {
                if (!encoder_.is_open() || wanted.width != profile_.width || wanted.height != profile_.height ||
                    wanted.fps != profile_.fps || wanted.kbps * 4 < profile_.kbps * 3 || wanted.kbps * 3 > profile_.kbps * 4) {
                    Reopen(wanted, now);
                }
            }
            if (!wants_frame_) {
                std::unique_lock lock(mailbox_mutex_);
                wake_.wait_for(lock, std::chrono::milliseconds(100));
                continue;
            }
            uint32_t width = 0, height = 0;
            double captured = 0;
            {
                std::unique_lock lock(mailbox_mutex_);
                if (!mailbox_full_) wake_.wait_for(lock, std::chrono::milliseconds(50));
                if (!mailbox_full_) continue;
                local.swap(frame_);
                width = frame_width_;
                height = frame_height_;
                captured = frame_time_;
                mailbox_full_ = false;
            }
            if (!encoder_.is_open() || width != uint32_t(encoder_.width()) || height != uint32_t(encoder_.height())) continue;
            if (!frame_clock_.Due(Now())) continue;
            stream::KeyReason reason = stream::KeyReason::kLoss;
            bool key;
            {
                std::lock_guard lock(state_mutex_);
                key = keys_.Take(Now(), &reason);
            }
            packets.clear();
            std::string why;
            if (!encoder_.Encode(local.data(), int(width) * 4, key, packets, &why)) {
                std::printf("[ONLINE-STREAM] host encoder error: %s\n", why.c_str());
                SetFailure(why);
                continue;
            }
            for (const auto& packet : packets) {
                stream::AccessUnit unit;
                unit.stream = stream_id_;
                unit.frame = frame_number_++;
                unit.key = packet.key;
                unit.width = uint16_t(width);
                unit.height = uint16_t(height);
                unit.capture_ms = uint32_t((captured - origin_) * 1000.0);
                unit.data = packet.data;
                if (!stream::Packetize(session_, unit, datagrams)) continue;
                ++encoded;
                for (const auto& datagram : datagrams) {
                    SleepUntil(pacer_.Schedule(Now(), datagram.size()));
                    std::lock_guard lock(send_mutex_);
                    SendLocked(datagram);
                }
                if (send_failures_ > failures_seen_) {
                    failures_seen_ = send_failures_;
                    std::lock_guard lock(state_mutex_);
                    if (congestion_.OnSendFailure(Now())) profile_request_ = true;
                }
            }
            if (state_ == RUNTIME_STREAM_CONNECTING && encoded > 0) state_ = RUNTIME_STREAM_LIVE;
            if (Now() >= next_stats) {
                next_stats = Now() + kStatsSeconds;
                std::lock_guard lock(state_mutex_);
                std::printf("[ONLINE-STREAM] host %llu units, %llu datagrams, %llu KiB, refused %llu, guest fps=%u queue=%ums kbps=%u\n",
                            static_cast<unsigned long long>(encoded), static_cast<unsigned long long>(packets_sent_),
                            static_cast<unsigned long long>(bytes_sent_ / 1024), static_cast<unsigned long long>(send_failures_),
                            last_report_.decoded_fps, last_report_.queue_ms, congestion_.kbps());
            }
        }
        encoder_.Close();
    }

    std::mutex lifecycle_mutex_;
    mutable std::mutex state_mutex_;
    std::mutex mailbox_mutex_;
    std::mutex send_mutex_;
    std::condition_variable wake_;
    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<bool> wants_frame_{false};
    std::atomic<RuntimeStreamState> state_{RUNTIME_STREAM_IDLE};
    std::atomic<uint64_t> capture_size_{uint64_t(1280) | (uint64_t(720) << 32)};

    uint32_t session_ = 0;
    RuntimeStreamSend send_ = nullptr;
    void* user_ = nullptr;
    double origin_ = 0;
    stream::CongestionControl congestion_;
    stream::KeyFramePolicy keys_;
    stream::Pacer pacer_;
    stream::AudioMixer mixer_;
    stream::Profile profile_;
    stream::Report last_report_;
    sos::online::SendClock frame_clock_{60.0};
    DcpStreamCodec::Encoder encoder_;
    double guest_seen_ = 0;
    uint16_t guest_width_ = 1280, guest_height_ = 720;
    bool profile_request_ = false;
    bool failure_logged_ = false;
    std::string fail_reason_;
    double last_open_ = -100;
    uint16_t stream_id_ = 0;
    uint32_t frame_number_ = 0;
    uint64_t packets_sent_ = 0, bytes_sent_ = 0, send_failures_ = 0, failures_seen_ = 0;

    std::vector<uint8_t> frame_;
    uint32_t frame_width_ = 0, frame_height_ = 0;
    double frame_time_ = 0;
    bool mailbox_full_ = false;

public:
    std::string failure() const {
        std::lock_guard lock(state_mutex_);
        return fail_reason_;
    }
};

// ---- Guest ------------------------------------------------------------------------------------------------------------

class GuestStream {
public:
    bool Start(uint32_t session, RuntimeStreamSend send, RuntimeStreamReceive receive, void* user) {
        Stop();
        std::lock_guard lifecycle(lifecycle_mutex_);
        session_ = session;
        send_ = send;
        receive_ = receive;
        user_ = user;
        reassembler_ = std::make_unique<stream::VideoReassembler>(session);
        playout_.Clear();
        decode_queue_.clear();
        picture_.reset();
        serial_ = 0;
        started_ = Now();
        last_heard_ = 0;
        failure_.clear();
        decoder_failed_ = false;
        decode_stream_ = 0xffff;
        stats_.shown = stats_.decoded = stats_.bytes = 0;
        window_decoded_ = 0;
        state_ = RUNTIME_STREAM_CONNECTING;
        running_ = true;
        runtime_audio_viewer_open();
        net_ = std::thread([this] { NetLoop(); });
        decoder_thread_ = std::thread([this] { DecodeLoop(); });
        std::printf("[ONLINE-STREAM] guest started session=%08x\n", session);
        return true;
    }

    void Stop() {
        std::lock_guard lifecycle(lifecycle_mutex_);
        if (!running_.exchange(false) && !net_.joinable()) return;
        decode_wake_.notify_all();
        if (net_.joinable()) net_.join();
        if (decoder_thread_.joinable()) decoder_thread_.join();
        runtime_audio_viewer_close();
        {
            std::lock_guard lock(playout_mutex_);
            playout_.Clear();
        }
        {
            std::lock_guard lock(picture_mutex_);
            picture_.reset();
        }
        state_ = RUNTIME_STREAM_IDLE;
        live_ = false;
        std::printf("[ONLINE-STREAM] guest stopped\n");
    }

    RuntimeStreamState state() const { return state_.load(); }
    bool live() const { return live_.load(); }
    std::string failure() const {
        std::lock_guard lock(picture_mutex_);
        return failure_;
    }

    std::shared_ptr<const DcpStream::Picture> Picture() {
        if (!running_) return nullptr;
        std::lock_guard lock(playout_mutex_);
        if (auto next = playout_.PopVideo(Now())) {
            std::lock_guard picture_lock(picture_mutex_);
            picture_ = *next;
            ++stats_.shown;
        }
        std::lock_guard picture_lock(picture_mutex_);
        return picture_;
    }

private:
    struct Stats {
        std::atomic<uint64_t> shown{0};
        std::atomic<uint64_t> decoded{0};
        std::atomic<uint64_t> bytes{0};
    };

    void Fail(const std::string& why) {
        {
            std::lock_guard lock(picture_mutex_);
            failure_ = why;
        }
        state_ = RUNTIME_STREAM_FAILED;
        live_ = false;
        std::printf("[ONLINE-STREAM] guest stream failed: %s\n", why.c_str());
    }

    void Send(const std::vector<uint8_t>& datagram) {
        if (send_) send_(user_, datagram.data(), datagram.size());
    }

    void NetLoop() {
        uint8_t buffer[stream::kMaxDatagram + 1];
        double next_hello = 0, next_report = 0, next_stats = Now() + kStatsSeconds;
        uint64_t window_start_bytes = 0;
        double window_start = Now();
        uint64_t window_lost = 0, window_completed = 0, window_late = 0;
        while (running_) {
            const double now = Now();
            while (const size_t size = receive_(user_, buffer, sizeof buffer)) {
                last_heard_ = now;
                stats_.bytes += size;
                const auto type = stream::TypeOf(buffer, size);
                if (type == stream::PacketType::kVideo) {
                    if (const auto fragment = stream::DecodeVideo(buffer, size)) {
                        reassembler_->Push(*fragment, now);
                        auto ready = reassembler_->TakeReady();
                        if (!ready.empty()) {
                            std::lock_guard lock(decode_mutex_);
                            for (auto& unit : ready) decode_queue_.push_back(std::move(unit));
                            while (decode_queue_.size() > stream::kMaxReadyFrames) {
                                decode_queue_.pop_front();
                                reassembler_->DecoderFailed();
                            }
                            decode_wake_.notify_one();
                        }
                    }
                } else if (type == stream::PacketType::kAudio) {
                    if (const auto chunk = stream::DecodeAudio(buffer, size)) {
                        if (chunk->session == session_) {
                            std::lock_guard lock(playout_mutex_);
                            playout_.PushAudio(*chunk, now);
                        }
                    }
                }
            }
            reassembler_->Tick(now);
            if (decoder_failed_.exchange(false)) reassembler_->DecoderFailed();
            if (reassembler_->TakeKeyRequest(now)) {
                stream::KeyRequest request{session_, reassembler_->stream(), stream::KeyReason::kLoss};
                Send(stream::Encode(request));
            }
            const bool live = state_ == RUNTIME_STREAM_LIVE;
            if (now >= next_hello) {
                next_hello = now + (live ? kHelloKeepAliveSeconds : kReportSeconds);
                Send(stream::Encode(stream::Hello{session_, 1280, 720, 60, live}));
            }
            if (live && now >= next_report) {
                next_report = now + kReportSeconds;
                const auto& rx = reassembler_->stats();
                stream::Report report;
                report.session = session_;
                report.stream = reassembler_->stream();
                report.frame = uint32_t(stats_.decoded.load());
                report.received = uint16_t(std::min<uint64_t>(rx.frames_completed - window_completed, 0xffff));
                report.lost = uint16_t(std::min<uint64_t>(rx.frames_lost - window_lost, 0xffff));
                report.late = uint16_t(std::min<uint64_t>(rx.frames_late - window_late, 0xffff));
                window_completed = rx.frames_completed;
                window_lost = rx.frames_lost;
                window_late = rx.frames_late;
                {
                    std::lock_guard lock(playout_mutex_);
                    report.queue_ms = uint16_t(std::min<size_t>(playout_.queued_video() * 17, 0xffff));
                }
                const double span = std::max(now - window_start, 0.001);
                report.recv_kbps = uint16_t(std::min<double>(double(stats_.bytes.load() - window_start_bytes) * 8.0 / 1000.0 / span, 65535.0));
                report.decoded_fps = uint8_t(std::min<double>(double(stats_.decoded.load() - window_decoded_) / span, 255.0));
                window_start_bytes = stats_.bytes.load();
                window_decoded_ = stats_.decoded.load();
                window_start = now;
                Send(stream::Encode(report));
            }
            FeedAudio(now);
            if (state_ == RUNTIME_STREAM_CONNECTING && now - started_ > kFirstPictureSeconds) {
                Fail(last_heard_ > 0 ? "the host's game picture could not be decoded" : "no video from the host");
            } else if (state_ == RUNTIME_STREAM_LIVE && last_heard_ > 0 && now - last_heard_ > kHostSilentSeconds) {
                Fail("the host stopped streaming");
            }
            if (now >= next_stats && state_ == RUNTIME_STREAM_LIVE) {
                next_stats = now + kStatsSeconds;
                const auto& rx = reassembler_->stats();
                std::lock_guard lock(playout_mutex_);
                const auto& p = playout_.stats();
                std::printf("[ONLINE-STREAM] guest decoded=%llu shown=%llu skipped=%llu lost=%llu late=%llu audio=%llu dropped_audio=%llu delay=%.0fms\n",
                            static_cast<unsigned long long>(stats_.decoded.load()), static_cast<unsigned long long>(stats_.shown.load()),
                            static_cast<unsigned long long>(p.video_skipped + p.video_overflow + p.video_too_late),
                            static_cast<unsigned long long>(rx.frames_lost), static_cast<unsigned long long>(rx.frames_late),
                            static_cast<unsigned long long>(p.audio_played),
                            static_cast<unsigned long long>(p.audio_overflow + p.audio_too_late), playout_.delay() * 1000.0);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

    void FeedAudio(double now) {
        std::vector<stream::AudioChunk> due;
        {
            std::lock_guard lock(playout_mutex_);
            due = playout_.PopAudio(now);
        }
        for (const auto& chunk : due) runtime_audio_viewer_put(chunk.samples.data(), chunk.frames);
    }

    void DecodeLoop() {
        DcpStreamCodec::Decoder decoder;
        std::string why;
        int failures = 0;
        bool open = decoder.Open(&why);
        if (!open) {
            Fail("H.264 decoding is not available: " + why);
            return;
        }
        while (running_) {
            stream::AccessUnit unit;
            {
                std::unique_lock lock(decode_mutex_);
                decode_wake_.wait_for(lock, std::chrono::milliseconds(50), [&] { return !decode_queue_.empty() || !running_; });
                if (decode_queue_.empty()) continue;
                unit = std::move(decode_queue_.front());
                decode_queue_.pop_front();
            }
            if (unit.stream != decode_stream_) {
                decoder.Close();
                if (!decoder.Open(&why)) {
                    Fail("H.264 decoding is not available: " + why);
                    return;
                }
                decode_stream_ = unit.stream;
            }
            auto picture = std::make_shared<DcpStream::Picture>();
            DcpStreamCodec::DecodedPicture decoded;
            why.clear();
            if (!decoder.Decode(unit.data.data(), unit.data.size(), decoded, &why)) {
                if (!why.empty()) {
                    decoder_failed_ = true;
                    if (++failures >= kMaxDecoderFailures) {
                        decoder.Close();
                        decoder.Open(&why);
                        failures = 0;
                    }
                }
                continue;
            }
            failures = 0;
            picture->width = decoded.width;
            picture->height = decoded.height;
            picture->bgra = std::move(decoded.bgra);
            picture->serial = ++serial_;
            ++stats_.decoded;
            {
                std::lock_guard lock(playout_mutex_);
                playout_.PushVideo(unit.capture_ms, std::move(picture), Now());
            }
            if (state_ == RUNTIME_STREAM_CONNECTING) {
                state_ = RUNTIME_STREAM_LIVE;
                live_ = true;
                std::printf("[ONLINE-STREAM] guest first picture %dx%d after %.2f s\n", decoded.width, decoded.height,
                            Now() - started_);
            }
        }
    }

    std::mutex lifecycle_mutex_;
    std::thread net_;
    std::thread decoder_thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> live_{false};
    std::atomic<bool> decoder_failed_{false};
    std::atomic<RuntimeStreamState> state_{RUNTIME_STREAM_IDLE};

    uint32_t session_ = 0;
    RuntimeStreamSend send_ = nullptr;
    RuntimeStreamReceive receive_ = nullptr;
    void* user_ = nullptr;
    double started_ = 0;
    double last_heard_ = 0;
    std::unique_ptr<stream::VideoReassembler> reassembler_;

    std::mutex decode_mutex_;
    std::condition_variable decode_wake_;
    std::deque<stream::AccessUnit> decode_queue_;
    uint16_t decode_stream_ = 0xffff;

    std::mutex playout_mutex_;
    stream::Playout<std::shared_ptr<const DcpStream::Picture>> playout_;

    mutable std::mutex picture_mutex_;
    std::shared_ptr<const DcpStream::Picture> picture_;
    std::string failure_;
    std::atomic<uint64_t> serial_{0};
    Stats stats_;
    uint64_t window_decoded_ = 0;
};

HostStream& Host() {
    static HostStream host;
    return host;
}

GuestStream& Guest() {
    static GuestStream guest;
    return guest;
}

} // namespace

namespace DcpStream {

bool HostWantsFrame() { return Host().WantsFrame(); }
void HostCaptureSize(uint32_t& width, uint32_t& height) { Host().CaptureSize(width, height); }
void HostSubmitFrame(const uint8_t* bgra, uint32_t width, uint32_t height, uint32_t stride) {
    Host().Submit(bgra, width, height, stride);
}
bool GuestLive() { return Guest().live(); }
std::shared_ptr<const Picture> GuestPicture() { return Guest().Picture(); }

} // namespace DcpStream

extern "C" {

int runtime_stream_host_start(uint32_t session, RuntimeStreamSend send, void* user) {
    return Host().Start(session, send, user) ? 1 : 0;
}
void runtime_stream_host_stop(void) { Host().Stop(); }
void runtime_stream_host_packet(const uint8_t* data, size_t size) { Host().OnGuestPacket(data, size); }
RuntimeStreamState runtime_stream_host_state(void) { return Host().state(); }

int runtime_stream_guest_start(uint32_t session, RuntimeStreamSend send, RuntimeStreamReceive receive, void* user) {
    return Guest().Start(session, send, receive, user) ? 1 : 0;
}
void runtime_stream_guest_stop(void) { Guest().Stop(); }
RuntimeStreamState runtime_stream_guest_state(void) { return Guest().state(); }

const char* runtime_stream_failure(void) {
    static thread_local std::string text;
    text = Guest().failure();
    if (text.empty()) text = Host().failure();
    return text.c_str();
}

int runtime_stream_audio_wanted(void) { return Host().WantsAudio() ? 1 : 0; }
void runtime_stream_audio(int music, const int16_t* stereo, uint32_t frames) { Host().OnAudio(music != 0, stereo, frames); }

}
