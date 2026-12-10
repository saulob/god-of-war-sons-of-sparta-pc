// The encrypted, authenticated path between the host and its guest: every stream, input and control datagram of one
// session. Each side publishes an X25519 key through the lobby service, which delivers it only to the other seat of the
// same room over its authenticated connection. The shared secret of those two keys authenticates a hello, so only the
// peer the service introduced can complete it; both directions are then sealed with AES-256-GCM under keys derived
// from the secret and both hello nonces, and a sliding window refuses replays. A hello or a datagram of another key,
// room, player pair, build or earlier channel never opens.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "crypto.h"

namespace sos::peer {

inline constexpr size_t kMaxPlain = 1200;
inline constexpr size_t kSealedHeader = 10;
inline constexpr size_t kOverhead = kSealedHeader + sos::crypto::AeadKey::kTagBytes;
inline constexpr size_t kMaxSealed = kMaxPlain + kOverhead;
inline constexpr size_t kNonceBytes = 16;
inline constexpr size_t kHelloBytes = 4 + kNonceBytes + 32;
inline constexpr size_t kReplayWindow = 1024;

enum class Role : uint8_t { kHost = 1, kGuest = 2 };

using PublicKey = std::array<uint8_t, 32>;

struct Binding {
  std::string room;
  std::string host_player;
  std::string guest_player;
  uint32_t build = 0;
  PublicKey peer_public{};  // the key the lobby service delivered for the other seat
};

enum class HelloResult { kNotHello, kRejected, kSame, kKeyed };

struct ChannelStats {
  uint64_t sealed = 0;
  uint64_t opened = 0;
  uint64_t rejected = 0;  // bad size, wrong key or altered bytes
  // Of `rejected`: refused before the peer proved these keys, as datagrams of an earlier session still queued are.
  uint64_t early = 0;
  uint64_t replayed = 0;  // already seen, or older than the window
  uint64_t hellos_rejected = 0;
};

bool IsHello(const uint8_t* data, size_t size);
bool IsSealed(const uint8_t* data, size_t size);
bool PublicKeyFromHex(const std::string& hex, PublicKey& out);
std::string PublicKeyToHex(const PublicKey& key);

// RFC 5869 with HMAC-SHA-256.
bool Hkdf(const uint8_t* ikm, size_t ikm_size, const uint8_t* salt, size_t salt_size, const uint8_t* info,
          size_t info_size, uint8_t* out, size_t out_size);

class Channel {
 public:
  // `own` is the key whose public half was published for this room.
  bool Begin(Role role, const Binding& binding, std::shared_ptr<sos::crypto::X25519Key> own);
  void End();

  bool active() const;
  bool ready() const;      // keys derived from the peer's hello
  bool confirmed() const;  // the peer sealed a datagram with them: it holds the same keys

  std::vector<uint8_t> Hello() const;
  HelloResult OnHello(const uint8_t* data, size_t size);

  // `out` gets size + kOverhead bytes; false before the keys exist.
  bool Seal(const uint8_t* plain, size_t size, std::vector<uint8_t>& out);
  // The sealed size, or 0 when it cannot be sent. `sealed` holds kMaxSealed bytes.
  size_t Seal(const uint8_t* plain, size_t size, uint8_t* sealed);
  // The plain size, or 0 when the datagram is refused. `plain` holds kMaxPlain bytes.
  size_t Open(const uint8_t* sealed, size_t size, uint8_t* plain);

  ChannelStats stats() const;

 private:
  static constexpr size_t kRetired = 64;

  void Derive(const uint8_t* peer_nonce);
  bool Accept(uint64_t seq);

  mutable std::mutex mutex_;
  bool active_ = false;
  Role role_ = Role::kHost;
  std::array<uint8_t, 32> shared_{};
  std::array<uint8_t, 32> hello_key_{};
  std::vector<uint8_t> context_;
  std::array<uint8_t, kNonceBytes> own_nonce_{};
  std::array<uint8_t, kNonceBytes> peer_nonce_{};
  bool have_peer_ = false;
  bool ready_ = false;
  bool confirmed_ = false;
  std::unique_ptr<sos::crypto::AeadKey> send_key_;
  std::unique_ptr<sos::crypto::AeadKey> receive_key_;
  // Never reset by a new peer nonce: a send key repeats only with the same two nonces, and the counter must not.
  uint64_t send_seq_ = 0;
  uint64_t highest_ = 0;
  std::array<uint64_t, kReplayWindow / 64> window_{};
  std::array<std::array<uint8_t, kNonceBytes>, kRetired> retired_{};
  size_t retired_count_ = 0, retired_next_ = 0;
  ChannelStats stats_;
};

}  // namespace sos::peer
