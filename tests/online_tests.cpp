#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "online/identity.h"
#include "online/pit_sync.h"
#include "online/protocol.h"
#include "dcp_title.h"
#include "sos_instance.h"

namespace pit = sos::online::pit;

static int checks = 0;
static void Check(bool value, const char* what) {
    ++checks;
    if (!value) {
        std::fprintf(stderr, "FAIL %s\n", what);
        std::exit(1);
    }
}

static pit::InputPacket Input(uint32_t seq) {
    pit::InputPacket input;
    input.session = 7;
    input.seq = seq;
    input.tick = 9000;
    input.seat = 1;
    input.pad.buttons = 0x4010;
    input.pad.left_x = 10;
    input.pad.left_y = 250;
    input.pad.right_x = 128;
    input.pad.right_y = 1;
    input.pad.l2 = 44;
    input.pad.r2 = 200;
    return input;
}

static void TestInputRoundTrip() {
    const pit::InputPacket input = Input(12);
    const std::vector<uint8_t> bytes = pit::EncodeInput(input);
    pit::DecodeError error = pit::DecodeError::kBadLength;
    const auto decoded = pit::DecodeInput(bytes.data(), bytes.size(), &error);
    Check(decoded.has_value() && error == pit::DecodeError::kNone, "input round trip");
    Check(decoded->pad == input.pad && decoded->session == 7 && decoded->tick == 9000, "input fields");
    Check(bytes.size() <= pit::kMaxPacket, "input bounded");
    Check(decoded->pad.l2 == 44 && decoded->pad.r2 == 200 && decoded->pad.left_y == 250, "analog sticks and triggers survive");
}

static void TestMalformedPackets() {
    const pit::InputPacket input = Input(1);
    std::vector<uint8_t> bytes = pit::EncodeInput(input);
    pit::DecodeError error = pit::DecodeError::kNone;
    Check(!pit::DecodeInput(bytes.data(), 3, &error), "short input refused");
    Check(error == pit::DecodeError::kTruncated, "short input reason");
    bytes[0] = 'X';
    Check(!pit::DecodeInput(bytes.data(), bytes.size(), &error), "bad magic refused");
    Check(error == pit::DecodeError::kBadMagic, "bad magic reason");
    bytes[0] = pit::kMagic0;
    bytes[2] = 2;
    Check(!pit::DecodeInput(bytes.data(), bytes.size(), &error) && error == pit::DecodeError::kBadVersion,
          "the old snapshot protocol is refused");
    pit::InputPacket wrong_seat = input;
    wrong_seat.seat = 2;
    const auto away = pit::EncodeInput(wrong_seat);
    Check(!pit::DecodeInput(away.data(), away.size(), &error), "third seat refused");
    std::vector<uint8_t> padded = pit::EncodeInput(input);
    padded.push_back(0);
    Check(!pit::DecodeInput(padded.data(), padded.size(), &error), "trailing bytes refused");
    std::vector<uint8_t> huge(pit::kMaxPacket + 1, 0);
    Check(!pit::DecodeInput(huge.data(), huge.size(), &error) && error == pit::DecodeError::kOversized, "oversized refused");
    uint32_t session = 0, seq = 0, tick = 0;
    const auto host_state = pit::EncodeHostState(5, 6, 1);
    uint32_t state_session = 0, state_seq = 0, state_value = 9;
    Check(host_state.size() == pit::kHeaderBytes && pit::DecodeHostState(host_state.data(), host_state.size(), &state_session, &state_seq, &state_value) &&
              state_session == 5 && state_seq == 6 && state_value == 1,
          "host state round trip");
    Check(!pit::DecodeHostState(pit::EncodePing(5, 6, 1).data(), pit::kHeaderBytes, &state_session, &state_seq, &state_value),
          "a ping is not a host state");
    const auto bad_state = pit::EncodeHostState(5, 6, 3);
    Check(!pit::DecodeHostState(bad_state.data(), bad_state.size(), &state_session, &state_seq, &state_value), "host state range");
    Check(!pit::DecodeHostState(host_state.data(), host_state.size() - 1, &state_session, &state_seq, &state_value), "host state length");
    Check(!pit::DecodePing(host_state.data(), host_state.size(), &state_session, &state_seq, &state_value), "a host state is not a ping");
    const auto ping = pit::EncodePing(5, 6, 7);
    Check(pit::DecodePing(ping.data(), ping.size(), &session, &seq, &tick) && session == 5 && seq == 6 && tick == 7, "ping");
    Check(!pit::DecodePong(ping.data(), ping.size(), &session, &seq, &tick), "a ping is not a pong");
}

static void TestGatesAndOrdering() {
    pit::InputGate gate;
    pit::InputPacket input = Input(10);
    input.session = 5;
    Check(gate.Check(input, 1, 5) == pit::Verdict::kAccepted, "first input accepted");
    Check(gate.Check(input, 1, 5) == pit::Verdict::kOld, "replayed input refused");
    input.seq = 9;
    Check(gate.Check(input, 1, 5) == pit::Verdict::kOld, "old input refused");
    input.seq = 20000;
    Check(gate.Check(input, 1, 5) == pit::Verdict::kAbsurd, "absurd jump refused");
    input.seq = 11;
    input.seat = 2;
    Check(gate.Check(input, 1, 5) == pit::Verdict::kWrongSeat, "seat mismatch refused");
    input.seat = 0;
    Check(gate.Check(input, 0, 5) == pit::Verdict::kWrongSeat, "the host seat is never a guest");
    input.seat = 1;
    input.session = 6;
    Check(gate.Check(input, 1, 5) == pit::Verdict::kWrongSession, "cross-session refused");
}

static void TestRemotePad() {
    pit::RemotePad remote;
    Check(!remote.Current(1.0, true).connected && !remote.ready(), "nothing is registered before the guest's input arrives");
    pit::Pad pad;
    pad.buttons = 0x4000;
    pad.left_x = 20;
    pad.l2 = 99;
    remote.Accept(pad, 1.0);
    Check(remote.ready(), "the input channel is ready");
    auto view = remote.Current(1.05, true);
    Check(view.connected && view.pad == pad, "native two-player play receives the guest's whole pad");
    view = remote.Current(1.05, false);
    Check(view.connected && view.pad == pit::Pad{}, "Select Challengers and menus read a registered but neutral pad");
    view = remote.Current(1.0 + pit::kInputHoldSeconds + 0.01, true);
    Check(view.connected && view.pad == pit::Pad{}, "a silent guest releases every button but stays registered");
    remote.Reset();
    Check(!remote.Current(2.0, true).connected, "leaving unregisters the pad");
    pad.buttons = 0;
    remote.Accept(pad, 3.0);
    pad.buttons = 0x8000;
    remote.Accept(pad, 3.01);
    pad.buttons = 0;
    remote.Accept(pad, 3.02);
    Check(remote.Current(3.03, true).pad.buttons == 0, "a button release reaches the game");
}
static void TestIdentityAndCompatibility(const std::filesystem::path& dir) {
    const sos::online::Identity first = sos::online::LoadOrCreateIdentity(dir);
    const sos::online::Identity second = sos::online::LoadOrCreateIdentity(dir);
    Check(first.ok() && second.ok(), "identity created");
    Check(first.token == second.token && first.player_id == second.player_id, "identity persists");
    Check(sos::online::DerivePlayerId(first.token) == first.player_id, "friend code derivation");
    Check(sos::online::NormalizeFriendCode("abcd 2345") == sos::online::NormalizeFriendCode("ABCD-2345"),
          "friend code normalisation");
    Check(sos::online::kMaxSeats == 2, "exactly two seats");
    Check(sos::online::ImagesCompatible("CUSA57767-1.00", 1, "CUSA57767-1.00", 1), "same build compatible");
    Check(!sos::online::ImagesCompatible("CUSA57767-1.00", 1, "CUSA57767-1.01", 1), "different build incompatible");
}


static void TestInstanceTitle() {
#ifdef _WIN32
    _putenv_s("SOS_INSTANCE", "");
#else
    unsetenv("SOS_INSTANCE");
#endif
    Check(sos::InstanceSuffix().empty(), "normal launch has no instance suffix");
#ifdef _WIN32
    _putenv_s("SOS_INSTANCE", "a");
#else
    setenv("SOS_INSTANCE", "a", 1);
#endif
    Check(sos::InstanceSuffix() == " [a]", "instance suffix is appended");
#ifdef _WIN32
    _putenv_s("SOS_INSTANCE", "a b/c");
#else
    setenv("SOS_INSTANCE", "a b/c", 1);
#endif
    Check(sos::InstanceSuffix() == " [abc]", "instance suffix is sanitised");
#ifdef _WIN32
    _putenv_s("SOS_INSTANCE", "a");
#else
    setenv("SOS_INSTANCE", "a", 1);
#endif
    const std::string base = "God of War: Sons of Sparta PC" + sos::InstanceSuffix();
    const std::string title = DcpTitle::Compose({.base = base, .show_resolution = true, .width = 1920, .height = 1080,
                                                 .show_fps = true, .fps = 60.0});
    Check(title.find("[a]") != std::string::npos && title.find("1920x1080") != std::string::npos &&
              title.find("FPS: 60.00") != std::string::npos,
          "instance title keeps resolution and FPS");
#ifdef _WIN32
    _putenv_s("SOS_INSTANCE", "");
#else
    unsetenv("SOS_INSTANCE");
#endif
}

static void TestHelloEncoding() {
    sos::online::HelloFields hello;
    hello.image = "CUSA57767-1.00";
    hello.build = 1;
    hello.player = "ABCD-2345";
    hello.token = std::string(64, 'a');
    hello.name = "Alpha";
    hello.version = "0.1.2";
    hello.platform = "Windows";
    hello.lobby = true;
    const std::string text = sos::online::EncodeHello(1, hello);
    Check(text.find("sons-of-sparta-pc") != std::string::npos, "game id in hello");
    Check(text.find("\"lobby\":true") != std::string::npos, "lobby flag in hello");
    Check(text.find("\"image\":\"CUSA57767-1.00\"") != std::string::npos, "image in hello");
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    TestInputRoundTrip();
    TestMalformedPackets();
    TestGatesAndOrdering();
    TestRemotePad();
    TestIdentityAndCompatibility(argv[1]);
    TestHelloEncoding();
    TestInstanceTitle();
    std::printf("online: %d checks passed\n", checks);
    return 0;
}