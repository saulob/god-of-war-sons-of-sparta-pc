// The Pit's input channel: the guest's physical pad goes to the host, which registers it as native player 2. The datagrams
// carry no addresses, pointers or code, and every value is bounded before it is used.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "online/timing.h"

namespace sos::online::pit {

inline constexpr uint8_t kMagic0 = 'S';
inline constexpr uint8_t kMagic1 = 'P';
inline constexpr uint8_t kVersion = 3;
inline constexpr size_t kHeaderBytes = 16;
inline constexpr size_t kMaxPacket = 64;
inline constexpr uint32_t kMaxSeqJump = 3000;
inline constexpr double kInputHz = 60.0;
inline constexpr double kInputHoldSeconds = 0.25;

enum class PacketType : uint8_t { kInput = 1, kPing = 3, kPong = 4, kHostState = 5 };

struct Pad {
  uint32_t buttons = 0;
  uint8_t left_x = 128, left_y = 128, right_x = 128, right_y = 128;
  uint8_t l2 = 0, r2 = 0;
  bool operator==(const Pad&) const = default;
};

struct InputPacket {
  uint32_t session = 0;
  uint32_t seq = 0;
  uint32_t tick = 0;
  uint8_t seat = 0;
  Pad pad;
};

enum class DecodeError { kNone, kTruncated, kBadMagic, kBadVersion, kBadType, kOversized, kBadLength };

const char* ErrorName(DecodeError error);

std::vector<uint8_t> EncodeInput(const InputPacket& input);
std::vector<uint8_t> EncodePing(uint32_t session, uint32_t seq, uint32_t tick);
std::vector<uint8_t> EncodePong(uint32_t session, uint32_t seq, uint32_t tick);

// The host tells the guest whether it is choosing challengers (1), fighting (2) or elsewhere (0); `state` rides in the tick.
// kHostSessionEnded: the run is over and the host is back in The Pit, so the guest leaves the room itself.
inline constexpr uint32_t kHostSessionEnded = 3;
std::vector<uint8_t> EncodeHostState(uint32_t session, uint32_t seq, uint32_t state);
bool DecodeHostState(const uint8_t* data, size_t size, uint32_t* session, uint32_t* seq, uint32_t* state);

std::optional<InputPacket> DecodeInput(const uint8_t* data, size_t size, DecodeError* error = nullptr);
bool DecodePing(const uint8_t* data, size_t size, uint32_t* session, uint32_t* seq, uint32_t* tick);
bool DecodePong(const uint8_t* data, size_t size, uint32_t* session, uint32_t* seq, uint32_t* tick);

// A guest speaks for seat 1 only, in one session, and a replayed or absurdly old datagram is refused.
enum class Verdict { kAccepted, kWrongSession, kWrongSeat, kOld, kAbsurd };

class InputGate {
 public:
  Verdict Check(const InputPacket& input, int from_seat, uint32_t session) {
    if (input.session != session) return Verdict::kWrongSession;
    if (from_seat != int(input.seat) || input.seat == 0) return Verdict::kWrongSeat;
    if (input.seq <= last_) return Verdict::kOld;
    if (input.seq - last_ > kMaxSeqJump) return Verdict::kAbsurd;
    last_ = input.seq;
    return Verdict::kAccepted;
  }
  uint32_t last() const { return last_; }

 private:
  uint32_t last_ = 0;
};

// What the host's native player 2 reads: the guest's whole pad, everywhere, as a second physical controller would be.
// A guest that falls silent releases every button.
class RemotePad {
 public:
  struct View {
    bool connected = false;
    Pad pad;
  };

  void Accept(const Pad& pad, double now) {
    pad_ = pad;
    heard_ = now;
  }
  bool ready() const { return heard_ > 0; }
  double heard() const { return heard_; }

  View Current(double now) const {
    if (heard_ <= 0) return {};
    if (now - heard_ > kInputHoldSeconds) return {true, Pad{}};
    Pad pad = pad_;
    return {true, pad};
  }

  void Reset() { *this = RemotePad{}; }

 private:
  Pad pad_;
  double heard_ = 0;
};

}  // namespace sos::online::pit
