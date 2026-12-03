#include <winsock2.h>
#include <windows.h>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <thread>
#include <type_traits>
#include <vector>

#include "../src/runtime_online.cpp"
#include "sos_pit_online_sites.h"

namespace {

using sos::online::RoomState;
using sos::online::SeatState;

int checks;
bool physical_second;
bool left_enabled = true, right_enabled = true;
uint64_t menu_focus;
void* left_button = &left_enabled;
void* right_button = &right_enabled;
int selected;

struct Calls {
    int host_starts = 0, host_stops = 0, guest_starts = 0, guest_stops = 0, viewer_on = 0, viewer_off = 0;
    int remote_registered = 0, remote_released = 0;
    int logins = 0;
    RuntimeStreamState host_state = RUNTIME_STREAM_CONNECTING;
    RuntimeStreamState guest_state = RUNTIME_STREAM_CONNECTING;
    RuntimePadState remote{};
    bool remote_connected = false;
    std::string failure;
    std::vector<std::vector<uint8_t>> host_packets;
} calls;

template <typename R, typename... Args>
void StubTarget(uint8_t* where, R (SOS_CHEAT_SYSV *call)(Args...)) {
    std::array<uint8_t, 12> code{0x48, 0xb8};
    std::memcpy(code.data() + 2, &call, sizeof(call));
    code[10] = 0xff;
    code[11] = 0xe0;
    std::memcpy(where, code.data(), code.size());
    FlushInstructionCache(GetCurrentProcess(), where, code.size());
}

void* SOS_CHEAT_SYSV Left(uint64_t, const void*) { return left_button; }
void* SOS_CHEAT_SYSV Right(uint64_t, const void*) { return right_button; }
bool SOS_CHEAT_SYSV Interactable(bool* button, const void*) { return *button; }
void SOS_CHEAT_SYSV SetInteractable(bool* button, bool on, const void*) { *button = on; }
int select_calls, indicator = -1;
bool select_argument = true;
void SOS_CHEAT_SYSV SelectValid(uint64_t, bool argument, const void*) {
    ++select_calls;
    select_argument = argument;
    selected = left_enabled ? 0 : 1;
    indicator = selected;
}
uint64_t SOS_CHEAT_SYSV FocusedMenu(void*, const void*) { return menu_focus; }

int fail_write_at = -1;
int writes;

void Check(bool ok, const char* condition) {
    ++checks;
    if (!ok) {
        std::printf("FAIL: %s\n", condition);
        std::exit(1);
    }
}

void SessionTests(const std::function<void(bool)>& set_menu, const std::function<void(bool)>& set_playing);

void Run(const SosPitOnlineBuild& build, const std::filesystem::path& fixture) {
    for (const auto& site : build.sites) {
        Check(site.rva == site.method.begin && site.method.end <= build.image_size &&
              site.rva + site.length <= site.method.end && site.rva % 16 + site.length <= 16,
              "the hook replaces one aligned range inside its method");
    }
    for (size_t i = 0; i < std::size(build.sites); ++i) {
        for (size_t j = i + 1; j < std::size(build.sites); ++j) {
            const auto& a = build.sites[i].method;
            const auto& b = build.sites[j].method;
            Check(a.end <= b.begin || b.end <= a.begin, "no two hooks patch the same method");
        }
    }
    std::ifstream input(fixture, std::ios::binary);
    if (!input) {
        std::printf("%s: image or metadata unavailable for executable detour fixtures\n", build.build);
        return;
    }
    const size_t stub_offset = (build.image_size + 4095u) & ~size_t(4095u);
    auto* image = static_cast<uint8_t*>(VirtualAlloc(nullptr, stub_offset + SOS_PIT_ONLINE_STUB_BYTES, MEM_RESERVE, PAGE_NOACCESS));
    Check(image != nullptr, "reserve a synthetic guest image");
    for (const auto& site : build.sites) {
        const size_t end = (site.method.end + 4095u) & ~size_t(4095u);
        uint8_t* page = image + (site.rva & ~4095u);
        Check(VirtualAlloc(page, static_cast<size_t>(image + end - page), MEM_COMMIT, PAGE_EXECUTE_READWRITE) != nullptr,
              "commit an executable fixture page");
        input.read(reinterpret_cast<char*>(image + site.rva), site.method.end - site.rva);
        Check(input.good(), "read the verified native method fixture");
    }
    for (const auto& target : build.functions) {
        auto* page = image + (target.begin & ~4095u);
        const size_t end = (target.end + 4095u) & ~size_t(4095u);
        Check(VirtualAlloc(page, static_cast<size_t>(image + end - page), MEM_COMMIT,
                           PAGE_EXECUTE_READWRITE) != nullptr, "commit a native call target");
        input.read(reinterpret_cast<char*>(image + target.begin), target.end - target.begin);
        Check(input.good(), "read the fingerprinted native call target");
    }
    uint8_t* stubs = image + stub_offset;
    Check(VirtualAlloc(stubs, SOS_PIT_ONLINE_STUB_BYTES, MEM_COMMIT, PAGE_EXECUTE_READWRITE) != nullptr,
          "commit the lifecycle stubs");
    auto unchanged = [&] {
        for (const auto& site : build.sites) {
            Check(std::memcmp(image + site.rva, site.original, site.length) == 0, "the verified entry bytes are intact");
        }
    };

    char message[160];
    auto install = [&] {
        return sos_pit_online_install(image, build.image_size, build.build, stubs, SOS_PIT_ONLINE_STUB_BYTES,
                                      message, sizeof(message));
    };
    g_enabled = false;
    Check(install() == 0, "local play leaves all native Pit methods alone");
    unchanged();
    g_enabled = true;
    auto& fingerprint_byte = image[build.sites[2].method.end - 1];
    fingerprint_byte ^= 0x80;
    Check(install() == 0, "a mismatched whole-method fingerprint prevents every write");
    unchanged();
    fingerprint_byte ^= 0x80;
    image[build.functions[PIT_FN_FOCUSED_MENU].end - 1] ^= 0x80;
    Check(install() == 0, "a changed native call target prevents every write");
    unchanged();
    image[build.functions[PIT_FN_FOCUSED_MENU].end - 1] ^= 0x80;
    writes = 0;
    fail_write_at = int(std::size(build.sites)) - 1;
    Check(install() == 0, "the installer rolls back a partial write failure of the last hook");
    unchanged();
    writes = 0;
    fail_write_at = 2;
    Check(install() == 0, "the installer rolls back a partial write failure");
    unchanged();
    fail_write_at = -1;
    Check(install() == int(std::size(build.sites)), message);

    // Execute the stolen native prologues (or relocated tail jump) with matching unwind.
    using GuestMethod = uint64_t (SOS_CHEAT_SYSV *)(uint64_t, uint64_t);
    std::array<GuestMethod, std::extent_v<decltype(build.sites)>> methods;
    for (size_t i = 0; i < methods.size(); ++i) {
        const auto& site = build.sites[i];
        Check(image[site.rva] == 0xe9, "runtime method entry jumps to the real detour");
        if (site.relative_branch) {
            int32_t displacement = 0;
            std::memcpy(&displacement, site.original + 1, sizeof(displacement));
            const size_t target = static_cast<size_t>(static_cast<int64_t>(site.rva) + site.length + displacement);
            uint8_t* page = image + (target & ~size_t(4095u));
            Check(VirtualAlloc(page, 4096, MEM_COMMIT, PAGE_EXECUTE_READWRITE) != nullptr,
                  "commit the relocated tail-jump target page");
            const std::array<uint8_t, 7> tail = {0x48, 0x89, 0xf8, 0x48, 0x31, 0xf0, 0xc3};
            std::memcpy(image + target, tail.data(), tail.size());
            FlushInstructionCache(GetCurrentProcess(), image + target, tail.size());
        } else {
            std::vector<uint8_t> tail = {0x48, 0x89, 0xf8, 0x48, 0x31, 0xf0};
            if (site.length == 6) tail.insert(tail.end(), {0x41, static_cast<uint8_t>(site.original[5] + 8u)});
            else tail.push_back(static_cast<uint8_t>(site.original[4] + 8u));
            tail.insert(tail.end(), {0x5d, 0xc3});
            std::memcpy(image + site.rva + site.length, tail.data(), tail.size());
            FlushInstructionCache(GetCurrentProcess(), image + site.rva, site.length + tail.size());
        }
        methods[i] = reinterpret_cast<GuestMethod>(image + site.rva);
    }
    const auto invoke = [&](size_t method, uint64_t owner) {
        constexpr uint64_t info = UINT64_C(0xfeed0123456789ab);
        Check(methods[method](owner, info) == (owner ^ info), "the detour preserves the guest arguments and stack");
    };
    const auto stub = [&](int id, auto call) { StubTarget(image + build.functions[id].begin, call); };
    stub(PIT_FN_LEFT_BUTTON, Left);
    stub(PIT_FN_RIGHT_BUTTON, Right);
    stub(PIT_FN_GET_INTERACTABLE, Interactable);
    stub(PIT_FN_SET_INTERACTABLE, SetInteractable);
    stub(PIT_FN_SELECT_VALID_BUTTON, SelectValid);
    stub(PIT_FN_FOCUSED_MENU, FocusedMenu);
    Check(!runtime_online_can_invite(), "no menu, no invitation shortcut");

    std::array<uint8_t, 0x200> menu{};
    const uint64_t menu_owner = reinterpret_cast<uint64_t>(menu.data());
    void* subsystem = menu.data();
    std::memcpy(menu.data() + build.menu_subsystem, &subsystem, sizeof(subsystem));
    left_enabled = right_enabled = true;
    selected = 0;
    select_calls = 0;
    indicator = -1;
    menu_focus = menu_owner;
    invoke(0, menu_owner);
    invoke(6, menu_owner);
    invoke(7, menu_owner);
    Check(methods[6](menu_owner, 0) == (menu_owner ^ 0) && methods[7](menu_owner, 0) == (menu_owner ^ 0),
          "native confirmations are untouched while no guest is seated");
    g_challengers = SOS_ONLINE_CHALLENGERS_REMOTE_PENDING;
    invoke(9, 0x100);
    Check(!left_enabled && select_calls == 0, "an authenticated remote seat disables One and waits to focus Two");
    Check(methods[6](menu_owner, 0) != menu_owner && methods[7](menu_owner, 0) != menu_owner,
          "neither native confirmation bypasses a pending remote controller");
    g_challengers = SOS_ONLINE_CHALLENGERS_REMOTE_READY;
    invoke(9, 0x100);
    invoke(9, 0x100);
    Check(selected == 1 && indicator == 1 && select_calls == 1 && !select_argument,
          "Two is chosen once through the menu's own selection step, which also updates the directional indicator");
    invoke(7, menu_owner);
    Check(methods[8](menu_owner, 0) != menu_owner && methods[8](menu_owner, 1) == (menu_owner ^ 1),
          "native mode selection accepts Two and refuses One");
    g_challengers = SOS_ONLINE_CHALLENGERS_NATIVE;
    invoke(9, 0x100);
    Check(left_enabled && selected == 0 && indicator == 0 && select_calls == 2,
          "a guest that leaves before confirmation restores One, its selection and the directional indicator");
    invoke(9, 0x100);
    Check(select_calls == 2, "the restored selection is not repeated every tick");
    selected = 0;
    g_challengers = SOS_ONLINE_CHALLENGERS_REMOTE_READY;
    left_enabled = false;
    invoke(9, 0x100);
    g_challengers = SOS_ONLINE_CHALLENGERS_NATIVE;
    invoke(1, menu_owner);
    Check(!left_enabled, "a One button that was disabled natively stays disabled");
    left_enabled = true;
    invoke(0, 0x100);
    bool visible = false;
    std::thread renderer([&] { visible = runtime_online_can_invite(); });
    renderer.join();
    Check(visible, "the native Select Challengers callback reaches the renderer before a friend or session");
    physical_second = true;
    Check(!runtime_online_can_invite(), "a physical second controller reserves native local co-op");
    physical_second = false;
    invoke(0, 0x200);
    invoke(1, 0x100);
    Check(runtime_online_can_invite(), "an old menu cannot close the active menu");
    invoke(2, 0x999);
    Check(runtime_online_can_invite(), "an unrelated menu OnDisable cannot close the active menu");
    invoke(2, 0x200);
    Check(!runtime_online_can_invite() && sos_pit_online_state() == SOS_PIT_INACTIVE,
          "active menu OnDisable clears the invitation shortcut");
    invoke(0, 0x300);
    Check(runtime_online_can_invite(), "reopening the native menu restores the shortcut");
    invoke(1, 0x300);
    Check(!runtime_online_can_invite(), "native menu close hides the shortcut");
    invoke(3, 0x400);
    Check(sos_pit_online_state() == SOS_PIT_PLAYING && !runtime_online_can_invite(),
          "native combat hides the shortcut");
    invoke(4, 0x999);
    Check(sos_pit_online_state() == SOS_PIT_PLAYING, "an unrelated object cannot end active combat");
    invoke(4, 0x400);
    Check(sos_pit_online_state() == SOS_PIT_INACTIVE && !runtime_online_can_invite(),
          "ending combat does not invent a menu");
    invoke(3, 0x500);
    Check(sos_pit_online_state() == SOS_PIT_PLAYING, "starting another challenge enters Pit combat");
    invoke(5, 0x999);
    Check(sos_pit_online_state() == SOS_PIT_PLAYING, "an unrelated OnDisable cannot tear down active combat");
    invoke(5, 0x500);
    Check(sos_pit_online_state() == SOS_PIT_INACTIVE && !runtime_online_can_invite(),
          "native Pit OnDisable tears down active combat through the relocated tail jump");
    invoke(0, 0x100);
    Check(runtime_online_can_invite(), "reopening the native menu after teardown restores the shortcut");
    invoke(1, 0x100);
    SessionTests([&](bool open) { invoke(open ? 0 : 1, 0x77); },
                 [&](bool playing) { invoke(playing ? 3 : 4, 0x88); });
    Check(VirtualFree(image, 0, MEM_RELEASE) != 0, "release the test fixture pages");
    std::printf("%s: real detour, rollback, Win64-to-SysV call, selection and lifecycle verified\n", build.build);
}

// ---- Session ----------------------------------------------------------------------------------------------------------

sos::online::Snapshot Seated(int seat, bool guest_present = true, RoomState state = RoomState::kOpen) {
    sos::online::Snapshot snapshot;
    snapshot.seat = seat;
    snapshot.paths_ready = true;
    sos::online::RoomView room;
    room.room = "room-A";
    room.capacity = 2;
    room.players = guest_present ? 2 : 1;
    room.state = state;
    room.seats.resize(2);
    room.seats[0].seat = 0;
    room.seats[0].state = SeatState::kConnected;
    room.seats[0].name = "Host";
    room.seats[1].seat = 1;
    room.seats[1].state = guest_present ? SeatState::kConnected : SeatState::kEmpty;
    room.seats[1].name = "Guest";
    snapshot.room = room;
    return snapshot;
}

std::vector<sos::online::GamePeer> Peers(int seat, bool relay) {
    sos::online::GamePeer peer;
    peer.seat = seat;
    peer.relay = relay;
    return {peer};
}

void ResetCalls() {
    ResetSync();
    calls = Calls{};
    g_input_lost = false;
    g_relay_refused = false;
    physical_second = false;
    g_inbox.clear();
}

void GuestInput(uint32_t seq, const pit::Pad& pad, double now, const sos::online::Snapshot& snapshot, int from_seat = 1) {
    pit::InputPacket packet;
    packet.session = WireSession(snapshot);
    packet.seq = seq;
    packet.tick = 1000 + seq;
    packet.seat = 1;
    packet.pad = pad;
    const auto bytes = pit::EncodeInput(packet);
    Handle(now, snapshot, from_seat, bytes.data(), bytes.size());
}

pit::Pad Pad(uint32_t buttons, uint8_t left_x = 128) {
    pit::Pad pad;
    pad.buttons = buttons;
    pad.left_x = left_x;
    pad.l2 = 70;
    return pad;
}

void SessionTests(const std::function<void(bool)>& set_menu, const std::function<void(bool)>& set_playing) {
    g_configured = true;
    g_enabled = true;
    SosOnlineChallengers challengers;

    {   // The host streams to a direct guest at once, but registers one controller only when the guest's input arrives.
        ResetCalls();
        const auto host = Seated(0);
        SyncGameplay(1.0, host, Peers(1, false));
        Check(calls.host_starts == 1 && calls.guest_starts == 0, "a direct guest starts the host's game stream immediately");
        Check(calls.remote_registered == 0 && g_challengers.load() == SOS_ONLINE_CHALLENGERS_REMOTE_PENDING,
              "no controller is registered before the guest's input channel is ready");
        SyncGameplay(1.1, host, Peers(1, false));
        Check(calls.host_starts == 1, "the stream is started once per session");
        GuestInput(1, Pad(0x4000), 1.2, host);
        SyncGameplay(1.2, host, Peers(1, false));
        Check(calls.remote_registered == 1 && calls.remote_connected, "the guest's first input registers exactly one remote controller");
        Check(calls.remote.buttons == 0, "the registered pad is neutral outside native two-player play");
        Check(g_challengers.load() == SOS_ONLINE_CHALLENGERS_REMOTE_READY || g_challengers.load() == SOS_ONLINE_CHALLENGERS_REMOTE_PENDING,
              "Select Challengers waits for the pad's native registration");
        SyncGameplay(1.3, host, Peers(1, false));
        challengers = g_challengers.load();
        Check(challengers != SOS_ONLINE_CHALLENGERS_NATIVE, "One Challenger stays disabled while the guest is seated");
        char guest_name[64] = {};
        Check(runtime_online_take_guest_ready(guest_name, sizeof(guest_name)) && std::string(guest_name) == "Guest" &&
                  !runtime_online_take_guest_ready(guest_name, sizeof(guest_name)),
              "the host is told once which authenticated guest is ready");
        const int registered = calls.remote_registered;
        SyncGameplay(1.4, host, Peers(1, false));
        Check(calls.remote_registered == registered, "the controller is registered once, not every frame");
    }
    {   // The guest learns from the host's own state messages whether to wait.
        ResetCalls();
        const auto guest = Seated(1);
        const uint32_t session = WireSession(guest);
        SetGuestPhase(SOS_ONLINE_GUEST_VIEWING, 0);
        Check(runtime_online_host_state() == -1 && !runtime_online_guest_waiting(), "the host's state is unknown before its first message");
        const auto state = [&](uint32_t seq, uint32_t value, int from_seat = 0, uint32_t wire = 0) {
            const auto bytes = pit::EncodeHostState(wire ? wire : session, seq, value);
            Handle(2.0, guest, from_seat, bytes.data(), bytes.size());
        };
        state(1, 1);
        Check(runtime_online_host_state() == 1 && runtime_online_guest_waiting(), "a host choosing challengers makes the guest wait");
        state(1, 2);
        Check(runtime_online_host_state() == 1, "a repeated or older state message is ignored");
        state(2, 1, 1);
        state(3, 2, 0, session ^ 0x10u);
        Check(runtime_online_host_state() == 1, "a state message from the guest's own seat or another session is ignored");
        state(4, 2);
        Check(runtime_online_host_state() == 2 && !runtime_online_guest_waiting(), "the host starting the challenge ends the wait");
        const auto encoded = pit::EncodeHostState(session, 5, 3);
        uint32_t decoded_session = 0, decoded_seq = 0, decoded_state = 0;
        Check(!pit::DecodeHostState(encoded.data(), encoded.size(), &decoded_session, &decoded_seq, &decoded_state),
              "an out-of-range host state is refused");
        const auto host_view = Seated(0);
        Handle(2.0, host_view, 1, pit::EncodeHostState(WireSession(host_view), 9, 1).data(), pit::kHeaderBytes);
        Check(runtime_online_host_state() == 2, "a host never takes a state message");
        SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
        ResetSync();
        Check(runtime_online_host_state() == -1, "the host's state does not outlive the session");
    }
    {   // What a guest is told when the host's game goes away.
        unsigned id = 0;
        char name[64] = {};
        g_departure = {};
        g_guest_seated = false;
        auto closed = Seated(1);
        TrackHostDeparture(closed);
        closed.room.reset();
        closed.seat = -1;
        closed.closed_reason = "host_left";
        TrackHostDeparture(closed);
        Check(runtime_online_departure(name, sizeof(name), &id) == SOS_ONLINE_DEPARTURE_LEFT && std::string(name) == "Host" && id != 0,
              "a host that left is recorded with its name once the room is gone");
        TrackHostDeparture(closed);
        Check(runtime_online_departure(name, sizeof(name), &id) == SOS_ONLINE_DEPARTURE_LEFT,
              "the record survives stream teardown and later pumps until acknowledged");
        const unsigned first = id;
        runtime_online_acknowledge_departure(first + 1);
        Check(runtime_online_departure(nullptr, 0, &id) == SOS_ONLINE_DEPARTURE_LEFT, "acknowledging another record changes nothing");
        runtime_online_acknowledge_departure(first);
        Check(runtime_online_departure(nullptr, 0, &id) == SOS_ONLINE_DEPARTURE_NONE, "acknowledging clears the record");

        const std::pair<const char*, SosOnlineDeparture> reasons[] = {{"disconnect", SOS_ONLINE_DEPARTURE_LOST},
                                                                       {"no_path", SOS_ONLINE_DEPARTURE_LOST},
                                                                       {"expired", SOS_ONLINE_DEPARTURE_ENDED},
                                                                       {"cancelled", SOS_ONLINE_DEPARTURE_LEFT}};
        for (const auto& [reason, expected] : reasons) {
            auto room = Seated(1);
            TrackHostDeparture(room);
            room.room.reset();
            room.closed_reason = reason;
            TrackHostDeparture(room);
            Check(runtime_online_departure(nullptr, 0, &id) == expected, "each reason is reported as what was actually established");
            runtime_online_acknowledge_departure(id);
        }

        auto own = Seated(1);
        TrackHostDeparture(own);
        runtime_online_leave_session();
        own.room.reset();
        own.closed_reason = "host_left";
        TrackHostDeparture(own);
        Check(runtime_online_departure(nullptr, 0, &id) == SOS_ONLINE_DEPARTURE_NONE, "leaving on purpose never reports the host leaving");

        auto quiet = Seated(1);
        TrackHostDeparture(quiet);
        quiet.room.reset();
        quiet.closed_reason.clear();
        TrackHostDeparture(quiet);
        Check(runtime_online_departure(nullptr, 0, &id) == SOS_ONLINE_DEPARTURE_NONE, "a room with no reason reports nothing");

        auto hosting = Seated(0);
        TrackHostDeparture(hosting);
        hosting.room.reset();
        hosting.closed_reason = "disconnect";
        TrackHostDeparture(hosting);
        Check(runtime_online_departure(nullptr, 0, &id) == SOS_ONLINE_DEPARTURE_NONE, "a host never reports its own session as a host leaving");
    }
    {   // Menus belong to the host; the guest's pad reaches the game only in native two-player play.
        ResetCalls();
        const auto host = Seated(0);
        SyncGameplay(1.0, host, Peers(1, false));
        GuestInput(1, Pad(0x4000 | 0x2000, 20), 1.1, host);
        set_menu(true);
        SyncGameplay(1.1, host, Peers(1, false));
        Check(calls.remote.buttons == 0 && calls.remote.left_x == 128, "the guest cannot confirm or cancel the host's Select Challengers");
        set_menu(false);
        set_playing(true);
        GuestInput(2, Pad(0x4000, 20), 1.2, host);
        SyncGameplay(1.2, host, Peers(1, false));
        Check(calls.remote.buttons == 0x4000 && calls.remote.left_x == 20 && calls.remote.l2 == 70,
              "in native two-player play the guest's buttons, stick and trigger reach Deimos");
        GuestInput(3, Pad(0, 128), 1.25, host);
        SyncGameplay(1.25, host, Peers(1, false));
        Check(calls.remote.buttons == 0 && calls.remote.left_x == 128, "a button release reaches the game");
        SyncGameplay(1.25 + pit::kInputHoldSeconds + 0.05, host, Peers(1, false));
        Check(calls.remote.buttons == 0 && calls.remote_connected, "a silent guest releases everything but stays registered");
        set_playing(false);
    }
    {   // Another seat, a replayed packet and another session never reach the pad.
        ResetCalls();
        const auto host = Seated(0);
        SyncGameplay(1.0, host, Peers(1, false));
        GuestInput(5, Pad(0x1000), 1.1, host, 0);
        Check(!g_remote_pad.ready(), "a datagram from the host's own seat is refused");
        GuestInput(5, Pad(0x1000), 1.1, host);
        Check(g_remote_pad.ready(), "the guest's seat is accepted");
        GuestInput(5, Pad(0x8000), 1.2, host);
        Check(g_remote_pad.Current(1.2, true).pad.buttons == 0x1000, "a replayed sequence number is refused");
        pit::InputPacket stranger;
        stranger.session = WireSession(host) + 2;
        stranger.seq = 9;
        stranger.tick = 5;
        stranger.seat = 1;
        stranger.pad = Pad(0x8000);
        const auto bytes = pit::EncodeInput(stranger);
        Handle(1.3, host, 1, bytes.data(), bytes.size());
        Check(g_remote_pad.Current(1.3, true).pad.buttons == 0x1000, "another session's input is refused");
        const auto guest_view = Seated(1);
        GuestInput(30, Pad(0x4000), 1.4, guest_view);
        Check(g_remote_pad.Current(1.2, true).pad.buttons == 0x1000, "a guest never takes input from anyone");
    }
    {   // The guest leaves before the host confirmed anything.
        ResetCalls();
        auto host = Seated(0);
        SyncGameplay(1.0, host, Peers(1, false));
        GuestInput(1, Pad(0), 1.1, host);
        SyncGameplay(1.1, host, Peers(1, false));
        SyncGameplay(1.2, host, Peers(1, false));
        Check(g_challengers.load() != SOS_ONLINE_CHALLENGERS_NATIVE, "One Challenger is disabled for the guest");
        host = Seated(0, false);
        SyncGameplay(1.3, host, {});
        Check(calls.remote_released == 1 && !calls.remote_connected, "the remote controller is released exactly once");
        Check(g_challengers.load() == SOS_ONLINE_CHALLENGERS_NATIVE, "One Challenger and normal selection come back");
        Check(calls.host_stops >= 1 && !g_stream_started, "the host's stream stops");
        Check(!g_remote_pad.ready() && g_input_gate.last() == 0, "pending input and sequence state are cleared");
        SyncGameplay(1.4, host, {});
        Check(calls.remote_released == 1, "a second pump does not release it again");
        Check(!runtime_online_gameplay_active(), "no stream is reported");
        SyncGameplay(2.0, Seated(0), Peers(1, false));
        Check(calls.host_starts == 2 && !g_remote_pad.ready(), "a returning guest starts clean, without stale input");
    }
    {   // The guest's seat is empty because the whole session ended.
        ResetCalls();
        auto host = Seated(0);
        SyncGameplay(1.0, host, Peers(1, false));
        GuestInput(1, Pad(0), 1.1, host);
        SyncGameplay(1.1, host, Peers(1, false));
        sos::online::Snapshot gone;
        SyncGameplay(1.2, gone, {});
        Check(calls.remote_released == 1 && g_challengers.load() == SOS_ONLINE_CHALLENGERS_NATIVE, "leaving the room restores the host");
    }
    {   // A guest that stops sending without leaving the room.
        ResetCalls();
        const auto host = Seated(0);
        SyncGameplay(1.0, host, Peers(1, false));
        GuestInput(1, Pad(0), 1.1, host);
        SyncGameplay(1.1, host, Peers(1, false));
        SyncGameplay(1.1 + pit::kInputHoldSeconds + 0.1 + kInputDeadSeconds, host, Peers(1, false));
        Check(calls.remote_released == 1 && g_challengers.load() == SOS_ONLINE_CHALLENGERS_NATIVE,
              "contact lost: the controller goes and One Challenger is restored");
        GuestInput(2, Pad(0), 40.0, host);
        SyncGameplay(40.0, host, Peers(1, false));
        Check(calls.remote_registered == 2, "when the guest comes back the controller is registered again");
    }
    {   // A relay-only guest never gets a game stream, and the Worker never sees video.
        ResetCalls();
        const auto host = Seated(0);
        SyncGameplay(1.0, host, Peers(1, true));
        Check(calls.host_starts == 0 && g_relay_refused && !g_stream_started, "a relayed path is refused for video");
        Check(std::strstr(g_notice, "direct connection") != nullptr, "the host is told why");
        SyncGameplay(1.1, host, Peers(1, true));
        Check(calls.host_starts == 0, "and it is not retried");
    }
    {   // Physical local co-op keeps native priority on the host.
        ResetCalls();
        physical_second = true;
        const auto host = Seated(0);
        SyncGameplay(1.0, host, Peers(1, false));
        Check(calls.host_starts == 0 && calls.remote_registered == 0 && g_challengers.load() == SOS_ONLINE_CHALLENGERS_NATIVE,
              "a physical second controller keeps native local co-op and starts nothing");
    }
    {   // An encoder that cannot start ends the session with a reason.
        ResetCalls();
        calls.host_state = RUNTIME_STREAM_FAILED;
        calls.failure = "no H.264 encoder in this build";
        const auto host = Seated(0);
        SyncGameplay(1.0, host, Peers(1, false));
        Check(std::strstr(g_notice, "no H.264 encoder") != nullptr, "an encoder failure is reported");
    }
    {   // The guest connects and shows the host's game as soon as the first picture decodes.
        ResetCalls();
        SetGuestPhase(SOS_ONLINE_GUEST_JOINING, 100.0);
        const auto guest = Seated(1);
        SyncGameplay(1.0, guest, Peers(0, false));
        Check(calls.guest_starts == 1 && calls.viewer_on == 1 && g_guest_phase.load() == SOS_ONLINE_GUEST_CONNECTING,
              "the guest starts receiving the host's game once the peer path is direct, without loading anything");
        Check(g_input_running, "and sends its pad on its own thread");
        SyncGuestPhase(1.1, guest);
        Check(g_guest_phase.load() == SOS_ONLINE_GUEST_CONNECTING, "the connecting modal stays until a picture exists");
        calls.guest_state = RUNTIME_STREAM_LIVE;
        SyncGuestPhase(1.2, guest);
        Check(g_guest_phase.load() == SOS_ONLINE_GUEST_VIEWING && runtime_online_viewing(), "the first picture dismisses the modal");
        SyncGameplay(1.3, guest, Peers(0, false));
        Check(calls.guest_starts == 1, "the stream is not recreated");
        SyncGameplay(1.4, Seated(1, true, RoomState::kRacing), Peers(0, false));
        Check(calls.guest_starts == 1 && calls.guest_stops == 0, "room state changes never restart the stream");
        sos::online::Snapshot gone;
        SyncGameplay(2.0, gone, {});
        Check(calls.guest_stops >= 1 && calls.viewer_off >= 1 && !g_input_running, "leaving restores the guest's local presentation");
        Check(!g_stream_started, "the stream state is clear");
        SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
    }
    {   // The guest's stream fails.
        ResetCalls();
        SetGuestPhase(SOS_ONLINE_GUEST_JOINING, 100.0);
        const auto guest = Seated(1);
        SyncGameplay(1.0, guest, Peers(0, false));
        calls.guest_state = RUNTIME_STREAM_FAILED;
        calls.failure = "the host stopped streaming";
        SyncGameplay(1.1, guest, Peers(0, false));
        Check(g_guest_phase.load() == SOS_ONLINE_GUEST_NONE && calls.guest_stops >= 1 && calls.viewer_off >= 1,
              "a failed stream ends the guest's part and restores its game");
        Check(std::strstr(g_notice, "stopped streaming") != nullptr, "the reason is shown");
    }
    {   // A guest that only has the relay does not stream either.
        ResetCalls();
        SetGuestPhase(SOS_ONLINE_GUEST_JOINING, 100.0);
        SyncGameplay(1.0, Seated(1), Peers(0, true));
        Check(calls.guest_starts == 0 && g_relay_refused, "a relayed guest receives no video");
        SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
    }
    {   // The connecting modal times out instead of staying forever.
        ResetCalls();
        SetGuestPhase(SOS_ONLINE_GUEST_CONNECTING, 5.0);
        SyncGuestPhase(6.0, Seated(1));
        Check(g_guest_phase.load() == SOS_ONLINE_GUEST_NONE, "the guest is never left behind a modal");
    }
    ResetCalls();
}

} // namespace

extern "C" SosCheatWrite __real_sos_cheat_detour_write(const SosCheatDetour* detour, int install);
extern "C" SosCheatWrite __wrap_sos_cheat_detour_write(const SosCheatDetour* detour, int install) {
    if (install && fail_write_at >= 0 && writes++ == fail_write_at) return SOS_CHEAT_WRITE_PROTECT;
    return __real_sos_cheat_detour_write(detour, install);
}

extern "C" void runtime_integrity_frame() {}
extern "C" void pit_telemetry_frame() {}
extern "C" int runtime_pad_physical_second() { return physical_second; }
extern "C" int runtime_pad_remote_ready() { return calls.remote_connected; }
extern "C" void runtime_pad_set_remote(int, const RuntimePadState* state, int connected) {
    if (connected) {
        if (!calls.remote_connected) ++calls.remote_registered;
        if (state) calls.remote = *state;
    } else if (calls.remote_connected) {
        ++calls.remote_released;
    }
    calls.remote_connected = connected != 0;
}
extern "C" void runtime_pad_set_viewer(int on) { (on ? calls.viewer_on : calls.viewer_off)++; }
extern "C" void runtime_pad_sample(int, RuntimePadState* state) { *state = RuntimePadState{}; }
extern "C" void runtime_user_login(int) { ++calls.logins; }
extern "C" int runtime_stream_host_start(uint32_t, RuntimeStreamSend, void*) { ++calls.host_starts; return 1; }
extern "C" void runtime_stream_host_stop(void) { ++calls.host_stops; }
extern "C" void runtime_stream_host_packet(const uint8_t* data, size_t size) { calls.host_packets.emplace_back(data, data + size); }
extern "C" RuntimeStreamState runtime_stream_host_state(void) { return calls.host_state; }
extern "C" int runtime_stream_guest_start(uint32_t, RuntimeStreamSend, RuntimeStreamReceive, void*) { ++calls.guest_starts; return 1; }
extern "C" void runtime_stream_guest_stop(void) { ++calls.guest_stops; }
extern "C" RuntimeStreamState runtime_stream_guest_state(void) { return calls.guest_state; }
extern "C" const char* runtime_stream_failure(void) { return calls.failure.c_str(); }

int main(int argc, char** argv) {
    Check(argc == 2, "a fixture directory is required");
    Check(__builtin_cpu_supports("avx"), "host CPU can execute the real detour instructions");
    g_configured = true;
    g_service = std::make_unique<OnlineService>(sos::online::ServiceConfig{});
    for (const auto* build : kPitOnlineBuilds) {
        Run(*build, std::filesystem::path(argv[1]) / (std::string(build->build) + ".sites"));
    }
    std::printf("Pit online native: %d checks passed\n", checks);
}
