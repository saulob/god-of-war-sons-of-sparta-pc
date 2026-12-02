// Host-side rate control: the guest's reports decide the bitrate, frame rate and size of the next frames, and a pacer spreads
// the fragments of a frame over time. Video gives way; input and session control never wait for it. Pure.
#pragma once

#include <algorithm>
#include <cstdint>

#include "online/stream_protocol.h"

namespace sos::online::stream {

struct Profile {
  uint16_t width = 1280;
  uint16_t height = 720;
  uint8_t fps = 60;
  uint32_t kbps = 6000;
  bool operator==(const Profile&) const = default;
};

inline constexpr uint32_t kMinKbps = 1200;
inline constexpr uint32_t kMaxKbps = 12000;
inline constexpr uint32_t kStartKbps = 6000;

// How many pixels the encoder is asked for at a bitrate: 720p60 down to 360p30 under pressure.
inline Profile ProfileFor(uint32_t kbps, uint16_t max_width, uint16_t max_height) {
  Profile profile;
  profile.kbps = std::clamp(kbps, kMinKbps, kMaxKbps);
  profile.width = std::min<uint16_t>(max_width, 1280);
  profile.height = std::min<uint16_t>(max_height, 720);
  profile.fps = profile.kbps < 2500 ? 30 : 60;
  if (profile.kbps < 1800) {
    profile.width = uint16_t(profile.width * 3 / 4 / 2 * 2);
    profile.height = uint16_t(profile.height * 3 / 4 / 2 * 2);
  }
  return profile;
}

class CongestionControl {
 public:
  explicit CongestionControl(uint32_t start_kbps = kStartKbps) : kbps_(std::clamp(start_kbps, kMinKbps, kMaxKbps)) {}

  // One guest report. Returns true when the target changed.
  bool OnReport(const Report& report, double now) {
    const uint32_t total = uint32_t(report.received) + report.lost;
    const double loss = total ? double(report.lost) / double(total) : 0.0;
    const bool congested = loss > 0.02 || report.queue_ms > 120 || report.late > 3;
    if (congested) {
      clean_ = 0;
      if (now - last_cut_ < 1.0) return false;
      last_cut_ = now;
      return Set(std::max<uint32_t>(kMinKbps, kbps_ * 3 / 4));
    }
    // Probe upward only while the path really carries what is sent.
    if (++clean_ >= 3 && report.recv_kbps >= kbps_ * 8 / 10 && now - last_cut_ > 3.0) {
      clean_ = 0;
      return Set(std::min<uint32_t>(kMaxKbps, kbps_ + kbps_ / 20 + 50));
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

  uint32_t kbps_;
  unsigned clean_ = 0;
  double last_cut_ = -10;
};

// Spreads a frame's datagrams at about 1.5 times the target rate, so a key frame is a short train and never a wall.
class Pacer {
 public:
  void SetRate(uint32_t kbps) { bytes_per_second_ = double(kbps) * 1000.0 / 8.0 * 1.5; }

  // The time at which a datagram of `bytes` may leave.
  double Schedule(double now, size_t bytes) {
    next_ = std::max(next_, now - kBurstSeconds);
    const double at = std::max(now, next_);
    next_ += double(bytes) / bytes_per_second_;
    return at;
  }

 private:
  static constexpr double kBurstSeconds = 0.002;
  double bytes_per_second_ = double(kStartKbps) * 1000.0 / 8.0 * 1.5;
  double next_ = 0;
};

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

 private:
  bool wanted_ = true;
  KeyReason reason_ = KeyReason::kStart;
  double last_ = -100;
};

}  // namespace sos::online::stream
