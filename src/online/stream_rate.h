// Host-side rate control: the guest's reports decide the bitrate, frame rate and size of the next frames, and a pacer spreads
// the fragments of a frame over time. Video gives way; input and session control never wait for it. Pure.
#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <utility>
#include <vector>

#include "online/stream_protocol.h"

namespace sos::online::stream {

struct Profile {
  uint16_t width = 1280;
  uint16_t height = 720;
  uint8_t fps = 60;
  uint32_t kbps = 6000;
  uint8_t tier = 2;
  bool operator==(const Profile&) const = default;
};

inline constexpr uint32_t kMinKbps = 1200;
inline constexpr uint32_t kMaxKbps = 40000;
inline constexpr uint32_t kStartKbps = 20000;
inline constexpr uint16_t kMaxStreamWidth = 1920;
inline constexpr uint16_t kMaxStreamHeight = 1080;
// A key frame is bounded by two frames of rate-control buffer; it must still fit the framing with a quarter to spare.
static_assert(size_t(kMaxKbps) * 1000 / 8 / 60 * 2 * 5 / 4 <= kMaxFrameBytes, "a key frame at the top rate must fit the framing");

struct Size {
  uint16_t width = 0;
  uint16_t height = 0;
};

// The source scaled to fit the box with its own aspect ratio, never enlarged, with even sides: no bars inside the video.
inline Size FitInside(uint16_t source_width, uint16_t source_height, uint16_t box_width, uint16_t box_height) {
  uint64_t width = source_width, height = source_height;
  if (!width || !height) {
    width = box_width;
    height = box_height;
  } else if (width > box_width || height > box_height) {
    if (uint64_t(box_width) * height <= uint64_t(box_height) * width) {
      height = (height * box_width + width / 2) / width;
      width = box_width;
    } else {
      width = (width * box_height + height / 2) / height;
      height = box_height;
    }
  }
  return {uint16_t(std::max<uint64_t>(width & ~uint64_t(1), kMinDimension)), uint16_t(std::max<uint64_t>(height & ~uint64_t(1), kMinDimension))};
}

// The picture quality tier for a bitrate: 3 is the source's own size (up to 1080p) at 60 fps, 2 is 720p60, 1 is 720p30 and
// 0 is 540p30. A step down happens only below the rate that held the tier, a step up only with headroom over the rate that
// would have kept it, because every change of shape reopens the encoder on a new stream.
inline uint8_t TierFor(uint32_t kbps, const Profile* current) {
  constexpr uint32_t kEnter[4] = {0, 1800, 2500, 9000};
  constexpr uint32_t kRise[4] = {0, 2300, 3200, 11000};
  constexpr uint32_t kStay[4] = {0, 1800, 2500, 7000};
  const uint32_t* climb = current ? kRise : kEnter;
  uint8_t tier = current ? current->tier : 0;
  while (tier < 3 && kbps >= climb[tier + 1]) ++tier;
  while (tier > 0 && kbps < kStay[tier]) --tier;
  return tier;
}

// What the encoder is asked for. `max_*` is what the guest can show; `source_*` is the game's own frame (0 until known).
inline Profile ProfileFor(uint32_t kbps, uint16_t max_width, uint16_t max_height, const Profile* current = nullptr,
                          uint16_t source_width = 0, uint16_t source_height = 0) {
  Profile profile;
  profile.kbps = std::clamp(kbps, kMinKbps, kMaxKbps);
  profile.tier = TierFor(profile.kbps, current);
  profile.fps = profile.tier >= 2 ? 60 : 30;
  const uint16_t box_width = profile.tier == 3 ? kMaxStreamWidth : profile.tier == 0 ? 960 : 1280;
  const uint16_t box_height = profile.tier == 3 ? kMaxStreamHeight : profile.tier == 0 ? 540 : 720;
  const Size size = FitInside(source_width, source_height, std::min(max_width, box_width), std::min(max_height, box_height));
  profile.width = size.width;
  profile.height = size.height;
  return profile;
}

// Fragment loss the parity absorbs without a change of bitrate; above kCutLoss the path is dropping what it is sent.
inline constexpr double kProbeLoss = 0.02;
inline constexpr double kCutLoss = 0.10;

class CongestionControl {
 public:
  // A healthy path is never pushed above its start, or above 20 Mbit/s: 1080p60 holds there, and a higher rate only costs the
  // encoder, the sender and the guest's decoder more work. A start above that (SOS_STREAM_KBPS) is the ceiling itself.
  explicit CongestionControl(uint32_t start_kbps = kStartKbps)
      : kbps_(std::clamp(start_kbps, kMinKbps, kMaxKbps)), ceiling_(std::max(kbps_, kStartKbps)) {}

  // One guest report; `received` and `lost` count fragments. Returns true when the target changed.
  bool OnReport(const Report& report, double now) {
    window_[next_] = {report.received, report.lost};
    next_ = (next_ + 1) % kLossWindow;
    filled_ = std::min(filled_ + 1, kLossWindow);
    uint32_t received = 0, lost = 0;
    for (size_t i = 0; i < filled_; ++i) {
      received += window_[i].received;
      lost += window_[i].lost;
    }
    const uint32_t total = received + lost;
    const double loss = total ? double(lost) / double(total) : 0.0;
    const bool congested = loss > kCutLoss || report.queue_ms > 120 || report.late > 3;
    if (congested) {
      clean_ = 0;
      if (now - last_cut_ < 1.0) return false;
      last_cut_ = now;
      return Set(std::max<uint32_t>(kMinKbps, kbps_ * 3 / 4));
    }
    if (loss > kProbeLoss) {
      clean_ = 0;
      return false;
    }
    // Probe upward only while the path really carries what is sent.
    if (++clean_ >= 3 && report.recv_kbps >= kbps_ * 8 / 10 && now - last_cut_ > 3.0) {
      clean_ = 0;
      return Set(std::min<uint32_t>(ceiling_, kbps_ + kbps_ / 20 + 50));
    }
    return false;
  }

  // The socket refused a datagram: the path is already full.
  bool OnSendFailure(double now) {
    if (now - last_cut_ < 1.0) return false;
    last_cut_ = now;
    clean_ = 0;
    return Set(std::max<uint32_t>(kMinKbps, kbps_ * 3 / 4));
  }

  uint32_t kbps() const { return kbps_; }

 private:
  bool Set(uint32_t kbps) {
    if (kbps == kbps_) return false;
    kbps_ = kbps;
    return true;
  }

  // Loss is judged over the last second: one report holds about a hundred fragments, too few to tell a bad path from bad luck.
  static constexpr size_t kLossWindow = 4;
  struct Sample {
    uint32_t received = 0;
    uint32_t lost = 0;
  };

  uint32_t kbps_;
  uint32_t ceiling_;
  unsigned clean_ = 0;
  double last_cut_ = -10;
  Sample window_[kLossWindow];
  size_t next_ = 0;
  size_t filled_ = 0;
};

// Spreads a frame's datagrams, parity included, at about 1.5 times the target rate, so a key frame is a short train and
// never a wall.
class Pacer {
 public:
  void SetRate(uint32_t kbps) { bytes_per_second_ = RateFor(kbps); }

  // The time at which a datagram of `bytes` may leave.
  double Schedule(double now, size_t bytes) {
    next_ = std::max(next_, now - kBurstSeconds);
    const double at = std::max(now, next_);
    next_ += double(bytes) / bytes_per_second_;
    return at;
  }

 private:
  static constexpr double kBurstSeconds = 0.002;
  static double RateFor(uint32_t kbps) { return double(kbps) * 1000.0 / 8.0 * 1.5 * (100 + kParityPercent) / 100.0; }

  double bytes_per_second_ = RateFor(kStartKbps);
  double next_ = 0;
};

inline constexpr size_t kMaxQueuedFrames = 4;
inline constexpr double kPacerMinWaitSeconds = 0.0002;

// Frames waiting for the sender. False when it could not keep up: what waited is stale and is dropped.
template <typename Frame>
bool OfferFrame(std::deque<Frame>& queue, Frame&& frame) {
  const bool overflow = queue.size() >= kMaxQueuedFrames;
  if (overflow) queue.clear();
  queue.push_back(std::move(frame));
  return !overflow;
}

// One frame's datagrams, each released when the pacer allows it.
template <typename Now, typename WaitUntil, typename Send>
void SendPaced(Pacer& pacer, const std::vector<std::vector<uint8_t>>& frame, Now now, WaitUntil wait_until, Send send) {
  for (const auto& datagram : frame) {
    wait_until(pacer.Schedule(now(), datagram.size()));
    send(datagram);
  }
}

// Whether the host should start a new key frame: on request, or after too long without one.
class KeyFramePolicy {
 public:
  static constexpr double kIntervalSeconds = 4.0;
  static constexpr double kMinGapSeconds = 0.2;

  void Request(KeyReason reason) {
    wanted_ = true;
    reason_ = reason;
  }
  bool Take(double now, KeyReason* reason = nullptr) {
    const bool periodic = now - last_ >= kIntervalSeconds;
    if (!(wanted_ || periodic) || now - last_ < kMinGapSeconds) return false;
    if (reason) *reason = wanted_ ? reason_ : KeyReason::kLoss;
    wanted_ = false;
    last_ = now;
    return true;
  }
  // Every key frame that leaves answers what was asked before it, also one the encoder made by itself.
  void Sent(double now) {
    last_ = now;
    wanted_ = false;
  }

 private:
  bool wanted_ = true;
  KeyReason reason_ = KeyReason::kStart;
  double last_ = -100;
};

}  // namespace sos::online::stream
