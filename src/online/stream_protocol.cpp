#include "online/stream_protocol.h"

#include <algorithm>
#include <cstring>

namespace sos::online::stream {
namespace {

class Writer {
 public:
  template <typename T>
  void Put(T value) {
    uint8_t bytes[sizeof(T)];
    std::memcpy(bytes, &value, sizeof(T));
    data_.insert(data_.end(), bytes, bytes + sizeof(T));
  }
  void Bytes(const void* data, size_t size) {
    const auto* p = static_cast<const uint8_t*>(data);
    data_.insert(data_.end(), p, p + size);
  }
  void Header(PacketType type) {
    Put(kMagic0);
    Put(kMagic1);
    Put(kVersion);
    Put(static_cast<uint8_t>(type));
  }
  std::vector<uint8_t> Take() { return std::move(data_); }

 private:
  std::vector<uint8_t> data_;
};

class Reader {
 public:
  Reader(const uint8_t* data, size_t size) : data_(data), size_(size) {}
  template <typename T>
  bool Get(T& value) {
    if (size_ - at_ < sizeof(T)) return false;
    std::memcpy(&value, data_ + at_, sizeof(T));
    at_ += sizeof(T);
    return true;
  }
  bool Bytes(void* out, size_t size) {
    if (size_ - at_ < size) return false;
    std::memcpy(out, data_ + at_, size);
    at_ += size;
    return true;
  }
  size_t Left() const { return size_ - at_; }

 private:
  const uint8_t* data_;
  size_t size_;
  size_t at_ = 0;
};

std::optional<DecodeError> CheckHeader(const uint8_t* data, size_t size, PacketType expected) {
  if (!data || size < 4) return DecodeError::kTruncated;
  if (size > kMaxDatagram) return DecodeError::kOversized;
  if (data[0] != kMagic0 || data[1] != kMagic1) return DecodeError::kBadMagic;
  if (data[2] != kVersion) return DecodeError::kBadVersion;
  if (data[3] != static_cast<uint8_t>(expected)) return DecodeError::kBadType;
  return std::nullopt;
}

template <typename Packet>
std::optional<Packet> Fail(DecodeError* error, DecodeError reason) {
  if (error) *error = reason;
  return std::nullopt;
}

template <typename Packet>
std::optional<Packet> Done(DecodeError* error, Packet&& packet) {
  if (error) *error = DecodeError::kNone;
  return std::move(packet);
}

size_t MaxParityFor(size_t data) { return std::min(kMaxFragments - data, ParityFor(kMaxDataFragments)); }

bool ValidSize(uint16_t width, uint16_t height) {
  return width >= kMinDimension && height >= kMinDimension && width <= kMaxDimension && height <= kMaxDimension;
}

}  // namespace

const char* ErrorName(DecodeError error) {
  switch (error) {
    case DecodeError::kNone: return "ok";
    case DecodeError::kTruncated: return "truncated";
    case DecodeError::kBadMagic: return "bad_magic";
    case DecodeError::kBadVersion: return "bad_version";
    case DecodeError::kBadType: return "bad_type";
    case DecodeError::kOversized: return "oversized";
    case DecodeError::kBadValue: return "bad_value";
  }
  return "bad_packet";
}

std::optional<PacketType> TypeOf(const uint8_t* data, size_t size) {
  if (!data || size < 4 || data[0] != kMagic0 || data[1] != kMagic1 || data[2] != kVersion) return std::nullopt;
  if (data[3] < 1 || data[3] > static_cast<uint8_t>(PacketType::kHello)) return std::nullopt;
  return static_cast<PacketType>(data[3]);
}

std::vector<uint8_t> Encode(const VideoFragment& f) {
  Writer out;
  out.Header(PacketType::kVideo);
  out.Put(f.session);
  out.Put(f.stream);
  out.Put(f.frame);
  out.Put(f.index);
  out.Put(f.count);
  out.Put(static_cast<uint8_t>(f.key ? 1 : 0));
  out.Put(static_cast<uint8_t>(f.codec));
  out.Put(f.parity);
  out.Put(f.tail);
  out.Put(f.width);
  out.Put(f.height);
  out.Put(f.capture_ms);
  out.Bytes(f.payload.data(), f.payload.size());
  return out.Take();
}

std::vector<uint8_t> Encode(const AudioChunk& c) {
  Writer out;
  out.Header(PacketType::kAudio);
  out.Put(c.session);
  out.Put(c.seq);
  out.Put(c.capture_ms);
  out.Put(c.frames);
  out.Put(kAudioChannels);
  out.Put(static_cast<uint8_t>(0));
  out.Bytes(c.samples.data(), c.samples.size() * sizeof(int16_t));
  return out.Take();
}

std::vector<uint8_t> Encode(const KeyRequest& r) {
  Writer out;
  out.Header(PacketType::kKeyRequest);
  out.Put(r.session);
  out.Put(r.stream);
  out.Put(static_cast<uint8_t>(r.reason));
  return out.Take();
}

std::vector<uint8_t> Encode(const Report& r) {
  Writer out;
  out.Header(PacketType::kReport);
  out.Put(r.session);
  out.Put(r.stream);
  out.Put(r.frame);
  out.Put(r.received);
  out.Put(r.lost);
  out.Put(r.late);
  out.Put(r.queue_ms);
  out.Put(r.recv_kbps);
  out.Put(r.decoded_fps);
  return out.Take();
}

std::vector<uint8_t> Encode(const Hello& h) {
  Writer out;
  out.Header(PacketType::kHello);
  out.Put(h.session);
  out.Put(h.width);
  out.Put(h.height);
  out.Put(h.max_fps);
  out.Put(static_cast<uint8_t>(h.streaming ? 1 : 0));
  return out.Take();
}

std::optional<VideoFragment> DecodeVideo(const uint8_t* data, size_t size, DecodeError* error) {
  if (const auto bad = CheckHeader(data, size, PacketType::kVideo)) return Fail<VideoFragment>(error, *bad);
  Reader in(data + 4, size - 4);
  VideoFragment f;
  uint8_t flags = 0, codec = 0;
  if (!in.Get(f.session) || !in.Get(f.stream) || !in.Get(f.frame) || !in.Get(f.index) || !in.Get(f.count) ||
      !in.Get(flags) || !in.Get(codec) || !in.Get(f.parity) || !in.Get(f.tail) || !in.Get(f.width) || !in.Get(f.height) ||
      !in.Get(f.capture_ms)) {
    return Fail<VideoFragment>(error, DecodeError::kTruncated);
  }
  const size_t payload = in.Left();
  if (flags > 1 || codec != static_cast<uint8_t>(Codec::kH264) || f.count == 0 || f.count > kMaxDataFragments ||
      f.parity > MaxParityFor(f.count) || f.index >= size_t(f.count) + f.parity || f.tail == 0 || f.tail > kMaxVideoPayload ||
      !ValidSize(f.width, f.height)) {
    return Fail<VideoFragment>(error, DecodeError::kBadValue);
  }
  if (payload != (f.index == f.count - 1 ? size_t(f.tail) : kMaxVideoPayload)) return Fail<VideoFragment>(error, DecodeError::kBadValue);
  f.key = flags == 1;
  f.codec = Codec::kH264;
  f.payload.resize(payload);
  in.Bytes(f.payload.data(), payload);
  return Done(error, std::move(f));
}

std::optional<AudioChunk> DecodeAudio(const uint8_t* data, size_t size, DecodeError* error) {
  if (const auto bad = CheckHeader(data, size, PacketType::kAudio)) return Fail<AudioChunk>(error, *bad);
  Reader in(data + 4, size - 4);
  AudioChunk c;
  uint8_t channels = 0, reserved = 0;
  if (!in.Get(c.session) || !in.Get(c.seq) || !in.Get(c.capture_ms) || !in.Get(c.frames) || !in.Get(channels) ||
      !in.Get(reserved)) {
    return Fail<AudioChunk>(error, DecodeError::kTruncated);
  }
  if (channels != kAudioChannels || c.frames == 0 || c.frames > kMaxAudioFrames ||
      in.Left() != size_t(c.frames) * kAudioChannels * sizeof(int16_t)) {
    return Fail<AudioChunk>(error, DecodeError::kBadValue);
  }
  c.samples.resize(size_t(c.frames) * kAudioChannels);
  in.Bytes(c.samples.data(), c.samples.size() * sizeof(int16_t));
  return Done(error, std::move(c));
}

std::optional<KeyRequest> DecodeKeyRequest(const uint8_t* data, size_t size, DecodeError* error) {
  if (const auto bad = CheckHeader(data, size, PacketType::kKeyRequest)) return Fail<KeyRequest>(error, *bad);
  Reader in(data + 4, size - 4);
  KeyRequest r;
  uint8_t reason = 0;
  if (!in.Get(r.session) || !in.Get(r.stream) || !in.Get(reason)) return Fail<KeyRequest>(error, DecodeError::kTruncated);
  if (reason > static_cast<uint8_t>(KeyReason::kResize) || in.Left() != 0) return Fail<KeyRequest>(error, DecodeError::kBadValue);
  r.reason = static_cast<KeyReason>(reason);
  return Done(error, std::move(r));
}

std::optional<Report> DecodeReport(const uint8_t* data, size_t size, DecodeError* error) {
  if (const auto bad = CheckHeader(data, size, PacketType::kReport)) return Fail<Report>(error, *bad);
  Reader in(data + 4, size - 4);
  Report r;
  if (!in.Get(r.session) || !in.Get(r.stream) || !in.Get(r.frame) || !in.Get(r.received) || !in.Get(r.lost) ||
      !in.Get(r.late) || !in.Get(r.queue_ms) || !in.Get(r.recv_kbps) || !in.Get(r.decoded_fps)) {
    return Fail<Report>(error, DecodeError::kTruncated);
  }
  if (in.Left() != 0) return Fail<Report>(error, DecodeError::kBadValue);
  return Done(error, std::move(r));
}

std::optional<Hello> DecodeHello(const uint8_t* data, size_t size, DecodeError* error) {
  if (const auto bad = CheckHeader(data, size, PacketType::kHello)) return Fail<Hello>(error, *bad);
  Reader in(data + 4, size - 4);
  Hello h;
  uint8_t streaming = 0;
  if (!in.Get(h.session) || !in.Get(h.width) || !in.Get(h.height) || !in.Get(h.max_fps) || !in.Get(streaming)) {
    return Fail<Hello>(error, DecodeError::kTruncated);
  }
  if (streaming > 1 || h.max_fps == 0 || h.max_fps > 240 || !ValidSize(h.width, h.height) || in.Left() != 0) {
    return Fail<Hello>(error, DecodeError::kBadValue);
  }
  h.streaming = streaming == 1;
  return Done(error, std::move(h));
}

}  // namespace sos::online::stream
