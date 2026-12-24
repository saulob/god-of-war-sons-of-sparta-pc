// What may reach the guest's decoder: a unit is handed over only when the decoder already holds everything it refers to, so
// a decode error is the decoder's own, never a lost frame or a decoder that is still starting. Pure.
#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <utility>
#include <vector>

#include "online/stream_video.h"

namespace sos::online::stream {

inline constexpr int kMaxDecoderFailures = 3;
// 400 ms at 60 fps, enough for a decoder that starts: the playout would drop anything older (max_delay + max_late).
inline constexpr size_t kMaxDecodeBacklog = 24;

// SPS and PPS ahead of an IDR slice in one Annex B unit: decodable by a decoder that has seen nothing else.
inline bool SelfContained(const std::vector<uint8_t>& data) {
  bool sps = false, pps = false;
  for (size_t i = 0; i + 3 < data.size(); ++i) {
    if (data[i] != 0 || data[i + 1] != 0 || data[i + 2] != 1) continue;
    const int type = data[i + 3] & 0x1f;
    if (type == 7) sps = true;
    if (type == 8) pps = true;
    if (type == 5) return sps && pps;
  }
  return false;
}

// Units on their way from the network thread to the decoder thread.
class DecodeQueue {
 public:
  // False when the decoder fell too far behind and the chain is broken. The whole backlog goes, because every frame in it
  // hangs on the oldest one; only a key frame survives its own arrival.
  bool Push(AccessUnit unit) {
    if (units_.size() >= kMaxDecodeBacklog) {
      units_.clear();
      if (!unit.key) return false;
    }
    units_.push_back(std::move(unit));
    return true;
  }
  bool Pop(AccessUnit& out) {
    if (units_.empty()) return false;
    out = std::move(units_.front());
    units_.pop_front();
    return true;
  }
  bool HasKey() const {
    return std::any_of(units_.begin(), units_.end(), [](const AccessUnit& unit) { return unit.key; });
  }
  bool empty() const { return units_.empty(); }
  size_t size() const { return units_.size(); }
  void Clear() { units_.clear(); }

 private:
  std::deque<AccessUnit> units_;
};

class DecoderGate {
 public:
  // A new decoder instance holds no parameter sets and no reference frames.
  void Reset() { parameters_ = synced_ = false; }

  bool Admit(const AccessUnit& unit) const {
    if (unit.key) return (parameters_ && unit.stream == stream_) || SelfContained(unit.data);
    return synced_ && unit.stream == stream_ && unit.frame == next_;
  }

  // The decoder took an admitted unit; `picture` says whether one came out.
  void Fed(const AccessUnit& unit, bool picture) {
    parameters_ = synced_ = true;
    stream_ = unit.stream;
    next_ = unit.frame + 1;
    // A key frame alone proves little: a decoder that fails every delta frame must still be given up.
    if (picture && !unit.key) failures_ = 0;
  }

  // An admitted unit did not decode. True when this decoder should be replaced.
  bool Failed() {
    synced_ = false;
    if (++failures_ < kMaxDecoderFailures) return false;
    failures_ = 0;
    return true;
  }

 private:
  bool parameters_ = false;
  bool synced_ = false;
  uint16_t stream_ = 0;
  uint32_t next_ = 0;
  int failures_ = 0;
};

}  // namespace sos::online::stream
