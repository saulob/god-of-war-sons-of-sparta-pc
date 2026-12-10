#include "peer_channel.h"

#include <algorithm>
#include <cstring>

#include "online/random.h"

namespace sos::peer {
namespace {

constexpr uint8_t kHelloMagic[2] = {'S', 'K'};
constexpr uint8_t kSealedMagic[2] = {'S', 'E'};
constexpr uint8_t kVersion = 2;
constexpr char kHelloLabel[] = "sos-peer-hello-2";
constexpr char kKeysLabel[] = "sos-peer-keys-2";

void PutU64(uint8_t* at, uint64_t value) {
  for (int i = 7; i >= 0; --i, value >>= 8) at[i] = uint8_t(value);
}

uint64_t GetU64(const uint8_t* at) {
  uint64_t value = 0;
  for (int i = 0; i < 8; ++i) value = (value << 8) | at[i];
  return value;
}

void Nonce(Role sender, uint64_t seq, uint8_t (&nonce)[12]) {
  nonce[0] = 'S';
  nonce[1] = 'P';
  nonce[2] = 0;
  nonce[3] = uint8_t(sender);
  PutU64(nonce + 4, seq);
}

bool SameBytes(const uint8_t* a, const uint8_t* b, size_t size) {
  uint8_t diff = 0;
  for (size_t i = 0; i < size; ++i) diff |= uint8_t(a[i] ^ b[i]);
  return diff == 0;
}

Role Other(Role role) { return role == Role::kHost ? Role::kGuest : Role::kHost; }

int HexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

}  // namespace

bool IsHello(const uint8_t* data, size_t size) {
  return size == kHelloBytes && data[0] == kHelloMagic[0] && data[1] == kHelloMagic[1];
}

bool IsSealed(const uint8_t* data, size_t size) {
  return size >= kOverhead && data[0] == kSealedMagic[0] && data[1] == kSealedMagic[1];
}

bool PublicKeyFromHex(const std::string& hex, PublicKey& out) {
  if (hex.size() != out.size() * 2) return false;
  for (size_t i = 0; i < out.size(); ++i) {
    const int high = HexValue(hex[2 * i]), low = HexValue(hex[2 * i + 1]);
    if (high < 0 || low < 0) return false;
    out[i] = uint8_t(high << 4 | low);
  }
  return true;
}

std::string PublicKeyToHex(const PublicKey& key) {
  static const char kDigits[] = "0123456789abcdef";
  std::string hex;
  for (const uint8_t byte : key) {
    hex += kDigits[byte >> 4];
    hex += kDigits[byte & 15];
  }
  return hex;
}

bool Hkdf(const uint8_t* ikm, size_t ikm_size, const uint8_t* salt, size_t salt_size, const uint8_t* info,
          size_t info_size, uint8_t* out, size_t out_size) {
  if (out_size > 255 * 32) return false;
  static const uint8_t kZeroSalt[32] = {};
  uint8_t prk[32];
  if (!sos::crypto::HmacSha256(salt_size ? salt : kZeroSalt, salt_size ? salt_size : sizeof(kZeroSalt), ikm, ikm_size,
                               prk)) {
    return false;
  }
  std::vector<uint8_t> block;
  uint8_t t[32];
  size_t t_size = 0, done = 0;
  for (uint8_t counter = 1; done < out_size; ++counter) {
    block.assign(t, t + t_size);
    block.insert(block.end(), info, info + info_size);
    block.push_back(counter);
    if (!sos::crypto::HmacSha256(prk, sizeof(prk), block.data(), block.size(), t)) return false;
    t_size = sizeof(t);
    const size_t take = std::min(sizeof(t), out_size - done);
    std::memcpy(out + done, t, take);
    done += take;
  }
  std::memset(prk, 0, sizeof(prk));
  std::memset(t, 0, sizeof(t));
  return true;
}

bool Channel::Begin(Role role, const Binding& binding, std::shared_ptr<sos::crypto::X25519Key> own) {
  std::lock_guard lock(mutex_);
  active_ = have_peer_ = ready_ = confirmed_ = false;
  send_key_.reset();
  receive_key_.reset();
  retired_count_ = retired_next_ = 0;
  send_seq_ = highest_ = 0;
  stats_ = {};
  if (!own || binding.room.empty() || binding.host_player.empty() || binding.guest_player.empty()) return false;
  if (!own->Agree(*reinterpret_cast<const uint8_t(*)[32]>(binding.peer_public.data()),
                  *reinterpret_cast<uint8_t(*)[32]>(shared_.data()))) {
    return false;
  }
  context_.assign(binding.room.begin(), binding.room.end());
  context_.push_back(0);
  context_.insert(context_.end(), binding.host_player.begin(), binding.host_player.end());
  context_.push_back(0);
  context_.insert(context_.end(), binding.guest_player.begin(), binding.guest_player.end());
  context_.push_back(0);
  for (int i = 0; i < 4; ++i) context_.push_back(uint8_t(binding.build >> (8 * i)));
  const uint8_t* host_key = role == Role::kHost ? own->public_key() : binding.peer_public.data();
  const uint8_t* guest_key = role == Role::kHost ? binding.peer_public.data() : own->public_key();
  context_.insert(context_.end(), host_key, host_key + 32);
  context_.insert(context_.end(), guest_key, guest_key + 32);
  if (!Hkdf(shared_.data(), shared_.size(), reinterpret_cast<const uint8_t*>(kHelloLabel), sizeof(kHelloLabel) - 1,
            context_.data(), context_.size(), hello_key_.data(), hello_key_.size()) ||
      !sos::online::RandomBytes(own_nonce_.data(), own_nonce_.size())) {
    shared_.fill(0);
    return false;
  }
  role_ = role;
  active_ = true;
  return true;
}

void Channel::End() {
  std::lock_guard lock(mutex_);
  active_ = have_peer_ = ready_ = confirmed_ = false;
  send_key_.reset();
  receive_key_.reset();
  shared_.fill(0);
  hello_key_.fill(0);
  context_.clear();
  retired_count_ = retired_next_ = 0;
}

bool Channel::active() const {
  std::lock_guard lock(mutex_);
  return active_;
}

bool Channel::ready() const {
  std::lock_guard lock(mutex_);
  return ready_;
}

bool Channel::confirmed() const {
  std::lock_guard lock(mutex_);
  return confirmed_;
}

ChannelStats Channel::stats() const {
  std::lock_guard lock(mutex_);
  return stats_;
}

std::vector<uint8_t> Channel::Hello() const {
  std::lock_guard lock(mutex_);
  if (!active_) return {};
  std::vector<uint8_t> hello(kHelloBytes);
  hello[0] = kHelloMagic[0];
  hello[1] = kHelloMagic[1];
  hello[2] = kVersion;
  hello[3] = uint8_t(role_);
  std::memcpy(hello.data() + 4, own_nonce_.data(), kNonceBytes);
  uint8_t mac[32];
  if (!sos::crypto::HmacSha256(hello_key_.data(), hello_key_.size(), hello.data(), 4 + kNonceBytes, mac)) return {};
  std::memcpy(hello.data() + 4 + kNonceBytes, mac, 32);
  return hello;
}

HelloResult Channel::OnHello(const uint8_t* data, size_t size) {
  if (!IsHello(data, size)) return HelloResult::kNotHello;
  std::lock_guard lock(mutex_);
  uint8_t mac[32];
  if (!active_ || data[2] != kVersion || data[3] != uint8_t(Other(role_)) ||
      !sos::crypto::HmacSha256(hello_key_.data(), hello_key_.size(), data, 4 + kNonceBytes, mac) ||
      !SameBytes(mac, data + 4 + kNonceBytes, 32)) {
    ++stats_.hellos_rejected;
    return HelloResult::kRejected;
  }
  const uint8_t* nonce = data + 4;
  if (have_peer_ && SameBytes(nonce, peer_nonce_.data(), kNonceBytes)) return HelloResult::kSame;
  // A nonce this channel already replaced is an old hello played back: the peer never goes back to it.
  for (size_t i = 0; i < retired_count_; ++i) {
    if (SameBytes(nonce, retired_[i].data(), kNonceBytes)) {
      ++stats_.hellos_rejected;
      return HelloResult::kRejected;
    }
  }
  if (have_peer_) {
    retired_[retired_next_++ % kRetired] = peer_nonce_;
    retired_count_ = std::min(retired_count_ + 1, kRetired);
  }
  Derive(nonce);
  return ready_ ? HelloResult::kKeyed : HelloResult::kRejected;
}

void Channel::Derive(const uint8_t* peer_nonce) {
  ready_ = confirmed_ = false;
  send_key_.reset();
  receive_key_.reset();
  std::memcpy(peer_nonce_.data(), peer_nonce, kNonceBytes);
  have_peer_ = true;
  const uint8_t* host_nonce = role_ == Role::kHost ? own_nonce_.data() : peer_nonce_.data();
  const uint8_t* guest_nonce = role_ == Role::kHost ? peer_nonce_.data() : own_nonce_.data();
  std::vector<uint8_t> info(kKeysLabel, kKeysLabel + sizeof(kKeysLabel) - 1);
  info.insert(info.end(), host_nonce, host_nonce + kNonceBytes);
  info.insert(info.end(), guest_nonce, guest_nonce + kNonceBytes);
  info.insert(info.end(), context_.begin(), context_.end());
  uint8_t keys[64];
  const bool ok = Hkdf(shared_.data(), shared_.size(), nullptr, 0, info.data(), info.size(), keys, sizeof(keys));
  if (!ok) return;
  uint8_t host_to_guest[32], guest_to_host[32];
  std::memcpy(host_to_guest, keys, 32);
  std::memcpy(guest_to_host, keys + 32, 32);
  std::memset(keys, 0, sizeof(keys));
  send_key_ = std::make_unique<sos::crypto::AeadKey>();
  receive_key_ = std::make_unique<sos::crypto::AeadKey>();
  const bool keyed = role_ == Role::kHost
                         ? send_key_->Init(host_to_guest) && receive_key_->Init(guest_to_host)
                         : send_key_->Init(guest_to_host) && receive_key_->Init(host_to_guest);
  std::memset(host_to_guest, 0, sizeof(host_to_guest));
  std::memset(guest_to_host, 0, sizeof(guest_to_host));
  if (!keyed) {
    send_key_.reset();
    receive_key_.reset();
    return;
  }
  highest_ = 0;
  window_.fill(0);
  ready_ = true;
}

bool Channel::Seal(const uint8_t* plain, size_t size, std::vector<uint8_t>& out) {
  out.resize(kMaxSealed);
  out.resize(Seal(plain, size, out.data()));
  return !out.empty();
}

size_t Channel::Seal(const uint8_t* plain, size_t size, uint8_t* sealed) {
  std::lock_guard lock(mutex_);
  if (!ready_ || size > kMaxPlain) return 0;
  const uint64_t seq = ++send_seq_;
  sealed[0] = kSealedMagic[0];
  sealed[1] = kSealedMagic[1];
  PutU64(sealed + 2, seq);
  uint8_t nonce[12];
  Nonce(role_, seq, nonce);
  if (!send_key_->Seal(nonce, sealed, kSealedHeader, plain, size, sealed + kSealedHeader)) return 0;
  ++stats_.sealed;
  return size + kOverhead;
}

size_t Channel::Open(const uint8_t* sealed, size_t size, uint8_t* plain) {
  std::lock_guard lock(mutex_);
  if (!IsSealed(sealed, size) || size > kMaxSealed || !ready_) {
    ++stats_.rejected;
    if (!confirmed_) ++stats_.early;
    return 0;
  }
  const uint64_t seq = GetU64(sealed + 2);
  if (seq == 0 || (seq <= highest_ && highest_ - seq >= kReplayWindow)) {
    ++stats_.replayed;
    return 0;
  }
  if (seq <= highest_ && (window_[(seq % kReplayWindow) / 64] >> (seq % 64)) & 1u) {
    ++stats_.replayed;
    return 0;
  }
  uint8_t nonce[12];
  Nonce(Other(role_), seq, nonce);
  const size_t plain_size = size - kOverhead;
  if (!receive_key_->Open(nonce, sealed, kSealedHeader, sealed + kSealedHeader, size - kSealedHeader, plain)) {
    ++stats_.rejected;
    if (!confirmed_) ++stats_.early;
    return 0;
  }
  Accept(seq);
  confirmed_ = true;
  ++stats_.opened;
  return plain_size;
}

// Marks an authenticated sequence number; the window slides forward with the highest one.
bool Channel::Accept(uint64_t seq) {
  if (seq > highest_) {
    const uint64_t shift = seq - highest_;
    if (shift >= kReplayWindow) {
      window_.fill(0);
    } else {
      for (uint64_t s = highest_ + 1; s <= seq; ++s) window_[(s % kReplayWindow) / 64] &= ~(uint64_t(1) << (s % 64));
    }
    highest_ = seq;
  }
  window_[(seq % kReplayWindow) / 64] |= uint64_t(1) << (seq % 64);
  return true;
}

}  // namespace sos::peer
