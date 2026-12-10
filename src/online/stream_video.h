// Video framing: an access unit becomes data fragments plus Reed-Solomon parity, and the receiver puts them back in order
// without ever letting a lost frame reach the decoder. A frame that lost no more than its parity is rebuilt; a broken
// reference chain is repaired by a key frame request, never by waiting. Pure.
#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <vector>

#include "online/stream_fec.h"
#include "online/stream_protocol.h"

namespace sos::online::stream {

inline constexpr size_t kMaxPendingFrames = 6;
inline constexpr size_t kMaxReadyFrames = 8;
inline constexpr double kFrameAssemblySeconds = 0.12;
inline constexpr double kKeyRequestGapSeconds = 0.25;
inline constexpr size_t kRememberedFrames = 32;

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
  const size_t parity = ParityFor(count);
  std::vector<std::vector<uint8_t>> shards(count, std::vector<uint8_t>(kMaxVideoPayload, 0));
  for (size_t i = 0; i < count; ++i) {
    const size_t begin = i * kMaxVideoPayload;
    const size_t end = std::min(unit.data.size(), begin + kMaxVideoPayload);
    std::copy(unit.data.begin() + std::ptrdiff_t(begin), unit.data.begin() + std::ptrdiff_t(end), shards[i].begin());
  }
  std::vector<std::vector<uint8_t>> redundancy;
  if (!fec::Encode(shards, parity, kMaxVideoPayload, redundancy)) return false;
  const size_t tail = unit.data.size() - (count - 1) * kMaxVideoPayload;
  for (size_t i = 0; i < count + parity; ++i) {
    VideoFragment fragment;
    fragment.session = session;
    fragment.stream = unit.stream;
    fragment.frame = unit.frame;
    fragment.index = uint16_t(i);
    fragment.count = uint16_t(count);
    fragment.parity = uint8_t(parity);
    fragment.tail = uint16_t(tail);
    fragment.key = unit.key;
    fragment.width = unit.width;
    fragment.height = unit.height;
    fragment.capture_ms = unit.capture_ms;
    if (i < count) {
      fragment.payload.assign(shards[i].begin(), shards[i].begin() + std::ptrdiff_t(i == count - 1 ? tail : kMaxVideoPayload));
    } else {
      fragment.payload = std::move(redundancy[i - count]);
    }
    out.push_back(Encode(fragment));
  }
  return true;
}

struct ReceiverStats {
  uint64_t fragments = 0;
  uint64_t fragments_missing = 0;    // sent for frames the receiver finished with and never arrived
  uint64_t fragments_redundant = 0;  // parity or duplicates that arrived after their frame was whole
  uint64_t frames_completed = 0;
  uint64_t frames_recovered = 0;     // completed with at least one data fragment rebuilt from parity
  uint64_t frames_lost = 0;
  uint64_t frames_dropped_waiting_key = 0;
  uint64_t frames_late = 0;          // fragments that arrived after their frame was given up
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
      Behind(fragment);
      return;
    }
    Expire(now);
    Partial& partial = pending_[fragment.frame];
    if (partial.shards.empty()) {
      const size_t total = size_t(fragment.count) + fragment.parity;
      partial = Partial{fragment.count, fragment.parity, fragment.tail, fragment.key, fragment.width, fragment.height,
                        fragment.capture_ms, now, std::vector<std::vector<uint8_t>>(total), 0};
      last_total_ = total;
      while (pending_.size() > kMaxPendingFrames) DropOldestPending();
      if (!pending_.contains(fragment.frame)) {
        Behind(fragment);
        return;
      }
    }
    if (partial.count != fragment.count || partial.parity != fragment.parity || partial.tail != fragment.tail ||
        partial.key != fragment.key || fragment.index >= partial.shards.size()) {
      ++stats_.rejected;
      return;
    }
    auto& slot = partial.shards[fragment.index];
    if (!slot.empty()) {
      ++stats_.fragments_redundant;
      return;
    }
    slot = fragment.payload;
    if (++partial.have >= partial.count) Complete(fragment.frame);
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
    uint8_t parity = 0;
    uint16_t tail = 0;
    bool key = false;
    uint16_t width = 0, height = 0;
    uint32_t capture_ms = 0;
    double first_seen = 0;
    std::vector<std::vector<uint8_t>> shards;  // data then parity; empty = not received
    uint16_t have = 0;
  };

  // A whole frame still collecting the parity that follows it, so the loss counted for it is final only once it settles.
  struct Settling {
    size_t total = 0;
    size_t have = 0;
    double first_seen = 0;
  };

  static bool NewerStream(uint16_t a, uint16_t b) { return int16_t(uint16_t(a - b)) > 0; }
  static bool FrameNewer(uint32_t a, uint32_t b) { return int32_t(a - b) > 0; }

  void StartStream(const VideoFragment& fragment, double now) {
    started_ = true;
    stream_ = fragment.stream;
    pending_.clear();
    ready_.clear();
    settling_.clear();
    abandoned_.clear();
    next_frame_ = fragment.frame;
    need_key_ = true;
    last_request_ = now - kKeyRequestGapSeconds;
  }

  // A fragment of a frame the receiver already passed: the rest of a whole frame, or a straggler of one it gave up.
  void Behind(const VideoFragment& fragment) {
    if (const auto it = settling_.find(fragment.frame); it != settling_.end()) {
      ++it->second.have;
      ++stats_.fragments_redundant;
      return;
    }
    if (std::find(abandoned_.begin(), abandoned_.end(), fragment.frame) != abandoned_.end()) {
      ++stats_.frames_late;
      return;
    }
    ++stats_.fragments_redundant;
  }

  void Abandon(uint32_t frame) {
    abandoned_.push_back(frame);
    while (abandoned_.size() > kRememberedFrames) abandoned_.pop_front();
  }

  void Lose(uint32_t frames) {
    stats_.frames_lost += frames;
    need_key_ = true;
  }

  void Discard(uint32_t frame, const Partial& partial) {
    stats_.fragments_missing += partial.shards.size() - partial.have;
    Abandon(frame);
    Lose(1);
  }

  void DropOldestPending() {
    const auto it = pending_.begin();
    next_frame_ = std::max(next_frame_, it->first + 1);
    Discard(it->first, it->second);
    pending_.erase(it);
  }

  // A partial frame that did not finish in time is gone, and so is the reference chain that depended on it.
  void Expire(double now) {
    while (!pending_.empty() && now - pending_.begin()->second.first_seen > kFrameAssemblySeconds) {
      DropOldestPending();
    }
    for (auto it = settling_.begin(); it != settling_.end();) {
      if (now - it->second.first_seen > kFrameAssemblySeconds) {
        stats_.fragments_missing += it->second.total - std::min(it->second.total, it->second.have);
        it = settling_.erase(it);
      } else {
        ++it;
      }
    }
  }

  void Complete(uint32_t frame) {
    const auto it = pending_.find(frame);
    Partial partial = std::move(it->second);
    pending_.erase(it);
    for (auto older = pending_.begin(); older != pending_.end() && older->first < frame;) {
      Discard(older->first, older->second);
      older = pending_.erase(older);
    }
    if (FrameNewer(frame, next_frame_)) {
      const uint32_t unseen = frame - next_frame_;
      stats_.fragments_missing += size_t(unseen) * last_total_;
      for (uint32_t gap = unseen > kRememberedFrames ? unseen - uint32_t(kRememberedFrames) : 0; gap < unseen; ++gap) {
        Abandon(next_frame_ + gap);
      }
      Lose(unseen);
    }
    next_frame_ = frame + 1;
    ++stats_.frames_completed;
    settling_[frame] = Settling{partial.shards.size(), partial.have, partial.first_seen};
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
    if (!Join(partial, unit.data)) {
      Lose(1);
      return;
    }
    ready_.push_back(std::move(unit));
    if (ready_.size() > kMaxReadyFrames) {
      ready_.clear();
      need_key_ = true;
    }
  }

  // The frame's bytes from its data shards, rebuilding the missing ones from parity.
  bool Join(Partial& partial, std::vector<uint8_t>& out) {
    bool rebuilt = false;
    for (size_t i = 0; i < partial.count; ++i) rebuilt = rebuilt || partial.shards[i].empty();
    if (rebuilt) {
      auto& last = partial.shards[partial.count - 1];
      last.resize(last.empty() ? 0 : kMaxVideoPayload, 0);
      if (!fec::Reconstruct(partial.shards, partial.count, kMaxVideoPayload)) return false;
      ++stats_.frames_recovered;
    }
    out.reserve(size_t(partial.count) * kMaxVideoPayload);
    for (size_t i = 0; i < partial.count; ++i) {
      const size_t size = i + 1 == partial.count ? size_t(partial.tail) : kMaxVideoPayload;
      out.insert(out.end(), partial.shards[i].begin(), partial.shards[i].begin() + std::ptrdiff_t(size));
    }
    return true;
  }

  uint32_t session_;
  bool started_ = false;
  uint16_t stream_ = 0;
  uint32_t next_frame_ = 0;
  bool need_key_ = true;
  double last_request_ = 0;
  size_t last_total_ = 1;
  std::map<uint32_t, Partial> pending_;
  std::map<uint32_t, Settling> settling_;
  std::deque<uint32_t> abandoned_;
  std::deque<AccessUnit> ready_;
  ReceiverStats stats_;
};

}  // namespace sos::online::stream
