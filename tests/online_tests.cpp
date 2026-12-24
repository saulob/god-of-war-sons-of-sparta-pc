#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "online/identity.h"
#include "online/pit_gate.h"
#include "online/pit_sync.h"
#include "online/protocol.h"
#include "online/rendezvous.h"
#include "online/run_end.h"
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
    const auto bad_state = pit::EncodeHostState(5, 6, 4);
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
    Check(!remote.Current(1.0).connected && !remote.ready(), "nothing is registered before the guest's input arrives");
    pit::Pad pad;
    pad.buttons = 0x4000;
    pad.left_x = 20;
    pad.l2 = 99;
    remote.Accept(pad, 1.0);
    Check(remote.ready(), "the input channel is ready");
    auto view = remote.Current(1.05);
    Check(view.connected && view.pad == pad, "native player 2 receives the guest's whole pad");
    view = remote.Current(1.0 + pit::kInputHoldSeconds + 0.01);
    Check(view.connected && view.pad == pit::Pad{}, "a silent guest releases every button but stays registered");
    remote.Reset();
    Check(!remote.Current(2.0).connected, "leaving unregisters the pad");
    pad.buttons = 0;
    remote.Accept(pad, 3.0);
    pad.buttons = 0x8000;
    remote.Accept(pad, 3.01);
    pad.buttons = 0;
    remote.Accept(pad, 3.02);
    Check(remote.Current(3.03).pad.buttons == 0, "a button release reaches the game");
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
}

static void TestSharedCompatibility() {
    using namespace sos::online;
    std::ifstream table(SOS_SOURCE_ROOT "/tests/fixtures/online_compatibility_cases.txt");
    int cases = 0;
    for (std::string line; std::getline(table, line);) {
        if (line.empty() || line[0] == '#' || line[0] == '\r') continue;
        std::istringstream row(line);
        std::string own_image, host_image, bar, together;
        int own = 0, host = 0;
        row >> own_image >> bar >> own >> bar >> host_image >> bar >> host >> bar >> together;
        Check(!row.fail() && own == kBuildNumber && own_image.starts_with("CUSA57767-"), "the case is this port's");
        const bool expected = together == "yes";
        Check(OnlineBuildsCompatible(own, host) == expected && OnlineBuildsCompatible(host, own) == expected, line.c_str());
        const std::string who = "\"image\":\"" + host_image + "\",\"build\":" + std::to_string(host) + "}}";
        const std::string status = "{\"ev\":\"friend.status\",\"friend\":{\"player\":\"ABCD-2345\",\"online\":true,\"state\":\"online\",\"compatible\":";
        const auto agreed = DecodeServerMessage(status + "true," + who), refused = DecodeServerMessage(status + "false," + who);
        Check(agreed && agreed->friend_view.compatible == expected && agreed->friend_view.image == host_image,
              "a friend of any supported game version is compatible, another protocol never is");
        Check(refused && !refused->friend_view.compatible, "a friend the service refuses stays incompatible");
        const auto invited = DecodeServerMessage("{\"ev\":\"invite.received\",\"invite\":{\"id\":\"1\",\"host\":\"ABCD-2345\"," + who);
        Check(invited && invited->invite && invited->invite->compatible == expected && invited->invite->image == host_image,
              "an invitation follows the same rule and keeps the host's game version");
        ++cases;
    }
    Check(cases == 8, "the shared compatibility table was read");
    const auto offline = DecodeServerMessage("{\"ev\":\"friend.status\",\"friend\":{\"player\":\"ABCD-2345\",\"online\":false}}");
    Check(offline && offline->friend_view.compatible, "an offline friend is not called incompatible");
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

static void TestPeerKeyOnTheWire() {
    const std::string key(64, 'c');
    sos::online::EndpointFields fields;
    fields.port = 4000;
    fields.key = key;
    const std::string sent = sos::online::EncodeMatchEndpoint(7, "ROOM1234", fields);
    Check(sent.find("\"key\":\"" + key + "\"") != std::string::npos, "key in endpoint");
    fields.key.clear();
    Check(sos::online::EncodeMatchEndpoint(8, "ROOM1234", fields).find("\"key\"") == std::string::npos, "no key without one");

    const std::string peer = "{\"ev\":\"match.peer\",\"room\":\"ROOM1234\",\"seat\":1,\"player\":\"GUES-0001\","
                             "\"name\":\"Guest\",\"ip\":\"203.0.113.5\",\"port\":4000,\"key\":\"" + key + "\"}";
    const auto message = sos::online::DecodeServerMessage(peer);
    Check(message && message->kind == sos::online::ServerMessage::Kind::kMatchPeer, "peer decoded");
    Check(message && message->peer.key == key && message->peer.player == "GUES-0001", "peer key and player");
    const std::string keyless = "{\"ev\":\"match.peer\",\"room\":\"ROOM1234\",\"seat\":1,\"ip\":\"203.0.113.5\",\"port\":4000}";
    const auto old = sos::online::DecodeServerMessage(keyless);
    Check(old && old->peer.key.empty(), "an old service delivers no key");
}

static void TestStreamTitle() {
    const DcpTitle::Size local{1280, 720}, stream{1920, 1080};
    Check(DcpTitle::ShownResolution(local, true, stream).width == 1920 && DcpTitle::ShownResolution(local, true, stream).height == 1080,
          "a guest shows the stream's resolution, not the local game's");
    Check(DcpTitle::ShownResolution(local, true, {}).width == 1280, "before the first picture the local resolution stays");
    Check(DcpTitle::ShownResolution(local, false, stream).height == 720, "without a stream the local resolution is shown");
    const std::string title = DcpTitle::Compose({.base = "Game", .show_resolution = true, .width = 1920, .height = 1080,
                                                 .show_fps = true, .fps = 59.5});
    Check(title == "Game | 1920x1080 | FPS: 59.50", "the title carries the stream's resolution and the new-picture rate");
}

static void TestRunEnd() {
    using Action = sos::online::RunEnd::Action;
    sos::online::RunEnd end;
    sos::online::RunEnd::Observed seen;
    seen.hosting = true;
    seen.guest_present = true;
    seen.now = 10.0;
    Check(end.Step(seen) == Action::kNone && !end.waiting(), "a session with no run ended is left alone");
    seen.run_closed = true;
    seen.closes_pending = true;
    seen.back_in_pit = false;
    Check(end.Step(seen) == Action::kNone && end.waiting(), "a closed run starts waiting for the game to return to The Pit");
    seen.run_closed = false;
    seen.now = 12.0;
    Check(end.Step(seen) == Action::kNone, "the defeat or victory presentation is not interrupted");
    seen.back_in_pit = true;
    Check(end.Step(seen) == Action::kNone, "the session never ends before the service has the run's result");
    seen.closes_pending = false;
    Check(end.Step(seen) == Action::kAnnounce && end.announcing(), "back in The Pit with the result delivered, the guest is told");
    seen.now = 12.5;
    Check(end.Step(seen) == Action::kNone && end.announcing(), "the host keeps the room while the guest is still there");
    seen.guest_present = false;
    Check(end.Step(seen) == Action::kLeave && !end.announcing() && !end.waiting(), "the host leaves once the guest has");
    Check(end.Step(seen) == Action::kNone, "the end runs exactly once");

    seen.guest_present = true;
    seen.run_closed = true;
    seen.back_in_pit = true;
    seen.now = 20.0;
    Check(end.Step(seen) == Action::kAnnounce, "the next run's end starts again from a clean state");
    seen.run_closed = false;
    seen.now = 20.0 + sos::online::kRunEndGraceSeconds + 0.1;
    Check(end.Step(seen) == Action::kLeave, "a guest that never answers cannot keep the room");

    seen.run_closed = true;
    seen.hosting = false;
    Check(end.Step(seen) == Action::kNone && !end.waiting(), "a player that does not host never ends a session");
    seen.hosting = true;
    seen.run_closed = true;
    seen.back_in_pit = false;
    end.Step(seen);
    seen.run_closed = false;
    seen.hosting = false;
    Check(end.Step(seen) == Action::kNone && !end.waiting(), "a session that disappeared while waiting is forgotten");
    seen.hosting = true;
    seen.back_in_pit = true;
    Check(end.Step(seen) == Action::kNone, "and does not end the next one");
    sos::online::RunEnd left;
    seen = {};
    seen.hosting = true;
    seen.guest_present = true;
    seen.left_pit = true;
    seen.now = 30.0;
    Check(left.Step(seen) == Action::kAnnounce, "leaving The Pit ends the session with no run and no return to it");
    seen.now = 30.0 + sos::online::kRunEndGraceSeconds + 0.1;
    Check(left.Step(seen) == Action::kLeave, "and releases the room");

    sos::online::RunEnd waiting;
    seen.now = 40.0;
    seen.left_pit = false;
    seen.run_closed = true;
    waiting.Step(seen);
    seen.run_closed = false;
    seen.left_pit = true;
    seen.closes_pending = true;
    seen.now = 41.0;
    Check(waiting.Step(seen) == Action::kNone, "a result still queued goes first");
    seen.now = 41.0 + sos::online::kRunEndGraceSeconds;
    Check(waiting.Step(seen) == Action::kAnnounce, "but cannot hold a guest outside The Pit");
    const auto after_run = sos::online::InviteGateFor(true, true, true, true, false, false, false, false, 0, true, false, 2);
    Check(!after_run.visible, "while the finished run's room is held, Invite Friend stays hidden");
    const auto released = sos::online::InviteGateFor(true, true, true, true, false, false, false, false, 0, false, false, 0);
    Check(released.visible, "once the session is released, Invite Friend is back at once for a new invitation");
    const auto state = pit::EncodeHostState(5, 6, pit::kHostSessionEnded);
    uint32_t session = 0, seq = 0, value = 0;
    Check(pit::DecodeHostState(state.data(), state.size(), &session, &seq, &value) && value == pit::kHostSessionEnded,
          "the end of the session travels as a host state");
}

struct Wire final : sos::online::Transport {
    std::vector<std::pair<sos::online::Endpoint, std::vector<uint8_t>>> sent;
    bool Send(const sos::online::Endpoint& to, const uint8_t* data, size_t size) override {
        sent.emplace_back(to, std::vector<uint8_t>(data, data + size));
        return true;
    }
    size_t Receive(uint8_t*, size_t, sos::online::Endpoint&) override { return 0; }
    // What was sent to `at` reaches `side`, which sees it come from `from`.
    void Deliver(const sos::online::Endpoint& at, const sos::online::Endpoint& from, sos::online::Rendezvous& side, Wire& reply) {
        const auto packets = std::move(sent);
        sent.clear();
        for (const auto& [to, data] : packets) {
            if (to == at) side.Take(from, data.data(), data.size(), reply);
        }
    }
};

// A guest whose address the network rewrites punches before the host starts: it is answered and stops, and the host must
// still reach it where it was heard.
static void TestPeerPunchesFirst() {
    using namespace sos::online;
    const Endpoint host_at{0x0a000001, 7201}, guest_told{0x0a000002, 7201}, guest_seen{0x0a000003, 40000};
    Rendezvous host, guest;
    Wire from_host, from_guest;
    host.BeginRoom(PunchKey("room"), 0);
    guest.BeginRoom(PunchKey("room"), 1);
    guest.StartPunch(0, {{CandidateType::kLan, host_at}}, 1000, from_guest);
    from_guest.Deliver(host_at, guest_seen, host, from_host);
    from_host.Deliver(guest_seen, host_at, guest, from_guest);
    Check(guest.punch_stage(0) == Rendezvous::Stage::kDone, "the guest's punch is answered before the host starts");
    host.StartPunch(1, {{CandidateType::kLan, guest_told}}, 1200, from_host);
    from_host.Deliver(guest_seen, host_at, guest, from_guest);
    from_guest.Deliver(host_at, guest_seen, host, from_host);
    Check(host.punch_stage(1) == Rendezvous::Stage::kDone && host.selected(1).endpoint == guest_seen,
          "the host reaches a guest it heard before it started");
    host.StopSeat(1);
    host.StartPunch(1, {{CandidateType::kLan, guest_told}}, 1400, from_host);
    Check(std::none_of(from_host.sent.begin(), from_host.sent.end(), [&](const auto& packet) { return packet.first == guest_seen; }),
          "a seat that emptied forgets where its player was heard");
}

// Two players with a home network and a VPN in common: each may choose another of the two paths, and must still know the
// other by the address its datagrams then come from.
static void TestPeersChooseDifferentPaths() {
    using namespace sos::online;
    const Endpoint host_lan{0x0a000001, 7201}, host_vpn{0x64000001, 7201}, guest_lan{0x0a000002, 7202}, guest_vpn{0x64000002, 7202};
    Rendezvous host, guest;
    Wire from_host, from_guest;
    host.BeginRoom(PunchKey("room"), 0);
    guest.BeginRoom(PunchKey("room"), 1);
    host.StartPunch(1, {{CandidateType::kLan, guest_lan}, {CandidateType::kLan, guest_vpn}}, 1000, from_host);
    guest.StartPunch(0, {{CandidateType::kLan, host_lan}, {CandidateType::kLan, host_vpn}}, 1000, from_guest);
    const auto host_punches = from_host.sent, guest_punches = from_guest.sent;
    from_host.sent.clear();
    from_guest.sent.clear();
    for (const auto& [to, data] : host_punches) guest.Take(to == guest_lan ? host_lan : host_vpn, data.data(), data.size(), from_guest);
    for (const auto& [to, data] : guest_punches) host.Take(to == host_lan ? guest_lan : guest_vpn, data.data(), data.size(), from_host);
    const auto host_answers = from_host.sent, guest_answers = from_guest.sent;
    for (const auto& [to, data] : guest_answers) if (to == host_lan) host.Take(guest_lan, data.data(), data.size(), from_host);
    for (const auto& [to, data] : host_answers) if (to == guest_vpn) guest.Take(host_vpn, data.data(), data.size(), from_guest);
    Check(host.selected(1).endpoint == guest_lan && guest.selected(0).endpoint == host_vpn, "each side chose another path");
    Check(host.SeatHeardAt(guest_vpn) == 1 && guest.SeatHeardAt(host_lan) == 0, "each side knows the other's datagrams on the path it did not choose");
    Check(host.SeatHeardAt({0x0a000009, 7202}) == -1, "an address that never punched is nobody's");
    host.StopSeat(1);
    Check(host.SeatHeardAt(guest_vpn) == -1, "a seat that emptied has no address left");
}

static void TestOnlyThisSessionsAddressesAreHeard() {
  using namespace sos::online;
  Rendezvous host;
  Wire from_host;
  host.BeginRoom(PunchKey("room"), 0);
  const auto punch = [&](const char* room, const Endpoint& from) {
    const std::vector<uint8_t> packet = EncodePunch({PunchKind::kPunch, 2, PunchKey(room)});
    host.Take(from, packet.data(), packet.size(), from_host);
  };
  punch("another room", {0x0a000001, 7201});
  Check(host.SeatHeardAt({0x0a000001, 7201}) == -1 && from_host.sent.empty(), "another room's punch is ignored");
  for (uint16_t port = 1; port <= 40; ++port) punch("room", {0x0a000002, port});
  Check(host.heard(1).size() == 8 && host.SeatHeardAt({0x0a000002, 9}) == -1 && from_host.sent.size() == 8,
        "a flood of addresses is bounded");
  host.Stop();
  Check(host.SeatHeardAt({0x0a000002, 1}) == -1, "a left room keeps no address");
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    TestInputRoundTrip();
    TestMalformedPackets();
    TestGatesAndOrdering();
    TestRemotePad();
    TestIdentityAndCompatibility(argv[1]);
    TestSharedCompatibility();
    TestHelloEncoding();
    TestPeerKeyOnTheWire();
    TestInstanceTitle();
    TestRunEnd();
    TestStreamTitle();
    TestPeerPunchesFirst();
    TestPeersChooseDifferentPaths();
    TestOnlyThisSessionsAddressesAreHeard();
    std::printf("online: %d checks passed\n", checks);
    return 0;
}