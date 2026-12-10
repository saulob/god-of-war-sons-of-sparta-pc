// Guest playout: a decoded picture is shown when the host's capture time plus the playout delay has come, and its sound is
// queued one audio device latency earlier so both are heard and seen together. The delay follows the measured lateness of
// recent pictures (p98 plus a margin): it rises at once and falls back within seconds. Both queues are bounded, and an
// overdue unit is dropped rather than shown late: latency never accumulates. Pure.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <optional>
#include <utility>
#include <vector>

#include "online/stream_protocol.h"
#include "online/timing.h"

namespace sos::online::stream {

struct PlayoutConfig {
  double base_delay = 0.040;  // until enough pictures were measured
  double min_delay = 0.004;
  double max_delay = 0.160;
  double margin = 0.016;  // one frame: the clock reference itself moves when a faster unit arrives
  double warmup = 1.0;           // the encoder's first key frame and the decoder's start are no jitter
  double release_seconds = 1.5;  // time constant of the fall towards a lower target
  double window = 2.0;           // seconds of pictures the lateness is taken from
  double audio_device_latency = 0.030;  // the guest's audio device holds this much after a chunk is queued
  double max_late = 0.250;
  size_t max_video = 12;  // the longest delay at 60 fps, with a little room
  size_t max_audio = 48;  // 48 chunks of 256 frames are 256 ms
};

struct PlayoutStats {
  uint64_t video_shown = 0;
  uint64_t video_skipped = 0;
  uint64_t video_overflow = 0;
  uint64_t video_too_late = 0;
  uint64_t audio_played = 0;
  uint64_t audio_overflow = 0;
  uint64_t audio_too_late = 0;
};

template <typename Picture>
class Playout {
 public:
  explicit Playout(const PlayoutConfig& config = {}) : config_(config), delay_(config.base_delay) {}

  static constexpr size_t kLatenessSamples = 128;
  static constexpr size_t kMinSamples = 8;

  void NoteHostTime(uint32_t capture_ms, double now) { clock_.Note(capture_ms / 1000.0, now); }

  void PushVideo(uint32_t capture_ms, Picture picture, double now) {
    NoteHostTime(capture_ms, now);
    video_.push_back({capture_ms, std::move(picture)});
    NoteArrival(capture_ms, now);
    while (video_.size() > config_.max_video) {
      video_.pop_front();
      ++stats_.video_overflow;
    }
  }

  void PushAudio(const AudioChunk& chunk, double now) {
    NoteHostTime(chunk.capture_ms, now);
    audio_.push_back(chunk);
    while (audio_.size() > config_.max_audio) {
      audio_.pop_front();
      ++stats_.audio_overflow;
    }
  }

  // The newest picture whose time has come; older ones that were never shown are skipped.
  std::optional<Picture> PopVideo(double now) {
    std::optional<Picture> shown;
    while (!video_.empty()) {
      const auto due = DueVideo(video_.front().capture_ms);
      if (!due || *due > now) break;
      if (now - *due > config_.max_late) {
        ++stats_.video_too_late;
      } else {
        if (shown) ++stats_.video_skipped;
        shown = std::move(video_.front().picture);
      }
      video_.pop_front();
    }
    if (shown) ++stats_.video_shown;
    return shown;
  }

  std::vector<AudioChunk> PopAudio(double now) {
    std::vector<AudioChunk> due;
    while (!audio_.empty()) {
      const auto at = DueAudio(audio_.front().capture_ms);
      if (!at || *at > now) break;
      if (now - *at > config_.max_late) {
        ++stats_.audio_too_late;
      } else {
        due.push_back(std::move(audio_.front()));
        ++stats_.audio_played;
      }
      audio_.pop_front();
    }
    return due;
  }

  std::optional<double> DueVideo(uint32_t capture_ms) const {
    const auto at = clock_.LocalTime(capture_ms / 1000.0);
    if (!at) return std::nullopt;
    return *at + delay_;
  }
  // Earlier than the picture by the device latency; a chunk already past it plays on arrival.
  std::optional<double> DueAudio(uint32_t capture_ms) const {
    const auto at = clock_.LocalTime(capture_ms / 1000.0);
    if (!at) return std::nullopt;
    return *at + delay_ - config_.audio_device_latency;
  }

  double delay() const { return delay_; }
  size_t queued_video() const { return video_.size(); }
  size_t queued_audio() const { return audio_.size(); }
  const PlayoutStats& stats() const { return stats_; }

  void Clear() {
    video_.clear();
    audio_.clear();
    clock_.Clear();
    delay_ = config_.base_delay;
    lateness_count_ = lateness_next_ = 0;
    last_update_ = first_arrival_ = 0;
  }

 private:
  struct Entry {
    uint32_t capture_ms;
    Picture picture;
  };

  // Lateness is how much later than the fastest recent unit a picture was ready. The p98 of the last seconds is the
  // jitter to cover: when loss thins the pictures out, the late key frames of its recoveries still count.
  void NoteArrival(uint32_t capture_ms, double now) {
    const auto at = clock_.LocalTime(capture_ms / 1000.0);
    if (!at) return;
    if (first_arrival_ <= 0) first_arrival_ = now;
    if (now - first_arrival_ < config_.warmup) return;
    lateness_[lateness_next_++ % kLatenessSamples] = {now, std::max(0.0, now - *at)};
    lateness_count_ = std::min(lateness_count_ + 1, kLatenessSamples);
    std::array<double, kLatenessSamples> recent{};
    size_t count = 0;
    for (size_t i = 0; i < lateness_count_; ++i) {
      if (now - lateness_[i].at <= config_.window) recent[count++] = lateness_[i].seconds;
    }
    if (count < kMinSamples) return;
    const size_t rank = (count * 98) / 100;
    std::nth_element(recent.begin(), recent.begin() + rank, recent.begin() + count);
    const double target = std::clamp(recent[rank] + config_.margin, config_.min_delay, config_.max_delay);
    const double elapsed = last_update_ > 0 ? std::clamp(now - last_update_, 0.0, 1.0) : 0.0;
    last_update_ = now;
    if (target >= delay_) {
      delay_ = target;
    } else {
      delay_ = target + (delay_ - target) * std::exp(-elapsed / config_.release_seconds);
    }
  }

  PlayoutConfig config_;
  double delay_;
  HostClock clock_;
  std::deque<Entry> video_;
  std::deque<AudioChunk> audio_;
  PlayoutStats stats_;
  struct Lateness {
    double at = 0;
    double seconds = 0;
  };
  std::array<Lateness, kLatenessSamples> lateness_{};
  size_t lateness_count_ = 0, lateness_next_ = 0;
  double last_update_ = 0, first_arrival_ = 0;
};

}  // namespace sos::online::stream
