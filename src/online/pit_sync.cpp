#include "online/pit_sync.h"

#include <cstring>

namespace sos::online::pit {
namespace {

class Writer {
 public:
  template <typename T>
  void Put(T value) {
    uint8_t bytes[sizeof(T)];
    std::memcpy(bytes, &value, sizeof(T));
    data_.insert(data_.end(), bytes, bytes + sizeof(T));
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
  bool AtEnd() const { return at_ == size_; }

 private:
  const uint8_t* data_;
  size_t size_;
  size_t at_ = 0;
};

void Header(Writer& out, PacketType type, uint32_t session, uint32_t seq, uint32_t tick) {
  out.Put(kMagic0);
  out.Put(kMagic1);
  out.Put(kVersion);
  out.Put(static_cast<uint8_t>(type));
  out.Put(session);
  out.Put(seq);
  out.Put(tick);
}

bool ReadHeader(Reader& in, PacketType expected, uint32_t& session, uint32_t& seq, uint32_t& tick, DecodeError* error) {
  const auto fail = [&](DecodeError reason) {
    if (error) *error = reason;
    return false;
  };
  uint8_t magic0 = 0, magic1 = 0, version = 0, type = 0;
  if (!in.Get(magic0) || !in.Get(magic1) || !in.Get(version) || !in.Get(type) || !in.Get(session) || !in.Get(seq) ||
      !in.Get(tick)) {
    return fail(DecodeError::kTruncated);
  }
  if (magic0 != kMagic0 || magic1 != kMagic1) return fail(DecodeError::kBadMagic);
  if (version != kVersion) return fail(DecodeError::kBadVersion);
  if (type != static_cast<uint8_t>(expected)) return fail(DecodeError::kBadType);
  if (error) *error = DecodeError::kNone;
  return true;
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
    case DecodeError::kBadLength: return "bad_length";
  }
  return "bad_packet";
}

std::vector<uint8_t> EncodeInput(const InputPacket& input) {
  Writer out;
  Header(out, PacketType::kInput, input.session, input.seq, input.tick);
  out.Put(input.seat);
  out.Put(input.pad.buttons);
  out.Put(input.pad.left_x);
  out.Put(input.pad.left_y);
  out.Put(input.pad.right_x);
  out.Put(input.pad.right_y);
  out.Put(input.pad.l2);
  out.Put(input.pad.r2);
  return out.Take();
}

std::vector<uint8_t> EncodePing(uint32_t session, uint32_t seq, uint32_t tick) {
  Writer out;
  Header(out, PacketType::kPing, session, seq, tick);
  return out.Take();
}

std::vector<uint8_t> EncodePong(uint32_t session, uint32_t seq, uint32_t tick) {
  Writer out;
  Header(out, PacketType::kPong, session, seq, tick);
  return out.Take();
}

std::vector<uint8_t> EncodeHostState(uint32_t session, uint32_t seq, uint32_t state) {
  Writer out;
  Header(out, PacketType::kHostState, session, seq, state);
  return out.Take();
}

std::optional<InputPacket> DecodeInput(const uint8_t* data, size_t size, DecodeError* error) {
  const auto fail = [&](DecodeError reason) {
    if (error) *error = reason;
    return std::optional<InputPacket>();
  };
  if (!data || size > kMaxPacket) return fail(size > kMaxPacket ? DecodeError::kOversized : DecodeError::kTruncated);
  Reader in(data, size);
  InputPacket input;
  if (!ReadHeader(in, PacketType::kInput, input.session, input.seq, input.tick, error)) return std::nullopt;
  if (!in.Get(input.seat) || !in.Get(input.pad.buttons) || !in.Get(input.pad.left_x) || !in.Get(input.pad.left_y) ||
      !in.Get(input.pad.right_x) || !in.Get(input.pad.right_y) || !in.Get(input.pad.l2) || !in.Get(input.pad.r2)) {
    return fail(DecodeError::kTruncated);
  }
  if (!in.AtEnd() || input.seat > 1 || input.tick == 0) return fail(DecodeError::kBadLength);
  if (error) *error = DecodeError::kNone;
  return input;
}

bool DecodePing(const uint8_t* data, size_t size, uint32_t* session, uint32_t* seq, uint32_t* tick) {
  if (!data || size != kHeaderBytes) return false;
  Reader in(data, size);
  DecodeError error = DecodeError::kNone;
  if (!ReadHeader(in, PacketType::kPing, *session, *seq, *tick, &error)) return false;
  return in.AtEnd();
}

bool DecodePong(const uint8_t* data, size_t size, uint32_t* session, uint32_t* seq, uint32_t* tick) {
  if (!data || size != kHeaderBytes) return false;
  Reader in(data, size);
  DecodeError error = DecodeError::kNone;
  if (!ReadHeader(in, PacketType::kPong, *session, *seq, *tick, &error)) return false;
  return in.AtEnd();
}

bool DecodeHostState(const uint8_t* data, size_t size, uint32_t* session, uint32_t* seq, uint32_t* state) {
  if (!data || size != kHeaderBytes) return false;
  Reader in(data, size);
  DecodeError error = DecodeError::kNone;
  if (!ReadHeader(in, PacketType::kHostState, *session, *seq, *state, &error)) return false;
  return in.AtEnd() && *state <= kHostSessionEnded;
}

}  // namespace sos::online::pit
