// Video framing: an access unit becomes fragments, and the receiver puts them back in order without ever letting a lost
// frame reach the decoder. A broken reference chain is repaired by a key frame request, never by waiting. Pure.
#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <vector>

#include "online/stream_protocol.h"

namespace sos::online::stream {

inline constexpr size_t kMaxPendingFrames = 6;
inline constexpr size_t kMaxReadyFrames = 8;
inline constexpr double kFrameAssemblySeconds = 0.12;
inline constexpr double kKeyRequestGapSeconds = 0.25;

struct AccessUnit {
  uint16_t stream = 0;
  uint32_t frame = 0;
  bool key = false;
  uint16_t width = 0;
  uint16_t height = 0;
  uint32_t capture_ms = 0;
  std::vector<uint8_t> data;
};

// False when the unit cannot be framed: empty, larger than the protocol allows or of an invalid size.
inline bool Packetize(uint32_t session, const AccessUnit& unit, std::vector<std::vector<uint8_t>>& out) {
  out.clear();
  if (unit.data.empty() || unit.data.size() > kMaxFrameBytes || unit.width < kMinDimension || unit.height < kMinDimension ||
      unit.width > kMaxDimension || unit.height > kMaxDimension) {
    return false;
  }
  const size_t count = (unit.data.size() + kMaxVideoPayload - 1) / kMaxVideoPayload;
  for (size_t i = 0; i < count; ++i) {
    VideoFragment fragment;
    fragment.session = session;
    fragment.stream = unit.stream;
    fragment.frame = unit.frame;
    fragment.index = uint16_t(i);
    fragment.count = uint16_t(count);
    fragment.key = unit.key;
    fragment.width = unit.width;
    fragment.height = unit.height;
    fragment.capture_ms = unit.capture_ms;
    const size_t begin = i * kMaxVideoPayload;
    const size_t end = std::min(unit.data.size(), begin + kMaxVideoPayload);
    fragment.payload.assign(unit.data.begin() + std::ptrdiff_t(begin), unit.data.begin() + std::ptrdiff_t(end));
    out.push_back(Encode(fragment));
  }
  return true;
}

struct ReceiverStats {
  uint64_t fragments = 0;
  uint64_t frames_completed = 0;
  uint64_t frames_lost = 0;
  uint64_t frames_dropped_waiting_key = 0;
  uint64_t frames_late = 0;
  uint64_t rejected = 0;
};

class VideoReassembler {
 public:
  explicit VideoReassembler(uint32_t session) : session_(session) {}

  // Takes one fragment. Completed frames wait in TakeReady() in decode order.
  void Push(const VideoFragment& fragment, double now) {
    ++stats_.fragments;
    if (fragment.session != session_) {
      ++stats_.rejected;
      return;
    }
    if (!started_ || NewerStream(fragment.stream, stream_)) StartStream(fragment, now);
    if (fragment.stream != stream_) {
      ++stats_.rejected;
      return;
    }
    if (int32_t(fragment.frame - next_frame_) < 0) {
      ++stats_.frames_late;
      return;
    }
    Expire(now);
    Partial& partial = pending_[fragment.frame];
    if (partial.fragments.empty()) {
      partial = Partial{fragment.count, fragment.key, fragment.width, fragment.height, fragment.capture_ms, now, {}, 0};
      partial.fragments.resize(fragment.count);
      while (pending_.size() > kMaxPendingFrames) DropOldestPending();
    }
    if (partial.count != fragment.count || partial.key != fragment.key || fragment.index >= partial.count) {
      ++stats_.rejected;
      return;
    }
    auto& slot = partial.fragments[fragment.index];
    if (!slot.empty()) return;
    slot = fragment.payload;
    if (++partial.have == partial.count) Complete(fragment.frame);
  }

  void Tick(double now) { Expire(now); }

  std::vector<AccessUnit> TakeReady() {
    std::vector<AccessUnit> out(ready_.begin(), ready_.end());
    ready_.clear();
    return out;
  }

  // One key frame request per gap while the decoder cannot follow.
  bool TakeKeyRequest(double now) {
    if (!need_key_ || now - last_request_ < kKeyRequestGapSeconds) return false;
    last_request_ = now;
    return true;
  }
  // The decoder reported an error on a unit this side delivered.
  void DecoderFailed() { need_key_ = true; }

  bool needs_key() const { return need_key_; }
  uint16_t stream() const { return stream_; }
  const ReceiverStats& stats() const { return stats_; }

 private:
  struct Partial {
    uint16_t count = 0;
    bool key = false;
    uint16_t width = 0, height = 0;
    uint32_t capture_ms = 0;
    double first_seen = 0;
    std::vector<std::vector<uint8_t>> fragments;
    uint16_t have = 0;
  };

  static bool NewerStream(uint16_t a, uint16_t b) { return int16_t(uint16_t(a - b)) > 0; }
  static bool FrameNewer(uint32_t a, uint32_t b) { return int32_t(a - b) > 0; }

  void StartStream(const VideoFragment& fragment, double now) {
    started_ = true;
    stream_ = fragment.stream;
    pending_.clear();
    ready_.clear();
    next_frame_ = fragment.frame;
    need_key_ = true;
    last_request_ = now - kKeyRequestGapSeconds;
  }

  void Lose(uint32_t frames) {
    stats_.frames_lost += frames;
    need_key_ = true;
  }

  void DropOldestPending() {
    const auto it = pending_.begin();
    next_frame_ = std::max(next_frame_, it->first + 1);
    pending_.erase(it);
    Lose(1);
  }

  // A partial frame that did not finish in time is gone, and so is the reference chain that depended on it.
  void Expire(double now) {
    while (!pending_.empty() && now - pending_.begin()->second.first_seen > kFrameAssemblySeconds) {
      DropOldestPending();
    }
  }

  void Complete(uint32_t frame) {
    const auto it = pending_.find(frame);
    Partial partial = std::move(it->second);
    pending_.erase(it);
    for (auto older = pending_.begin(); older != pending_.end() && older->first < frame;) {
      older = pending_.erase(older);
      Lose(1);
    }
    if (FrameNewer(frame, next_frame_)) Lose(frame - next_frame_);
    next_frame_ = frame + 1;
    ++stats_.frames_completed;
    if (!partial.key && need_key_) {
      ++stats_.frames_dropped_waiting_key;
      return;
    }
    if (partial.key) need_key_ = false;
    AccessUnit unit;
    unit.stream = stream_;
    unit.frame = frame;
    unit.key = partial.key;
    unit.width = partial.width;
    unit.height = partial.height;
    unit.capture_ms = partial.capture_ms;
    for (const auto& piece : partial.fragments) unit.data.insert(unit.data.end(), piece.begin(), piece.end());
    ready_.push_back(std::move(unit));
    while (ready_.size() > kMaxReadyFrames) {
      ready_.pop_front();
      need_key_ = true;
    }
  }

  uint32_t session_;
  bool started_ = false;
  uint16_t stream_ = 0;
  uint32_t next_frame_ = 0;
  bool need_key_ = true;
  double last_request_ = 0;
  std::map<uint32_t, Partial> pending_;
  std::deque<AccessUnit> ready_;
  ReceiverStats stats_;
};

}  // namespace sos::online::stream
