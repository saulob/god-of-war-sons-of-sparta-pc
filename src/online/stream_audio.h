// The host's game audio for the stream: the game's own output ports, mixed to one stereo timeline and cut into the
// protocol's chunks. The main port is the clock; music and effects queued on other ports join the chunk of the period they
// belong to. Nothing here reads a microphone or the desktop. Pure.
#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <vector>

#include "online/stream_protocol.h"

namespace sos::online::stream {

enum class PortRole { kMain, kMusic };

inline int16_t Clamp16(int value) { return int16_t(std::clamp(value, -32768, 32767)); }

class AudioMixer {
 public:
  using Sink = std::vector<AudioChunk>;

  // `stereo` holds `frames` interleaved s16 frames. A main-port buffer closes the previous period and starts the next
  // one; the chunks of the closed period are appended to `out`.
  void Add(PortRole role, const int16_t* stereo, size_t frames, double now_seconds, Sink& out) {
    if (role == PortRole::kMusic) {
      music_.insert(music_.end(), stereo, stereo + frames * 2);
      const size_t cap = size_t(kSampleRate) * 2;  // one second per channel pair
      if (music_.size() > cap) music_.erase(music_.begin(), music_.begin() + std::ptrdiff_t(music_.size() - cap));
      return;
    }
    Flush(out);
    pending_.assign(stereo, stereo + frames * 2);
    pending_time_ = now_seconds;
    has_pending_ = true;
  }

  // Ends the stream cleanly: the last period is delivered.
  void Finish(Sink& out) {
    Flush(out);
    music_.clear();
  }

  uint32_t chunks_made() const { return seq_; }

 private:
  void Flush(Sink& out) {
    if (!has_pending_) return;
    has_pending_ = false;
    const size_t frames = pending_.size() / 2;
    const size_t mixed = std::min(frames, music_.size() / 2);
    for (size_t i = 0; i < mixed * 2; ++i) pending_[i] = Clamp16(int(pending_[i]) + int(music_[i]));
    music_.erase(music_.begin(), music_.begin() + std::ptrdiff_t(mixed * 2));
    for (size_t at = 0; at < frames; at += kMaxAudioFrames) {
      const size_t count = std::min(kMaxAudioFrames, frames - at);
      AudioChunk chunk;
      chunk.seq = ++seq_;
      chunk.frames = uint16_t(count);
      const double seconds = pending_time_ + double(at) / double(kSampleRate);
      chunk.capture_ms = uint32_t(seconds * 1000.0);
      chunk.samples.assign(pending_.begin() + std::ptrdiff_t(at * 2), pending_.begin() + std::ptrdiff_t((at + count) * 2));
      out.push_back(std::move(chunk));
    }
  }

  std::vector<int16_t> pending_;
  std::vector<int16_t> music_;
  double pending_time_ = 0;
  bool has_pending_ = false;
  uint32_t seq_ = 0;
};

// Folds a game port's frames to interleaved stereo s16: mono is duplicated, 7.1 (FL FR C LFE BL BR SL SR) keeps the fronts
// at full level and the centre and surrounds at -3 dB, as the local mix does.
inline void ToStereoS16(const void* data, size_t frames, int channels, bool is_float, std::vector<int16_t>& out) {
  out.assign(frames * 2, 0);
  const auto sample = [&](size_t frame, int channel) {
    const size_t index = frame * size_t(channels) + size_t(channel);
    if (is_float) return static_cast<const float*>(data)[index];
    return float(static_cast<const int16_t*>(data)[index]) / 32768.0f;
  };
  constexpr float k = 0.70710678f;
  for (size_t f = 0; f < frames; ++f) {
    float l, r;
    if (channels == 1) {
      l = r = sample(f, 0);
    } else if (channels >= 8) {
      l = sample(f, 0) + k * (sample(f, 2) + sample(f, 4) + sample(f, 6));
      r = sample(f, 1) + k * (sample(f, 2) + sample(f, 5) + sample(f, 7));
    } else {
      l = sample(f, 0);
      r = sample(f, 1);
    }
    out[f * 2] = Clamp16(int(std::clamp(l, -1.0f, 1.0f) * 32767.0f));
    out[f * 2 + 1] = Clamp16(int(std::clamp(r, -1.0f, 1.0f) * 32767.0f));
  }
}

}  // namespace sos::online::stream
