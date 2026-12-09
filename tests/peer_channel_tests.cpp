// The host-guest channel: primitives against their RFC vectors, then the handshake, sealing, replay window, size limits and
// session isolation that every stream, input and control datagram relies on.
#include <chrono>
#include <memory>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "peer_channel.h"

namespace {

int g_checks = 0, g_failures = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("  [fail] %s\n", what);
    }
}

std::vector<uint8_t> Hex(const char* text) {
    std::vector<uint8_t> out;
    for (size_t i = 0; text[i] && text[i + 1]; i += 2) {
        auto nibble = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
        out.push_back(uint8_t(nibble(text[i]) << 4 | nibble(text[i + 1])));
    }
    return out;
}

std::string ToHex(const uint8_t* data, size_t size) {
    static const char kDigits[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < size; ++i) {
        out += kDigits[data[i] >> 4];
        out += kDigits[data[i] & 15];
    }
    return out;
}

template <size_t N>
void Copy(const std::vector<uint8_t>& from, uint8_t (&to)[N]) {
    std::memcpy(to, from.data(), N);
}

void TestPrimitives() {
    uint8_t alice_private[32], bob_private[32];
    Copy(Hex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a"), alice_private);
    Copy(Hex("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb"), bob_private);
    sos::crypto::X25519Key alice, bob;
    Check(alice.SetPrivate(alice_private) && bob.SetPrivate(bob_private), "X25519 keys load");
    const std::string alice_public = ToHex(alice.public_key(), 32);
    const std::string bob_public = ToHex(bob.public_key(), 32);
    Check(alice_public == "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a", "RFC 7748 public key A");
    Check(bob_public == "de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f", "RFC 7748 public key B");
    uint8_t ab[32] = {}, ba[32] = {};
    Check(alice.Agree(bob.public_key(), ab) && bob.Agree(alice.public_key(), ba), "X25519 agreement runs");
    Check(ToHex(ab, 32) == "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742" &&
              std::memcmp(ab, ba, 32) == 0,
          "RFC 7748 shared secret");
    if (alice_public.substr(0, 4) != "8520") std::printf("  public A %s\n  secret %s\n", alice_public.c_str(), ToHex(ab, 32).c_str());
    sos::crypto::X25519Key one, two;
    uint8_t s1[32], s2[32];
    Check(one.Generate() && two.Generate() && one.Agree(two.public_key(), s1) && two.Agree(one.public_key(), s2) &&
              std::memcmp(s1, s2, 32) == 0,
          "fresh X25519 keys agree");

    const std::vector<uint8_t> ikm(22, 0x0b);
    const std::vector<uint8_t> salt = Hex("000102030405060708090a0b0c"), info = Hex("f0f1f2f3f4f5f6f7f8f9");
    uint8_t okm[42];
    Check(sos::peer::Hkdf(ikm.data(), ikm.size(), salt.data(), salt.size(), info.data(), info.size(), okm, sizeof(okm)) &&
              ToHex(okm, sizeof(okm)) ==
                  "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865",
          "RFC 5869 HKDF case 1");

    // McGrew and Viega GCM test cases 13 and 14 (AES-256, zero key and nonce).
    const uint8_t zero_key[32] = {};
    const uint8_t zero_nonce[12] = {};
    sos::crypto::AeadKey gcm;
    Check(gcm.Init(zero_key), "AES-256-GCM key loads");
    uint8_t tag_only[16];
    Check(gcm.Seal(zero_nonce, nullptr, 0, nullptr, 0, tag_only) &&
              ToHex(tag_only, 16) == "530f8afbc74536b9a963b4f1c4cb738b",
          "GCM test case 13");
    const uint8_t zeros[16] = {};
    uint8_t sealed[32], opened[16];
    Check(gcm.Seal(zero_nonce, nullptr, 0, zeros, 16, sealed) &&
              ToHex(sealed, 32) == "cea7403d4d606b6e074ec5d3baf39d18d0d1c8a799996bf0265b98b5d48ab919",
          "GCM test case 14");
    Check(gcm.Open(zero_nonce, nullptr, 0, sealed, 32, opened) && std::memcmp(opened, zeros, 16) == 0, "GCM opens its own");
    sealed[5] ^= 1;
    Check(!gcm.Open(zero_nonce, nullptr, 0, sealed, 32, opened), "GCM refuses an altered byte");
}

// Two parties as the lobby service would introduce them: each holds a private key whose public half the other was given.
struct Party {
    std::shared_ptr<sos::crypto::X25519Key> key = std::make_shared<sos::crypto::X25519Key>();
    sos::peer::PublicKey pub{};
    sos::peer::Channel channel;
    Party() {
        key->Generate();
        std::memcpy(pub.data(), key->public_key(), 32);
    }
};

sos::peer::Binding BindingFor(const Party& peer, const char* room = "0123456789abcdef", const char* guest = "BBBB-2222",
                              uint32_t build = 15) {
    sos::peer::Binding binding{room, "AAAA-1111", guest, build, peer.pub};
    return binding;
}

bool BeginPair(Party& host, Party& guest, const char* room = "0123456789abcdef") {
    return host.channel.Begin(sos::peer::Role::kHost, BindingFor(guest, room), host.key) &&
           guest.channel.Begin(sos::peer::Role::kGuest, BindingFor(host, room), guest.key);
}

bool Handshake(sos::peer::Channel& host, sos::peer::Channel& guest) {
    const auto from_guest = guest.Hello();
    const auto from_host = host.Hello();
    return host.OnHello(from_guest.data(), from_guest.size()) == sos::peer::HelloResult::kKeyed &&
           guest.OnHello(from_host.data(), from_host.size()) == sos::peer::HelloResult::kKeyed;
}

uint64_t SequenceOf(const std::vector<uint8_t>& sealed) {
    uint64_t seq = 0;
    for (int i = 0; i < 8; ++i) seq = (seq << 8) | sealed[2 + i];
    return seq;
}

void TestHandshakeAndSealing() {
    Party host, guest;
    Check(!host.channel.Begin(sos::peer::Role::kHost, BindingFor(guest, ""), host.key), "no channel without a room");
    Check(!host.channel.Begin(sos::peer::Role::kHost, BindingFor(guest), nullptr), "no channel without a local key");
    sos::peer::Binding zero = BindingFor(guest);
    zero.peer_public.fill(0);
    Check(!host.channel.Begin(sos::peer::Role::kHost, zero, host.key), "an all-zero peer key is refused");
    Check(BeginPair(host, guest), "both sides begin");
    std::vector<uint8_t> out;
    const uint8_t plain[] = "input";
    Check(!host.channel.Seal(plain, sizeof(plain), out), "nothing is sent before the peer's hello");
    Check(Handshake(host.channel, guest.channel) && host.channel.ready() && guest.channel.ready(), "hellos key both sides");
    const auto again = guest.channel.Hello();
    Check(host.channel.OnHello(again.data(), again.size()) == sos::peer::HelloResult::kSame, "a repeated hello changes nothing");
    const auto host_hello = host.channel.Hello();
    Check(host.channel.OnHello(host_hello.data(), host_hello.size()) == sos::peer::HelloResult::kRejected,
          "a side never accepts its own hello");

    uint8_t back[sos::peer::kMaxPlain];
    Check(guest.channel.Seal(plain, sizeof(plain), out) && out.size() == sizeof(plain) + sos::peer::kOverhead, "the guest seals");
    Check(std::memcmp(out.data() + sos::peer::kSealedHeader, plain, sizeof(plain)) != 0, "the payload is not readable on the wire");
    Check(!host.channel.confirmed(), "unconfirmed until a sealed datagram opens");
    Check(host.channel.Open(out.data(), out.size(), back) == sizeof(plain) && std::memcmp(back, plain, sizeof(plain)) == 0,
          "the host opens the guest's datagram");
    Check(host.channel.confirmed(), "an opened datagram confirms the keys");
    Check(host.channel.Open(out.data(), out.size(), back) == 0 && host.channel.stats().replayed == 1, "the same datagram twice is a replay");
    Check(guest.channel.Open(out.data(), out.size(), back) == 0, "a side cannot open its own direction");

    std::vector<std::vector<uint8_t>> burst(1100);
    for (auto& datagram : burst) Check(host.channel.Seal(plain, sizeof(plain), datagram), "the host seals a burst");
    Check(guest.channel.Open(burst[10].data(), burst[10].size(), back) > 0, "a later datagram opens");
    Check(guest.channel.Open(burst[5].data(), burst[5].size(), back) > 0, "an earlier one inside the window still opens (reordering)");
    Check(guest.channel.Open(burst[1099].data(), burst[1099].size(), back) > 0, "the window slides forward");
    Check(guest.channel.Open(burst[20].data(), burst[20].size(), back) == 0, "a datagram older than the window is refused");
    Check(guest.channel.Open(burst[1099].data(), burst[1099].size(), back) == 0, "a duplicate after the slide is refused");

    std::vector<uint8_t> big(sos::peer::kMaxPlain + 1, 7);
    Check(!host.channel.Seal(big.data(), big.size(), out), "nothing larger than a datagram is sealed");
    std::vector<uint8_t> full(sos::peer::kMaxPlain, 9);
    Check(host.channel.Seal(full.data(), full.size(), out) && out.size() == sos::peer::kMaxSealed, "a full datagram fits the limit");
    Check(guest.channel.Open(out.data(), out.size(), back) == full.size(), "and opens");
    Check(host.channel.Seal(plain, sizeof(plain), out), "seal for tampering");
    std::vector<uint8_t> bad = out;
    bad[sos::peer::kSealedHeader + 1] ^= 0x40;
    Check(guest.channel.Open(bad.data(), bad.size(), back) == 0, "an altered payload is refused");
    bad = out;
    bad[4] ^= 1;
    Check(guest.channel.Open(bad.data(), bad.size(), back) == 0, "an altered sequence number is refused");
    Check(guest.channel.Open(out.data(), out.size() - 1, back) == 0, "a truncated datagram is refused");
    std::vector<uint8_t> oversized(sos::peer::kMaxSealed + 1, 0);
    oversized[0] = 'S';
    oversized[1] = 'E';
    Check(guest.channel.Open(oversized.data(), oversized.size(), back) == 0, "an oversized datagram is refused before any work");
    Check(guest.channel.Open(out.data(), out.size(), back) == sizeof(plain), "the untouched one still opens");
    const uint8_t plain_stream[] = {'D', 'C', 'S', 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    Check(!sos::peer::IsSealed(plain_stream, sizeof(plain_stream)) && guest.channel.Open(plain_stream, sizeof(plain_stream), back) == 0,
          "an unsealed datagram is never accepted");

    host.channel.End();
    Check(!host.channel.Seal(plain, sizeof(plain), out) && !host.channel.active(), "an ended channel sends nothing");
}

void TestAuthentication() {
    Party host, guest, attacker;
    BeginPair(host, guest);

    // A man in the middle who forged the whole exchange with a key of its own, in the right room and with the right names.
    sos::peer::Channel forged;
    Check(forged.Begin(sos::peer::Role::kGuest, BindingFor(host), attacker.key), "the attacker's channel begins");
    auto hello = forged.Hello();
    Check(host.channel.OnHello(hello.data(), hello.size()) == sos::peer::HelloResult::kRejected,
          "a hello from a key the service did not deliver is refused");
    Check(!host.channel.ready(), "and no key is derived");

    // The attacker holds the host's real public key but not the guest's private key.
    sos::peer::Channel half;
    Check(half.Begin(sos::peer::Role::kGuest, BindingFor(host), attacker.key), "an attacker who knows the host's public key");
    hello = half.Hello();
    Check(host.channel.OnHello(hello.data(), hello.size()) == sos::peer::HelloResult::kRejected, "still cannot complete a hello");

    // Without the private key the hello cannot be forged from a real one either.
    hello = guest.channel.Hello();
    for (size_t at : {size_t(2), size_t(3), size_t(4), size_t(19), size_t(20), size_t(51)}) {
        auto changed = hello;
        changed[at] ^= 1;
        Check(host.channel.OnHello(changed.data(), changed.size()) == sos::peer::HelloResult::kRejected, "a forged hello byte is refused");
    }
    auto swapped = host.channel.Hello();
    Check(host.channel.OnHello(swapped.data(), swapped.size()) == sos::peer::HelloResult::kRejected, "a hello of the wrong role is refused");

    // The same keys under another room, player pair or build never agree.
    const struct { const char* room; const char* guest; uint32_t build; const char* what; } others[] = {
        {"fedcba9876543210", "BBBB-2222", 15, "another room"},
        {"0123456789abcdef", "CCCC-3333", 15, "another player"},
        {"0123456789abcdef", "BBBB-2222", 14, "another build"},
    };
    for (const auto& other : others) {
        sos::peer::Channel stranger;
        stranger.Begin(sos::peer::Role::kGuest, BindingFor(host, other.room, other.guest, other.build), guest.key);
        hello = stranger.Hello();
        Check(host.channel.OnHello(hello.data(), hello.size()) == sos::peer::HelloResult::kRejected,
              (std::string("a hello bound to ") + other.what + " is refused").c_str());
    }

    Check(Handshake(host.channel, guest.channel), "the real peers still key");
    std::vector<uint8_t> out;
    uint8_t back[sos::peer::kMaxPlain];
    const uint8_t plain[] = "pad";
    Check(attacker.channel.Begin(sos::peer::Role::kHost, BindingFor(guest), attacker.key), "attacker begins as host");
    Check(host.channel.Seal(plain, sizeof(plain), out) && attacker.channel.Open(out.data(), out.size(), back) == 0,
          "a datagram of the real session never opens for an outsider");
}

void TestSessionIsolation() {
    Party host, guest;
    BeginPair(host, guest);
    Check(Handshake(host.channel, guest.channel), "first channel keyed");
    std::vector<uint8_t> old_data, out;
    const uint8_t plain[] = "pad";
    uint8_t back[sos::peer::kMaxPlain];
    Check(guest.channel.Seal(plain, sizeof(plain), old_data) && host.channel.Open(old_data.data(), old_data.size(), back) > 0,
          "first channel works");
    const auto old_hello = guest.channel.Hello();

    // The guest restarts on the same keys: a new nonce, so nothing of the old channel opens.
    Check(guest.channel.Begin(sos::peer::Role::kGuest, BindingFor(host), guest.key), "the guest begins again");
    const auto new_hello = guest.channel.Hello();
    Check(host.channel.OnHello(new_hello.data(), new_hello.size()) == sos::peer::HelloResult::kKeyed, "the host takes the new nonce");
    const auto host_hello = host.channel.Hello();
    Check(guest.channel.OnHello(host_hello.data(), host_hello.size()) == sos::peer::HelloResult::kKeyed, "the guest keys with the host");
    Check(host.channel.OnHello(old_hello.data(), old_hello.size()) == sos::peer::HelloResult::kRejected, "the old hello played back is refused");
    Check(host.channel.stats().hellos_rejected > 0, "and counted");
    Check(host.channel.Open(old_data.data(), old_data.size(), back) == 0, "a datagram of the old channel never opens");
    Check(guest.channel.Seal(plain, sizeof(plain), out) && host.channel.Open(out.data(), out.size(), back) > 0, "the new channel works");

    std::vector<uint8_t> before, after;
    host.channel.Seal(plain, sizeof(plain), before);
    // The guest restarts again: the host rekeys, and its send counter never goes back.
    guest.channel.Begin(sos::peer::Role::kGuest, BindingFor(host), guest.key);
    const auto third = guest.channel.Hello();
    Check(host.channel.OnHello(third.data(), third.size()) == sos::peer::HelloResult::kKeyed, "a second restart rekeys the host");
    host.channel.Seal(plain, sizeof(plain), after);
    Check(SequenceOf(after) > SequenceOf(before), "the host's counter keeps rising across a rekey: no nonce is ever reused");

    // Another room: the same two parties with new keys cannot open anything of this one.
    Party next_host, next_guest;
    BeginPair(next_host, next_guest, "aaaaaaaaaaaaaaaa");
    Handshake(next_host.channel, next_guest.channel);
    Check(next_host.channel.Open(out.data(), out.size(), back) == 0, "a datagram of one room never opens in another");
    Check(next_guest.channel.Open(before.data(), before.size(), back) == 0, "nor does one of the same direction");
    Check(next_host.channel.stats().rejected == 1 && next_host.channel.stats().early == 1 && next_host.channel.stats().replayed == 0,
          "a datagram left over from an earlier session is counted as refused before confirmation");

    Check(next_guest.channel.Seal(plain, sizeof(plain), out) && next_host.channel.Open(out.data(), out.size(), back) > 0,
          "the new session confirms");
    next_guest.channel.Seal(plain, sizeof(plain), out);
    out.back() ^= 1;
    Check(next_host.channel.Open(out.data(), out.size(), back) == 0 && next_host.channel.stats().rejected == 2 &&
              next_host.channel.stats().early == 1,
          "a refusal after confirmation is never counted as early");

    BeginPair(next_host, next_guest, "bbbbbbbbbbbbbbbb");
    const sos::peer::ChannelStats fresh = next_host.channel.stats();
    Check(fresh.sealed == 0 && fresh.opened == 0 && fresh.rejected == 0 && fresh.early == 0 && fresh.replayed == 0,
          "every channel counts its own datagrams");
}

void TestKeyText() {
    sos::peer::PublicKey key{};
    for (size_t i = 0; i < key.size(); ++i) key[i] = uint8_t(i * 7 + 1);
    const std::string hex = sos::peer::PublicKeyToHex(key);
    sos::peer::PublicKey back{};
    Check(hex.size() == 64 && sos::peer::PublicKeyFromHex(hex, back) && back == key, "a public key survives its text form");
    Check(!sos::peer::PublicKeyFromHex(hex.substr(1), back), "a short key is refused");
    Check(!sos::peer::PublicKeyFromHex(hex + "00", back), "a long key is refused");
    std::string upper = hex;
    upper[0] = 'G';
    Check(!sos::peer::PublicKeyFromHex(upper, back), "a non-hex key is refused");
    Check(!sos::peer::PublicKeyFromHex("", back), "an empty key is refused");
}

void TestCost() {
    Party host, guest;
    BeginPair(host, guest);
    Handshake(host.channel, guest.channel);
    std::vector<uint8_t> payload(sos::peer::kMaxPlain, 0x5a), out;
    uint8_t back[sos::peer::kMaxPlain];
    constexpr int kRuns = 20000;
    const auto start = std::chrono::steady_clock::now();
    bool ok = true;
    for (int i = 0; i < kRuns; ++i) ok = ok && host.channel.Seal(payload.data(), payload.size(), out) && guest.channel.Open(out.data(), out.size(), back) > 0;
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / kRuns;
    Check(ok, "a long run of full datagrams seals and opens");
    // 6 Mbps of video is about 640 full datagrams a second.
    Check(us < 200.0, "sealing and opening a full datagram costs far less than a frame");
    std::printf("  seal + open of a %zu-byte datagram: %.2f us (%.2f ms of CPU a second at 640 datagrams/s)\n",
                payload.size(), us, us * 640.0 / 1000.0);
}

}  // namespace

int main() {
    TestPrimitives();
    TestHandshakeAndSealing();
    TestAuthentication();
    TestSessionIsolation();
    TestKeyText();
    TestCost();
    std::printf("peer channel: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
