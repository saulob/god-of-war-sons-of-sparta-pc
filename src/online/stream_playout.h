// Guest playout: decoded pictures and audio chunks are shown when the host's capture time plus one playout delay has come,
// so picture and sound that were captured together are also played together. Both queues are bounded, and an overdue unit
// is dropped rather than shown late: latency never accumulates. Pure.
#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <optional>
#include <utility>
#include <vector>

#include "online/stream_protocol.h"
#include "online/timing.h"

namespace sos::online::stream {

struct PlayoutConfig {
  double base_delay = 0.060;
  double min_delay = 0.040;
  double max_delay = 0.160;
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

  void NoteHostTime(uint32_t capture_ms, double now) { clock_.Note(capture_ms / 1000.0, now); }

  // Picture and sound are one timeline: a picture waits for its sound's device latency too.
  void PushVideo(uint32_t capture_ms, Picture picture, double now) {
    NoteHostTime(capture_ms, now);
    video_.push_back({capture_ms, std::move(picture)});
    NoteArrival(DueVideo(capture_ms), now);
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
    return *at + delay_ + config_.audio_device_latency;
  }
  std::optional<double> DueAudio(uint32_t capture_ms) const {
    const auto at = clock_.LocalTime(capture_ms / 1000.0);
    if (!at) return std::nullopt;
    return *at + delay_;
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
  }

 private:
  struct Entry {
    uint32_t capture_ms;
    Picture picture;
  };

  // A picture that reaches the guest after its own time is network jitter the delay should cover.
  void NoteArrival(const std::optional<double>& due, double now) {
    if (window_start_ <= 0) window_start_ = now;
    ++window_total_;
    if (due && now > *due) ++window_late_;
    if (now - window_start_ < 1.0) return;
    if (window_late_ * 20 > window_total_) {
      delay_ = std::min(config_.max_delay, delay_ + 0.010);
      calm_since_ = now;
    } else if (now - calm_since_ > 5.0 && delay_ > config_.min_delay) {
      delay_ = std::max(config_.min_delay, delay_ - 0.005);
      calm_since_ = now;
    }
    window_start_ = now;
    window_total_ = window_late_ = 0;
  }

  PlayoutConfig config_;
  double delay_;
  HostClock clock_;
  std::deque<Entry> video_;
  std::deque<AudioChunk> audio_;
  PlayoutStats stats_;
  double window_start_ = 0, calm_since_ = 0;
  unsigned window_total_ = 0, window_late_ = 0;
};

}  // namespace sos::online::stream
