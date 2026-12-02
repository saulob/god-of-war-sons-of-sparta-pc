// The host's game stream: video and audio datagrams from seat 0 to the guest, and the guest's reports back. Everything is
// bounded before it is used and carries no addresses, pointers or code. Video is H.264 access units split into fragments;
// audio is 48 kHz stereo PCM in chunks of at most 256 frames.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace sos::online::stream {

inline constexpr uint8_t kMagic0 = 'S';
inline constexpr uint8_t kMagic1 = 'V';
inline constexpr uint8_t kVersion = 1;
inline constexpr size_t kMaxDatagram = 1200;
inline constexpr size_t kVideoHeaderBytes = 28;
inline constexpr size_t kMaxVideoPayload = kMaxDatagram - kVideoHeaderBytes;
inline constexpr size_t kMaxFragments = 256;
inline constexpr size_t kMaxFrameBytes = kMaxFragments * kMaxVideoPayload;
inline constexpr uint16_t kMaxDimension = 3840;
inline constexpr uint16_t kMinDimension = 64;

inline constexpr uint32_t kSampleRate = 48000;
inline constexpr uint8_t kAudioChannels = 2;
inline constexpr size_t kMaxAudioFrames = 256;
inline constexpr size_t kAudioHeaderBytes = 20;

enum class PacketType : uint8_t { kVideo = 1, kAudio = 2, kKeyRequest = 3, kReport = 4, kHello = 5 };

enum class Codec : uint8_t { kH264 = 1 };

enum class KeyReason : uint8_t { kStart = 0, kLoss = 1, kDecoderError = 2, kResize = 3 };

struct VideoFragment {
  uint32_t session = 0;
  uint16_t stream = 0;
  uint32_t frame = 0;
  uint16_t index = 0;
  uint16_t count = 0;
  bool key = false;
  Codec codec = Codec::kH264;
  uint16_t width = 0;
  uint16_t height = 0;
  uint32_t capture_ms = 0;
  std::vector<uint8_t> payload;
};

struct AudioChunk {
  uint32_t session = 0;
  uint32_t seq = 0;
  uint32_t capture_ms = 0;
  uint16_t frames = 0;
  std::vector<int16_t> samples;
};

struct KeyRequest {
  uint32_t session = 0;
  uint16_t stream = 0;
  KeyReason reason = KeyReason::kLoss;
};

// What the guest saw in the last window: the host's congestion controller reads it.
struct Report {
  uint32_t session = 0;
  uint16_t stream = 0;
  uint32_t frame = 0;
  uint16_t received = 0;
  uint16_t lost = 0;
  uint16_t late = 0;
  uint16_t queue_ms = 0;
  uint16_t recv_kbps = 0;
  uint8_t decoded_fps = 0;
};

struct Hello {
  uint32_t session = 0;
  uint16_t width = 0;
  uint16_t height = 0;
  uint8_t max_fps = 60;
  bool streaming = false;
};

enum class DecodeError { kNone, kTruncated, kBadMagic, kBadVersion, kBadType, kOversized, kBadValue };

const char* ErrorName(DecodeError error);

std::optional<PacketType> TypeOf(const uint8_t* data, size_t size);

std::vector<uint8_t> Encode(const VideoFragment& fragment);
std::vector<uint8_t> Encode(const AudioChunk& chunk);
std::vector<uint8_t> Encode(const KeyRequest& request);
std::vector<uint8_t> Encode(const Report& report);
std::vector<uint8_t> Encode(const Hello& hello);

std::optional<VideoFragment> DecodeVideo(const uint8_t* data, size_t size, DecodeError* error = nullptr);
std::optional<AudioChunk> DecodeAudio(const uint8_t* data, size_t size, DecodeError* error = nullptr);
std::optional<KeyRequest> DecodeKeyRequest(const uint8_t* data, size_t size, DecodeError* error = nullptr);
std::optional<Report> DecodeReport(const uint8_t* data, size_t size, DecodeError* error = nullptr);
std::optional<Hello> DecodeHello(const uint8_t* data, size_t size, DecodeError* error = nullptr);

}  // namespace sos::online::stream
