// SPDX-License-Identifier: GPL-2.0-or-later
// Counters for the periodic "AvPlayer stats" log line: relaxed atomics, one update per frame, poll or read callback.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

#include "guest_cpu.h"

namespace Libraries::AvPlayer {

inline void RaiseTo(std::atomic<uint64_t>& peak, uint64_t value) {
    uint64_t seen = peak.load(std::memory_order_relaxed);
    while (value > seen && !peak.compare_exchange_weak(seen, value, std::memory_order_relaxed)) {
    }
}

// Audio against video in content time. The game keeps a buffer of audio of its own, so the frame it takes last is not the
// sound that plays: only a change of that lead, once the buffer is full, moves picture and sound apart.
class SyncMeter {
public:
    struct Reading {
        bool known = false, primed = false;
        int64_t ahead_ms = 0; // audio taken beyond the shown video: the game's own buffer
        int64_t drift_ms = 0; // average of the line; above zero the video runs ahead of the sound
        int64_t worst_ms = 0;
    };

    void Reset(int64_t clip_ms) {
        std::scoped_lock lock(mutex_);
        video_ = audio_ = Position{};
        clip_ms_ = clip_ms;
        primed_ = false;
        baseline_ms_ = 0;
        window_start_ms_ = -1;
        lead_ = Lead{};
    }

    void OnVideo(int64_t pts_ms) {
        std::scoped_lock lock(mutex_);
        video_.Move(pts_ms, clip_ms_);
    }

    void OnAudio(int64_t pts_ms, int64_t now_ms) {
        std::scoped_lock lock(mutex_);
        audio_.Move(pts_ms, clip_ms_);
        if (video_.content_ms < 0) return;
        if (window_start_ms_ < 0) StartWindow(now_ms);
        lead_.Add(audio_.content_ms - video_.content_ms);
        const int64_t elapsed = now_ms - window_start_ms_;
        if (primed_ || elapsed < kWindowMs) return;
        // While the game fills its buffer it takes audio faster than it plays.
        if ((audio_.content_ms - window_audio_ms_) * 4 <= elapsed * 5) {
            primed_ = true;
            baseline_ms_ = lead_.Average();
        } else {
            StartWindow(now_ms);
        }
    }

    Reading Take() {
        std::scoped_lock lock(mutex_);
        Reading r;
        r.known = lead_.count != 0;
        if (!r.known) return r;
        r.primed = primed_;
        r.ahead_ms = lead_.Average();
        if (!primed_) return r;
        r.drift_ms = baseline_ms_ - r.ahead_ms;
        const int64_t low = baseline_ms_ - lead_.most, high = baseline_ms_ - lead_.least;
        r.worst_ms = -low > high ? low : high;
        lead_ = Lead{};
        return r;
    }

private:
    static constexpr int64_t kWindowMs = 1000;

    struct Position {
        int64_t content_ms = -1, pts_ms = -1, base_ms = 0;
        void Move(int64_t pts, int64_t clip_ms) {
            if (pts < pts_ms) base_ms += clip_ms;
            pts_ms = pts;
            content_ms = base_ms + pts;
        }
    };
    struct Lead {
        int64_t sum = 0, count = 0, least = 0, most = 0;
        void Add(int64_t lead) {
            least = count ? std::min(least, lead) : lead;
            most = count ? std::max(most, lead) : lead;
            sum += lead;
            ++count;
        }
        int64_t Average() const { return count ? sum / count : 0; }
    };

    void StartWindow(int64_t now_ms) {
        window_start_ms_ = now_ms;
        window_audio_ms_ = audio_.content_ms;
        lead_ = Lead{};
    }

    std::mutex mutex_;
    Position video_, audio_;
    Lead lead_;
    int64_t clip_ms_ = 0, baseline_ms_ = 0, window_start_ms_ = -1, window_audio_ms_ = 0;
    bool primed_ = false;
};

struct PlaybackCounters {
    std::atomic<uint64_t> decoded{0}, decode_ns{0}, decode_peak_ns{0}, convert_ns{0};
    std::atomic<uint64_t> shown{0}, empty_polls{0}, shown_gap_peak_ns{0};
    // Of that longest gap, the time after the game's first poll without a frame: the decoder was late. The rest is the
    // game not asking.
    std::atomic<uint64_t> shown_gap_late_ns{0};
    std::atomic<uint64_t> audio_shown{0}, audio_empty_polls{0};
    std::atomic<uint64_t> reads{0}, read_bytes{0}, read_ns{0}, read_peak_ns{0};
    std::atomic<uint64_t> loops{0};
    std::atomic<uint64_t> forced_releases{0};

    void OnGap(uint64_t gap_ns, uint64_t late_ns) {
        if (gap_ns <= shown_gap_peak_ns.load(std::memory_order_relaxed)) return;
        shown_gap_peak_ns.store(gap_ns, std::memory_order_relaxed);
        shown_gap_late_ns.store(late_ns, std::memory_order_relaxed);
    }
};

// What changed since the previous line; the peaks start again with each line.
struct PlaybackSample {
    uint64_t decoded = 0, decode_ns = 0, decode_peak_ns = 0, convert_ns = 0;
    uint64_t shown = 0, empty_polls = 0, shown_gap_peak_ns = 0, shown_gap_late_ns = 0;
    uint64_t audio_shown = 0, audio_empty_polls = 0;
    uint64_t reads = 0, read_bytes = 0, read_ns = 0, read_peak_ns = 0;
    uint64_t loops = 0;
    SyncMeter::Reading sync;
    size_t video_frames = 0, video_packets = 0, audio_frames = 0, audio_packets = 0;
    // GPU image uploads of the video buffers: all, of a buffer the game had moved past, of one the decoder owned.
    uint64_t gpu_uploads = 0, held_uploads = 0, reused_uploads = 0, forced_releases = 0;
    size_t held_buffers = 0;
    // Process totals when the line is written: host threads attached to the guest runtime and translator contexts.
    struct {
        size_t host_threads_live = 0, host_threads_released = 0;
        GuestCpuStats cpu{};
    } guest;
};

class PlaybackTotals {
public:
    PlaybackSample Take(PlaybackCounters& c) {
        PlaybackSample now;
        now.decoded = Delta(c.decoded, decoded_);
        now.decode_ns = Delta(c.decode_ns, decode_ns_);
        now.convert_ns = Delta(c.convert_ns, convert_ns_);
        now.shown = Delta(c.shown, shown_);
        now.empty_polls = Delta(c.empty_polls, empty_polls_);
        now.audio_shown = Delta(c.audio_shown, audio_shown_);
        now.audio_empty_polls = Delta(c.audio_empty_polls, audio_empty_polls_);
        now.reads = Delta(c.reads, reads_);
        now.read_bytes = Delta(c.read_bytes, read_bytes_);
        now.read_ns = Delta(c.read_ns, read_ns_);
        now.loops = Delta(c.loops, loops_);
        now.forced_releases = Delta(c.forced_releases, forced_releases_);
        now.decode_peak_ns = c.decode_peak_ns.exchange(0, std::memory_order_relaxed);
        now.shown_gap_peak_ns = c.shown_gap_peak_ns.exchange(0, std::memory_order_relaxed);
        now.shown_gap_late_ns = c.shown_gap_late_ns.exchange(0, std::memory_order_relaxed);
        now.read_peak_ns = c.read_peak_ns.exchange(0, std::memory_order_relaxed);
        return now;
    }

    void TakeUploads(const std::atomic<uint64_t>& uploads, const std::atomic<uint64_t>& held,
                     const std::atomic<uint64_t>& reused, PlaybackSample& sample) {
        sample.gpu_uploads = Delta(uploads, uploads_);
        sample.held_uploads = Delta(held, held_uploads_);
        sample.reused_uploads = Delta(reused, reused_uploads_);
    }

private:
    static uint64_t Delta(const std::atomic<uint64_t>& counter, uint64_t& last) {
        const uint64_t value = counter.load(std::memory_order_relaxed);
        const uint64_t delta = value - last;
        last = value;
        return delta;
    }

    uint64_t decoded_ = 0, decode_ns_ = 0, convert_ns_ = 0, shown_ = 0, empty_polls_ = 0, audio_shown_ = 0,
             audio_empty_polls_ = 0, reads_ = 0, read_bytes_ = 0, read_ns_ = 0, loops_ = 0, forced_releases_ = 0,
             uploads_ = 0, held_uploads_ = 0, reused_uploads_ = 0;
};

struct PlaybackFacts {
    std::string codec;   // "h264"
    std::string decoder; // "software" or the hardware decoder's name
    int width = 0, height = 0;
    double nominal_fps = 0.0;
    int decoder_threads = 1;
    std::string thread_kind = "single"; // "frame", "slice" or "single"
    unsigned avio_kib = 0;
};

// One line: rates are per second of `seconds`, times in milliseconds; "shown" counts distinct frames the game took,
// "empty" the game's polls that found no new frame (it shows the previous one again); "held" counts buffers the game moved
// past that the decoder may not refill yet, "forced" those given back early because the decoder had nothing left. "a/v
// drift" is SyncMeter's: the audio the game buffers ahead is reported apart and is no delay.
inline std::string FormatPlaybackStats(const PlaybackFacts& facts, const PlaybackSample& s, double seconds) {
    const double span = seconds > 0.0 ? seconds : 1.0;
    const auto per_second = [&](uint64_t count) { return double(count) / span; };
    const auto average_ms = [](uint64_t ns, uint64_t count) { return count ? double(ns) / double(count) / 1e6 : 0.0; };
    char av[96] = "n/a";
    if (s.sync.known && s.sync.primed) {
        std::snprintf(av, sizeof(av), "drift %+lld ms worst %+lld ms, game buffers %lld ms of audio",
                      static_cast<long long>(s.sync.drift_ms), static_cast<long long>(s.sync.worst_ms),
                      static_cast<long long>(s.sync.ahead_ms));
    } else if (s.sync.known) {
        std::snprintf(av, sizeof(av), "game filling its audio buffer, %lld ms ahead", static_cast<long long>(s.sync.ahead_ms));
    }
    const auto& cpu = s.guest.cpu;
    char line[1024];
    std::snprintf(line, sizeof(line),
                  "AvPlayer stats: %s %s %dx%d %.2f fps, %d %s thread%s, avio %u KiB | %.1f s: decoded %.1f/s, shown "
                  "%.1f/s, empty polls %.1f/s, longest gap %.0f ms (decoder late %.0f ms) | decode avg %.1f ms peak %.1f ms, convert avg %.1f ms "
                  "| queues video %zu frames %zu packets, audio %zu frames %zu packets | reads %.0f/s %.2f MiB/s, "
                  "callback avg %.2f ms peak %.1f ms, busy %.0f%% | audio %.1f/s, empty %.1f/s | a/v %s | loops %llu | "
                  "guest host threads %zu live %zu released, contexts %llu live %llu released, call-return unbalanced "
                  "%llu re-centred %llu | gpu uploads %llu, of held buffers %llu, of reused buffers %llu, held %zu, "
                  "forced %llu",
                  facts.codec.c_str(), facts.decoder.c_str(), facts.width, facts.height, facts.nominal_fps,
                  facts.decoder_threads, facts.thread_kind.c_str(), facts.decoder_threads == 1 ? "" : "s",
                  facts.avio_kib, span, per_second(s.decoded), per_second(s.shown), per_second(s.empty_polls),
                  double(s.shown_gap_peak_ns) / 1e6, double(s.shown_gap_late_ns) / 1e6, average_ms(s.decode_ns, s.decoded), double(s.decode_peak_ns) / 1e6,
                  average_ms(s.convert_ns, s.decoded), s.video_frames, s.video_packets, s.audio_frames, s.audio_packets,
                  per_second(s.reads), double(s.read_bytes) / span / (1024.0 * 1024.0), average_ms(s.read_ns, s.reads),
                  double(s.read_peak_ns) / 1e6, double(s.read_ns) / 1e9 / span * 100.0, per_second(s.audio_shown),
                  per_second(s.audio_empty_polls), av, static_cast<unsigned long long>(s.loops), s.guest.host_threads_live,
                  s.guest.host_threads_released,
                  static_cast<unsigned long long>(cpu.contexts_created - cpu.contexts_destroyed),
                  static_cast<unsigned long long>(cpu.contexts_destroyed),
                  static_cast<unsigned long long>(cpu.callret_unbalanced),
                  static_cast<unsigned long long>(cpu.callret_recentred),
                  static_cast<unsigned long long>(s.gpu_uploads), static_cast<unsigned long long>(s.held_uploads),
                  static_cast<unsigned long long>(s.reused_uploads), s.held_buffers,
                  static_cast<unsigned long long>(s.forced_releases));
    return line;
}

} // namespace Libraries::AvPlayer
