// Clocks shared by the Pit's input channel and the game stream, in seconds, never in frames.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace sos::online {

inline constexpr double kRttWindowSeconds = 2.0;

// A fixed rate on any frame rate: at most one send per frame, and a slow frame does not buy a burst afterwards.
class SendClock {
 public:
  explicit SendClock(double hz) : period_(1.0 / hz) {}
  bool Due(double now) {
    if (now < next_) return false;
    next_ = std::max(next_ + period_, now + period_ * 0.5);
    return true;
  }
  void SetRate(double hz) { period_ = 1.0 / hz; }
  double NextDue() const { return next_; }

 private:
  double period_;
  double next_ = 0;
};

// A round trip from the sequence numbers the peer acknowledges, the lowest of the last two seconds.
class RoundTrip {
 public:
  void NoteSent(uint32_t seq, double now) { sent_[seq % sent_.size()] = {seq, now}; }
  void NoteAck(uint32_t seq, double now) {
    if (seq == 0 || seq == acked_) return;
    acked_ = seq;
    const Sent& sent = sent_[seq % sent_.size()];
    if (sent.seq != seq || now < sent.at) return;
    samples_[next_++ % samples_.size()] = {now, now - sent.at};
  }
  std::optional<int> Ms(double now) const {
    std::optional<double> lowest;
    for (const Sample& sample : samples_) {
      if (sample.at <= 0 || now - sample.at > kRttWindowSeconds) continue;
      if (!lowest || sample.seconds < *lowest) lowest = sample.seconds;
    }
    if (!lowest) return std::nullopt;
    return int(std::lround(*lowest * 1000.0));
  }

 private:
  struct Sent {
    uint32_t seq = 0;
    double at = 0;
  };
  struct Sample {
    double at = 0;
    double seconds = 0;
  };
  std::array<Sent, 128> sent_{};
  std::array<Sample, 64> samples_{};
  size_t next_ = 0;
  uint32_t acked_ = 0;
};

// The host's clock as this PC sees it: the fastest datagram of the last samples is the closest to the true offset.
class HostClock {
 public:
  void Note(double host_seconds, double now) {
    offsets_[next_++ % offsets_.size()] = now - host_seconds;
    count_ = std::min(count_ + 1, offsets_.size());
  }
  std::optional<double> HostNow(double now) const {
    if (count_ == 0) return std::nullopt;
    return now - Offset();
  }
  // Local time at which the host's `host_seconds` happened.
  std::optional<double> LocalTime(double host_seconds) const {
    if (count_ == 0) return std::nullopt;
    return host_seconds + Offset();
  }
  void Clear() { next_ = count_ = 0; }

 private:
  double Offset() const {
    double lowest = offsets_[0];
    for (size_t i = 1; i < count_; ++i) lowest = std::min(lowest, offsets_[i]);
    return lowest;
  }

  std::array<double, 64> offsets_{};
  size_t next_ = 0;
  size_t count_ = 0;
};

}  // namespace sos::online
