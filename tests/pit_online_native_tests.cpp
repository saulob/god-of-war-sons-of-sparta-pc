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
#include "online/stream_liveness.h"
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

int result_flushes = 0;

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

struct GameStub {
    std::array<uint64_t, 4> runner{0, 0, 1, 0};
    bool runner_alive = true, in_pit = false, loading = false, saving = false;
    int vfx = 0, players = 0, returns = 0, erased = 0;
    uint64_t returned_with = 0;
} game;

uint64_t SOS_CHEAT_SYSV DialogueRunner(const void*) {
    return game.runner_alive ? reinterpret_cast<uint64_t>(game.runner.data()) : 0;
}
bool SOS_CHEAT_SYSV InPit(const void*) { return game.in_pit; }
void SOS_CHEAT_SYSV DisposeVfx(const void*) { ++game.vfx; }
void SOS_CHEAT_SYSV RemovePlayers(const void*) { ++game.players; }
void SOS_CHEAT_SYSV ReturnToMenu(uint64_t runner, const void*) {
    ++game.returns;
    game.returned_with = runner;
}
bool SOS_CHEAT_SYSV Loading(const void*) { return game.loading; }
void SOS_CHEAT_SYSV EraseFader(uint64_t, const void*) { ++game.erased; }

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
void TitleEntryTests(const std::function<void()>& title_tick, const std::function<void()>& ui_tick, uint8_t* manager_slot);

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
    uint8_t* manager_slot = image + build.manager_slot;
    Check(VirtualAlloc(image + (build.manager_slot & ~4095u), 4096, MEM_COMMIT, PAGE_READWRITE) != nullptr,
          "commit the Pit manager class slot");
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
    stub(PIT_FN_DIALOGUE_INSTANCE, DialogueRunner);
    stub(PIT_FN_IS_PIT_MODE, InPit);
    stub(PIT_FN_DISPOSE_CHEST_VFX, DisposeVfx);
    stub(PIT_FN_REMOVE_PLAYERS, RemovePlayers);
    stub(PIT_FN_RETURN_TO_MAIN_MENU, ReturnToMenu);
    stub(PIT_FN_IS_LOADING_LEVEL, Loading);
    stub(PIT_FN_ERASE_FADER, EraseFader);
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
    g_pit_entrance = false;
    invoke(10, 0x600);
    Check(g_pit_entrance, "the native Pit entrance state marks the return to The Pit");
    SessionTests([&](bool open) { invoke(open ? 0 : 1, 0x77); },
                 [&](bool playing) { invoke(playing ? 3 : 4, 0x88); });
    invoke(1, 0x77);
    TitleEntryTests([&] { invoke(11, 0x99); }, [&] { invoke(9, 0x100); }, manager_slot);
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
    room.seats[0].player = "HOST-0001";
    room.seats[1].seat = 1;
    room.seats[1].state = guest_present ? SeatState::kConnected : SeatState::kEmpty;
    room.seats[1].name = "Guest";
    if (guest_present) room.seats[1].player = "GUES-0001";
    snapshot.room = room;
    return snapshot;
}

std::vector<sos::online::GamePeer> Peers(int seat, bool relay) {
    sos::online::GamePeer peer;
    peer.seat = seat;
    peer.relay = relay;
    peer.key = "09" + std::string(62, '0');
    return {peer};
}

void ResetCalls() {
    ResetSync();
    calls = Calls{};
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

// The lobby service as the exit and invite paths see it: it seats a host with its guest and answers a leave.
struct FakeLobby : sos::online::LobbyChannel {
    struct State {
        std::deque<sos::online::ChannelEvent> incoming;
        std::vector<std::string> sent;
        bool answer_leave = true;
        int seat = 0;
        size_t At(const char* op) const {
            size_t at = 0;
            while (at < sent.size() && sent[at].find(std::string("\"") + op + "\"") == std::string::npos) ++at;
            return at;
        }
        int Count(const char* op) const {
            int count = 0;
            for (const std::string& text : sent) count += text.find(std::string("\"") + op + "\"") != std::string::npos;
            return count;
        }
    };
    std::shared_ptr<State> state;
    explicit FakeLobby(std::shared_ptr<State> shared) : state(std::move(shared)) {
        state->incoming.push_back({sos::online::ChannelEvent::Kind::kOpen, {}});
    }
    bool Poll(sos::online::ChannelEvent& out) override {
        if (state->incoming.empty()) return false;
        out = state->incoming.front();
        state->incoming.pop_front();
        return true;
    }
    void Send(const std::string& text) override {
        state->sent.push_back(text);
        const size_t at = text.find("\"seq\":");
        if (at == std::string::npos) return;
        const std::string reply = "{\"re\":" + std::to_string(std::atoi(text.c_str() + at + 6)) + ",\"code\":\"ok\"";
        const auto answer = [&](const std::string& more) {
            state->incoming.push_back({sos::online::ChannelEvent::Kind::kText, reply + more + "}"});
        };
        if (text.find("\"hello\"") != std::string::npos) answer(",\"capabilities\":{\"pit_telemetry\":1}");
        if (text.find("\"room.leave\"") != std::string::npos && state->answer_leave) answer("");
        if (text.find("\"room.host\"") != std::string::npos) {
            answer(",\"seat\":" + std::to_string(state->seat) + ",\"room\":{\"room\":\"room-A\",\"capacity\":2,\"players\":2,\"state\":\"open\",\"seats\":["
                   "{\"seat\":0,\"player\":\"HOST-0001\",\"name\":\"Host\",\"state\":\"connected\"},"
                   "{\"seat\":1,\"player\":\"GUES-0001\",\"name\":\"Guest\",\"state\":\"connected\"}]}");
        }
    }
    void Close() override {}
};

std::unique_ptr<OnlineService> HostedService(const std::shared_ptr<FakeLobby::State>& lobby) {
    sos::online::ServiceConfig config;
    config.url = "ws://lobby.test";
    config.upnp = false;
    config.identity = [] {
        sos::online::Identity identity;
        identity.token = std::string(64, 'a');
        identity.player_id = "HOST-0001";
        return identity;
    };
    config.open_channel = [lobby](const std::string&) { return std::make_unique<FakeLobby>(lobby); };
    auto service = std::make_unique<OnlineService>(std::move(config));
    service->Apply({true, "Host", false, false, false});
    service->Update(1.0);
    service->Update(1.1);
    Check(service->SendInvite("GUES-0001", BaseRules()), "the host invites a friend");
    service->Update(1.2);
    Check(service->snapshot().seat == lobby->seat && service->snapshot().room.has_value(), "the player is seated");
    return service;
}

void ExitAndInviteTests() {
    auto previous = std::move(g_service);
    {   // Closing the game tells the service before the process ends, once.
        const auto lobby = std::make_shared<FakeLobby::State>();
        g_service = HostedService(lobby);
        runtime_online_leave();
        Check(lobby->Count("room.leave") == 1 && !g_service->snapshot().room, "the exit leaves the room");
        runtime_online_leave();
        Check(lobby->Count("room.leave") == 1, "a second exit path sends nothing more");
    }
    {   // A service that never answers holds the exit only for its bound.
        const auto lobby = std::make_shared<FakeLobby::State>();
        auto service = HostedService(lobby);
        lobby->answer_leave = false;
        const double before = Now();
        Check(!service->LeaveForExit(0.2), "an unanswered leave is reported");
        Check(Now() - before < 1.0 && lobby->Count("room.leave") == 1, "and the wait is bounded");
    }
    {   // After a lost guest the host leaves its room and can invite again without restarting.
        ResetCalls();
        const auto lobby = std::make_shared<FakeLobby::State>();
        g_service = HostedService(lobby);
        const auto host = g_service->snapshot();
        auto seated = Seated(0);
        seated.room = host.room;
        SyncGameplay(2.0, seated, Peers(1, false));
        GuestInput(1, Pad(0), 2.1, seated);
        SyncGameplay(2.1, seated, Peers(1, false));
        SyncGameplay(2.1 + kInputDeadSeconds + 0.1, seated, Peers(1, false));
        Check(lobby->Count("room.leave") == 1 && !g_service->snapshot().room, "the dead guest's room is closed");
        g_service->Update(11.0);
        Check(g_service->SendInvite("GUES-0001", BaseRules()), "a new invite is accepted");
        g_service->Update(11.1);
        Check(lobby->Count("room.host") == 2 && g_service->snapshot().seat == 0, "a new session is hosted");
    }
    for (const char* way : {"lost guest", "overlay", "exit"}) {
        ResetCalls();
        const auto lobby = std::make_shared<FakeLobby::State>();
        g_service = HostedService(lobby);
        auto seated = Seated(0);
        seated.room = g_service->snapshot().room;
        SyncGameplay(2.0, seated, Peers(1, false));
        GuestInput(1, Pad(0), 2.1, seated);
        runtime_online_pit_request("bind", "0123456789abcdef0123456789abcdef", nullptr);
        runtime_online_pit_request("close", "0123456789abcdef0123456789abcdef", "defeat");
        const int flushes = result_flushes;
        if (std::string(way) == "exit") runtime_online_leave();
        else if (std::string(way) == "overlay") runtime_online_leave_session();
        else SyncGameplay(2.1 + kInputDeadSeconds + 0.1, seated, Peers(1, false));
        Check(lobby->Count("pit.bind") == 1 && lobby->Count("pit.close") == 1 && lobby->Count("room.leave") == 1 &&
                  lobby->At("pit.bind") < lobby->At("pit.close") && lobby->At("pit.close") < lobby->At("room.leave"),
              "the run's close reaches the service once, before the room is left");
        Check(result_flushes == flushes + (std::string(way) == "exit" ? 1 : 0), "only an exit writes the waiting results out");
        g_run_close_queued = false;
    }
    for (const int seat : {1, 0}) {   // A seated guest gets the departure dialog alone; anyone else gets the notice.
        const auto lobby = std::make_shared<FakeLobby::State>();
        lobby->seat = seat;
        auto service = HostedService(lobby);
        service->TakeNotices();
        lobby->incoming.push_back({sos::online::ChannelEvent::Kind::kText,
                                   "{\"ev\":\"room.closed\",\"room\":\"room-A\",\"reason\":\"disconnect\"}"});
        service->Update(1.3);
        Check(!service->snapshot().room && service->snapshot().closed_reason == "disconnect" &&
                  service->TakeNotices().empty() == (seat == 1),
              "a closed room is announced once");
    }
    {   // With no session at all, an exit still writes the waiting results out.
        g_service.reset();
        const int flushes = result_flushes;
        runtime_online_leave();
        Check(result_flushes == flushes + 1, "a solo game's results are written out too");
    }
    g_service = std::move(previous);
    ResetCalls();
}

// One pump of a hosting game, as runtime_online_pump orders it.
void HostPump(double now, const sos::online::Snapshot& seated) {
    SyncGameplay(now, seated, Peers(1, false));
    SendPitRequests();
    SyncRunEnd(now);
}

sos::online::Snapshot Playing(const std::shared_ptr<FakeLobby::State>& lobby) {
    ResetCalls();
    g_run_end = {};
    g_run_close_queued = false;
    g_pit_entrance = false;
    g_service = HostedService(lobby);
    auto seated = Seated(0);
    seated.room = g_service->snapshot().room;
    HostPump(2.0, seated);
    GuestInput(1, Pad(0x4000), 2.1, seated);
    HostPump(2.1, seated);
    Check(calls.remote_connected && g_stream_started, "the guest plays as the second controller");
    return seated;
}

void PitExitTests(const std::function<void(bool)>& set_menu, const std::function<void(bool)>& set_playing) {
    auto previous = std::move(g_service);
    const std::string run = "0123456789abcdef0123456789abcdef";
    const double grace = sos::online::kRunEndGraceSeconds;

    for (const char* when : {"during a run", "before any run", "after a run, before the return"}) {
        const auto lobby = std::make_shared<FakeLobby::State>();
        const auto seated = Playing(lobby);
        const std::string way = when;
        if (way != "before any run") {
            runtime_online_pit_request("bind", run.c_str(), nullptr);
            runtime_online_pit_request("close", run.c_str(), way == "during a run" ? "quit" : "defeat");
        }
        if (way == "after a run, before the return") HostPump(2.2, seated);
        g_notice[0] = '\0';
        runtime_online_pit_exit();
        Check(!calls.remote_connected && lobby->Count("room.leave") == 0,
              "the remote controller is released before the exit goes on");
        GuestInput(2, Pad(0x4000), 2.3, seated);
        HostPump(2.3, seated);
        runtime_online_pit_exit();
        HostPump(2.4, seated);
        Check(!calls.remote_connected && g_run_end.announcing() && calls.host_stops == 0,
              "the guest controls nothing while it is told the session ends");
        g_service->TakeNotices();
        lobby->incoming.push_back({sos::online::ChannelEvent::Kind::kText,
            "{\"ev\":\"room.updated\",\"room\":{\"room\":\"room-A\",\"capacity\":2,\"players\":1,\"state\":\"open\",\"seats\":["
            "{\"seat\":0,\"player\":\"HOST-0001\",\"name\":\"Host\",\"state\":\"connected\"},"
            "{\"seat\":1,\"player\":\"\",\"name\":\"\",\"state\":\"empty\"}]}}"});
        g_service->Update(2.5);
        Check(g_service->snapshot().room && g_service->snapshot().room->seats[1].state == sos::online::SeatState::kEmpty &&
                  g_service->TakeNotices().empty(),
              "a guest leaving because it was told to is not announced as a player leaving");
        HostPump(2.3 + grace + 0.1, seated);
        Check(lobby->Count("room.leave") == 1 && !g_service->snapshot().room && std::strstr(g_notice, "The session ended"),
              "the seat is freed once");
        if (way != "before any run") {
            Check(lobby->Count("pit.close") == 1 && lobby->At("pit.bind") < lobby->At("pit.close") &&
                      lobby->At("pit.close") < lobby->At("room.leave"),
                  "the run is closed before the room is left");
        }
        SyncGameplay(10.0, g_service->snapshot(), {});
        Check(calls.host_stops >= 1 && !g_stream_started && !g_channel.active() && !g_pit_left,
              "stream and channel are released");
        g_service->Update(11.0);
        Check(g_service->SignedIn() && g_service->SendInvite("GUES-0001", BaseRules()),
              "the host stays online and invites again without restarting");
    }

    {   // A finished or abandoned run ends the session at the Pit entrance, not before.
        const auto lobby = std::make_shared<FakeLobby::State>();
        const auto seated = Playing(lobby);
        runtime_online_pit_entrance();
        HostPump(3.0, seated);
        Check(!g_run_end.announcing(), "reaching the entrance with no run ended changes nothing");
        runtime_online_pit_request("close", run.c_str(), "quit");
        HostPump(4.0, seated);
        GuestInput(2, Pad(0), 29.9, seated);
        HostPump(30.0, seated);
        Check(lobby->Count("room.leave") == 0 && g_run_end.waiting(), "an older arrival does not count");
        GuestInput(3, Pad(0), 30.1, seated);
        runtime_online_pit_entrance();
        HostPump(30.2, seated);
        Check(g_run_end.announcing() && !calls.remote_connected, "back at the entrance the guest is released");
        HostPump(30.2 + grace + 0.1, seated);
        Check(lobby->Count("room.leave") == 1, "and the session ends");
    }
    {   // Menus, rooms and combat inside The Pit never end a session.
        const auto lobby = std::make_shared<FakeLobby::State>();
        const auto seated = Playing(lobby);
        double now = 3.0;
        uint32_t seq = 10;
        for (const bool menu : {true, false, true, false}) {
            set_menu(menu);
            set_playing(!menu);
            set_playing(false);
            runtime_online_pit_entrance();
            for (int i = 0; i < 4; ++i, now += 5.0) {
                GuestInput(++seq, Pad(0), now, seated);
                HostPump(now, seated);
            }
        }
        set_menu(false);
        Check(sos_pit_online_state() == SOS_PIT_INACTIVE && lobby->Count("room.leave") == 0 && calls.remote_connected &&
                  !g_run_end.waiting() && !g_run_end.announcing(),
              "a cancelled exit and internal transitions keep the session");
    }
    {   // An invitation still being set up is cancelled with the exit.
        ResetCalls();
        const auto lobby = std::make_shared<FakeLobby::State>();
        auto service = HostedService(lobby);
        service->LeaveSession("test");
        service->Update(2.0);
        Check(service->SendInvite("GUES-0001", BaseRules()), "a second invitation starts");
        g_service = std::move(service);
        const int leaves = lobby->Count("room.leave");
        runtime_online_pit_exit();
        g_service->Update(2.1);
        Check(!g_service->snapshot().room && !g_service->snapshot().creating_session && !g_service->snapshot().hosting &&
                  lobby->Count("room.leave") == leaves + 1,
              "the room the service answers with is given back");
    }
    {   // A guest's own game leaving its Pit does not leave the host's room.
        ResetCalls();
        const auto lobby = std::make_shared<FakeLobby::State>();
        lobby->seat = 1;
        g_service = HostedService(lobby);
        runtime_online_pit_exit();
        Check(lobby->Count("room.leave") == 0 && g_service->snapshot().seat == 1 && !g_pit_left, "the guest stays");
    }
    g_service.reset();
    runtime_online_pit_exit();
    g_service = std::move(previous);
    g_run_end = {};
    ResetCalls();
}

void SessionTests(const std::function<void(bool)>& set_menu, const std::function<void(bool)>& set_playing) {
    PitExitTests(set_menu, set_playing);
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
        Check(calls.remote.buttons == 0x4000, "the registered pad carries the guest's buttons from its first input, like a second physical controller");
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
        Check(runtime_online_guest_awaiting_challenge(nullptr, 0), "a watching guest awaits the host's first challenge");
        state(1, 1);
        Check(runtime_online_host_state() == 1 && runtime_online_guest_waiting() && runtime_online_guest_awaiting_challenge(nullptr, 0),
              "a host choosing challengers makes the guest wait");
        state(1, 2);
        Check(runtime_online_host_state() == 1, "a repeated or older state message is ignored");
        state(2, 1, 1);
        state(3, 2, 0, session ^ 0x10u);
        Check(runtime_online_host_state() == 1, "a state message from the guest's own seat or another session is ignored");
        state(3, 0);
        Check(runtime_online_host_state() == 0 && runtime_online_guest_awaiting_challenge(nullptr, 0),
              "closing Select Challengers without a fight is not a started challenge");
        state(4, 2);
        Check(runtime_online_host_state() == 2 && !runtime_online_guest_waiting() && !runtime_online_guest_awaiting_challenge(nullptr, 0),
              "the host starting the challenge ends the wait");
        const auto encoded = pit::EncodeHostState(session, 5, 4);
        uint32_t decoded_session = 0, decoded_seq = 0, decoded_state = 0;
        Check(!pit::DecodeHostState(encoded.data(), encoded.size(), &decoded_session, &decoded_seq, &decoded_state),
              "an out-of-range host state is refused");
        const auto host_view = Seated(0);
        Handle(2.0, host_view, 1, pit::EncodeHostState(WireSession(host_view), 9, 1).data(), pit::kHeaderBytes);
        Check(runtime_online_host_state() == 2, "a host never takes a state message");
        state(10, 0);
        Check(!runtime_online_guest_awaiting_challenge(nullptr, 0), "the end of a challenge does not bring the wait back");
        SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
        ResetSync();
        Check(runtime_online_host_state() == -1, "the host's state does not outlive the session");
        SetGuestPhase(SOS_ONLINE_GUEST_VIEWING, 0);
        Check(runtime_online_guest_awaiting_challenge(nullptr, 0), "a new session awaits its own first challenge");
        SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
        Check(!runtime_online_guest_awaiting_challenge(nullptr, 0), "nothing is awaited without a session");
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
                                                                       {"connection_lost", SOS_ONLINE_DEPARTURE_LOST},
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
    {   // The guest's pad is native player 2 everywhere, as a second physical controller: menus and play alike.
        ResetCalls();
        const auto host = Seated(0);
        SyncGameplay(1.0, host, Peers(1, false));
        GuestInput(1, Pad(0x4000 | 0x2000, 20), 1.1, host);
        set_menu(true);
        SyncGameplay(1.1, host, Peers(1, false));
        Check(calls.remote.buttons == (0x4000 | 0x2000) && calls.remote.left_x == 20,
              "in the host's menus the guest's buttons reach player 2 unchanged");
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
        Check(g_remote_pad.Current(1.2).pad.buttons == 0x1000, "a replayed sequence number is refused");
        pit::InputPacket stranger;
        stranger.session = WireSession(host) + 2;
        stranger.seq = 9;
        stranger.tick = 5;
        stranger.seat = 1;
        stranger.pad = Pad(0x8000);
        const auto bytes = pit::EncodeInput(stranger);
        Handle(1.3, host, 1, bytes.data(), bytes.size());
        Check(g_remote_pad.Current(1.3).pad.buttons == 0x1000, "another session's input is refused");
        const auto guest_view = Seated(1);
        GuestInput(30, Pad(0x4000), 1.4, guest_view);
        Check(g_remote_pad.Current(1.2).pad.buttons == 0x1000, "a guest never takes input from anyone");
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
    {   // Only datagrams sealed by the authenticated channel reach the pad; plain, relayed and unkeyed ones never do.
        ResetCalls();
        const auto host = Seated(0);
        pit::InputPacket packet;
        packet.session = WireSession(host);
        packet.seq = 1;
        packet.tick = 1;
        packet.seat = 1;
        packet.pad = Pad(0x4000);
        const auto plain_input = pit::EncodeInput(packet);
        uint8_t out[sos::peer::kMaxPlain];
        Check(Unwrap(0, 1, false, plain_input.data(), plain_input.size(), out) == 0, "a plain input datagram is dropped with no channel");

        auto host_key = std::make_shared<sos::crypto::X25519Key>();
        auto guest_key = std::make_shared<sos::crypto::X25519Key>();
        Check(host_key->Generate() && guest_key->Generate(), "test keys are generated");
        sos::peer::Binding host_side, guest_side;
        host_side.room = guest_side.room = host.room->room;
        host_side.host_player = guest_side.host_player = "HOST-0001";
        host_side.guest_player = guest_side.guest_player = "GUES-0001";
        host_side.build = guest_side.build = uint32_t(sos::online::kBuildNumber);
        std::memcpy(host_side.peer_public.data(), guest_key->public_key(), 32);
        std::memcpy(guest_side.peer_public.data(), host_key->public_key(), 32);
        sos::peer::Channel guest_channel;
        Check(g_channel.Begin(sos::peer::Role::kHost, host_side, host_key) &&
                  guest_channel.Begin(sos::peer::Role::kGuest, guest_side, guest_key),
              "both ends of an authenticated channel start");
        std::vector<uint8_t> sealed;
        Check(!guest_channel.Seal(plain_input.data(), plain_input.size(), sealed), "nothing is sealed before the hello exchange");
        Check(Unwrap(0, 1, false, plain_input.data(), plain_input.size(), out) == 0, "a plain input datagram is dropped on a live channel");
        Check(g_channel.OnHello(guest_channel.Hello().data(), guest_channel.Hello().size()) == sos::peer::HelloResult::kKeyed &&
                  guest_channel.OnHello(g_channel.Hello().data(), g_channel.Hello().size()) == sos::peer::HelloResult::kKeyed,
              "the hellos of the two seats key the channel");
        Check(guest_channel.Seal(plain_input.data(), plain_input.size(), sealed), "the guest seals its input");
        Check(Unwrap(0, 1, true, sealed.data(), sealed.size(), out) == 0, "a relayed datagram is dropped even when sealed");
        Check(Unwrap(0, 0, false, sealed.data(), sealed.size(), out) == 0, "a datagram from the host's own seat is dropped");
        Check(Unwrap(0, 1, false, sealed.data(), sealed.size(), out) == plain_input.size(), "the guest's sealed input opens on the direct path");
        Check(Unwrap(0, 1, false, sealed.data(), sealed.size(), out) == 0, "the same sealed datagram never opens twice");
        sealed[sealed.size() / 2] ^= 1;
        Check(Unwrap(0, 1, false, sealed.data(), sealed.size(), out) == 0, "an altered datagram is dropped");
        EndChannel();
        Check(!g_remote_pad.ready() && calls.remote_registered == 0, "nothing in this block reached the controller");
    }
    {   // The service delivered no key for the guest: no authenticated path, so no stream and no remote pad.
        ResetCalls();
        auto host = Seated(0);
        auto keyless = Peers(1, false);
        keyless[0].key.clear();
        SyncGameplay(1.0, host, keyless);
        SyncGameplay(1.1, host, keyless);
        Check(!g_channel.active() && calls.host_starts == 0 && !g_stream_started, "no key from the service starts nothing");
        auto malformed = Peers(1, false);
        malformed[0].key = std::string(64, 'z');
        SyncGameplay(1.2, host, malformed);
        Check(!g_channel.active() && calls.host_starts == 0, "a malformed key starts nothing");
        SyncGameplay(1.3, host, Peers(1, false));
        Check(g_channel.active() && calls.host_starts == 1, "the delivered key starts the session");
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
    {   // A short silence keeps the session; the guest's next input carries on.
        ResetCalls();
        const auto host = Seated(0);
        SyncGameplay(1.0, host, Peers(1, false));
        GuestInput(1, Pad(0), 1.1, host);
        SyncGameplay(1.1, host, Peers(1, false));
        SyncGameplay(1.1 + kInputDeadSeconds - 0.5, host, Peers(1, false));
        GuestInput(2, Pad(0), 1.1 + kInputDeadSeconds - 0.4, host);
        SyncGameplay(1.1 + kInputDeadSeconds + 0.5, host, Peers(1, false));
        Check(calls.remote_released == 0 && calls.host_stops == 0 && g_stream_started, "a guest heard again in time stays");
        // A pump that stalled reads its queued input before judging the silence.
        GuestInput(3, Pad(0), 40.0, host);
        SyncGameplay(40.0, host, Peers(1, false));
        Check(calls.remote_released == 0 && g_stream_started, "input that arrived during a stall keeps the guest");
    }
    {   // The connection is lost for good while the service still holds the seat: the host ends the session itself.
        ResetCalls();
        const auto host = Seated(0);
        SyncGameplay(1.0, host, Peers(1, false));
        GuestInput(1, Pad(0x4000), 2.0, host);
        SyncGameplay(2.0, host, Peers(1, false));
        Check(calls.remote_connected && calls.remote.buttons == 0x4000 && g_channel.active(), "the guest is playing");
        double ended = 0;
        for (int frame = 1; frame <= 600; ++frame) {
            const double now = 2.0 + frame / 60.0;
            SyncGameplay(now, host, Peers(1, false));
            if (!ended && calls.host_stops) ended = now;
            if (ended) break;
            if (now > 2.0 + pit::kInputHoldSeconds + 0.001) {
                Check(calls.remote_connected && calls.remote.buttons == 0, "while waited for, the lost guest presses nothing");
            }
        }
        Check(ended > 2.0 + kInputDeadSeconds && ended <= 2.0 + kInputDeadSeconds + 2.0 / 60.0,
              "the session ends just past eight seconds of silence");
        Check(calls.remote_released == 1 && !calls.remote_connected && !g_remote_pad.ready() && g_input_gate.last() == 0 &&
                  !g_stream_started && !g_channel.active() && !g_gameplay_enabled &&
                  g_challengers.load() == SOS_ONLINE_CHALLENGERS_NATIVE && std::strstr(g_notice, "Lost contact with Guest") != nullptr,
              "controller, stream and channel are released, native selection is back and the host is told");
        const int stops = calls.host_stops;
        g_notice[0] = '\0';
        SyncGameplay(13.0, sos::online::Snapshot{}, {});
        SyncGameplay(30.0, sos::online::Snapshot{}, {});
        Check(calls.remote_released == 1 && calls.host_stops <= stops + 2 && !g_notice[0], "a second cleanup tells nothing again");
    }
    {   // The service marks the dropped guest as reconnecting: the same end after the same time.
        ResetCalls();
        auto host = Seated(0);
        SyncGameplay(1.0, host, Peers(1, false));
        GuestInput(1, Pad(0), 2.0, host);
        SyncGameplay(2.0, host, Peers(1, false));
        host.room->seats[1].state = SeatState::kReconnecting;
        g_notice[0] = '\0';
        SyncGameplay(2.1, host, {});
        Check(calls.remote_released == 1 && !g_stream_started && !g_notice[0], "the controller and the stream stop at once");
        SyncGameplay(2.0 + kInputDeadSeconds - 0.1, host, {});
        Check(!g_notice[0], "nothing is announced while the guest may still come back");
        SyncGameplay(2.0 + kInputDeadSeconds + 0.1, host, {});
        Check(std::strstr(g_notice, "Lost contact with Guest") != nullptr, "the held seat does not delay the notice");
        g_notice[0] = '\0';
        SyncGameplay(20.0, host, {});
        Check(!g_notice[0] && calls.remote_released == 1, "and it is said once");
    }
    {   // A guest that is never heard, with or without a path to it, is given up from the moment it takes the seat.
        const double limit = sos::online::kEstablishmentBudgetSeconds + kInputDeadSeconds;
        for (const char* how : {"streaming", "no path", "reconnecting"}) {
            ResetCalls();
            auto host = Seated(0);
            const bool streaming = std::string(how) == "streaming";
            if (std::string(how) == "no path") host.paths_ready = false;
            if (std::string(how) == "reconnecting") host.room->seats[1].state = SeatState::kReconnecting;
            g_notice[0] = '\0';
            SyncGameplay(1.0, host, Peers(1, false));
            SyncGameplay(1.0 + limit - 0.1, host, Peers(1, false));
            Check(!g_notice[0] && g_stream_started == streaming, "the guest has the whole establishment to be heard");
            SyncGameplay(1.0 + limit + 0.1, host, Peers(1, false));
            Check(std::strstr(g_notice, "Lost contact with Guest") != nullptr && !g_stream_started && !g_channel.active() &&
                      calls.remote_registered == 0,
                  "a guest never heard ends the session without ever getting a controller");
        }
    }
    {   // Any datagram of the guest is contact, not only its input.
        ResetCalls();
        const auto host = Seated(0);
        SyncGameplay(1.0, host, Peers(1, false));
        const auto ping = pit::EncodePing(WireSession(host), 1, 1);
        for (double now = 5.0; now < 60.0; now += 5.0) {
            Handle(now, host, 1, ping.data(), ping.size());
            SyncGameplay(now, host, Peers(1, false));
        }
        Check(g_stream_started && calls.remote_registered == 0, "a guest that only pings stays");
        Handle(61.0, host, 0, ping.data(), ping.size());
        g_notice[0] = '\0';
        SyncGameplay(55.0 + kInputDeadSeconds + 0.1, host, Peers(1, false));
        Check(std::strstr(g_notice, "Lost contact") != nullptr, "a datagram from another seat is not the guest's contact");
    }
    {   // A guest that left on purpose empties its seat: the service's own notice is the only one.
        ResetCalls();
        auto host = Seated(0);
        SyncGameplay(1.0, host, Peers(1, false));
        GuestInput(1, Pad(0), 2.0, host);
        SyncGameplay(2.0, host, Peers(1, false));
        g_notice[0] = '\0';
        host = Seated(0, false);
        SyncGameplay(2.1, host, {});
        SyncGameplay(30.0, host, {});
        Check(calls.remote_released == 1 && !g_stream_started && !g_channel.active() && !g_notice[0],
              "no lost-contact notice follows a voluntary leave");
    }
    {   // The host vanishes and the service only marks it as reconnecting: the guest ends its part on the same clock.
        ResetCalls();
        g_departure = {};
        auto guest = Seated(1);
        TrackHostDeparture(guest);
        SyncGameplay(1.0, guest, Peers(0, false));
        SyncGameplay(2.0, guest, Peers(0, false));
        guest.room->seats[0].state = SeatState::kReconnecting;
        SyncGameplay(2.0 + sos::online::stream::kHostSilentSeconds - 0.1, guest, {});
        Check(runtime_online_departure(nullptr, 0, nullptr) == SOS_ONLINE_DEPARTURE_NONE, "a short absence ends nothing");
        SyncGameplay(2.0 + sos::online::stream::kHostSilentSeconds + 0.1, guest, {});
        unsigned id = 0;
        Check(runtime_online_departure(nullptr, 0, &id) == SOS_ONLINE_DEPARTURE_LOST && !g_input_running && !g_stream_started &&
                  !g_channel.active() && std::strstr(g_notice, "Lost contact with Host") != nullptr,
              "the guest is released and told the host was lost");
        SyncGameplay(20.0, guest, {});
        unsigned later = 0;
        runtime_online_departure(nullptr, 0, &later);
        Check(later == id, "the loss is recorded once");
        runtime_online_acknowledge_departure(id);
        g_departure = {};
    }
    ExitAndInviteTests();
    {   // The same loss on the guest: the stream engine's own timeout, on a virtual clock, ends the whole session.
        ResetCalls();
        g_departure = {};
        SetGuestPhase(SOS_ONLINE_GUEST_JOINING, 100.0);
        const auto guest = Seated(1);
        TrackHostDeparture(guest);
        SyncGameplay(1.0, guest, Peers(0, false));
        calls.guest_state = RUNTIME_STREAM_LIVE;
        SyncGuestPhase(1.2, guest);
        Check(g_input_running && g_stream_started && g_channel.active() && calls.viewer_on == 1, "the guest is watching");
        const double heard = 2.0;
        double ended = 0;
        for (int frame = 1; frame <= 600 && !ended; ++frame) {
            const double now = heard + frame / 60.0;
            if (const char* why = sos::online::stream::GuestGiveUp(false, true, 1.0, heard, now)) {
                calls.guest_state = RUNTIME_STREAM_FAILED;
                calls.failure = why;
            }
            SyncGameplay(now, guest, Peers(0, false));
            if (calls.guest_stops) ended = now;
        }
        Check(ended > heard + 8.0 && ended <= heard + 8.0 + 2.0 / 60.0, "the guest gives up just past eight seconds of silence");
        Check(calls.guest_stops >= 1 && !g_stream_started && !g_input_running && !g_input_thread.joinable() && !g_guest_reads &&
                  calls.viewer_off >= 1 && !g_channel.active() && g_inbox.empty() && g_guest_phase.load() == SOS_ONLINE_GUEST_NONE,
              "stream, input thread, channel and viewer mode are released and the local pad is its own again");
        Check(runtime_online_departure(nullptr, 0, nullptr) == SOS_ONLINE_DEPARTURE_LOST &&
                  std::strstr(g_notice, "stopped streaming") != nullptr,
              "the guest is told the host was lost");
        SyncGameplay(ended + 0.1, sos::online::Snapshot{}, {});
        Check(calls.guest_starts == 1 && !g_stream_started && !g_gameplay_enabled, "nothing restarts after the room is left");
        g_departure = {};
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
    {   // The host ends the session after a run: the guest is told it ended normally, never that the host left.
        ResetCalls();
        g_departure = {};
        SetGuestPhase(SOS_ONLINE_GUEST_JOINING, 100.0);
        const auto guest = Seated(1);
        TrackHostDeparture(guest);
        SyncGameplay(1.0, guest, Peers(0, false));
        calls.guest_state = RUNTIME_STREAM_LIVE;
        SyncGuestPhase(1.2, guest);
        const uint32_t session = WireSession(guest);
        const auto ended = pit::EncodeHostState(session, 1, pit::kHostSessionEnded);
        Handle(1.5, guest, 0, ended.data(), ended.size());
        SyncGameplay(1.6, guest, Peers(0, false));
        unsigned id = 0;
        char name[64] = {};
        Check(runtime_online_departure(name, sizeof(name), &id) == SOS_ONLINE_DEPARTURE_ENDED && std::string(name) == "Host",
              "the guest is shown the normal end of the session with the host's name");
        Check(g_guest_phase.load() == SOS_ONLINE_GUEST_NONE && calls.guest_stops >= 1 && calls.viewer_off >= 1 && !g_input_running &&
                  !g_stream_started,
              "the stream, the input thread and the viewer mode stop and the local game is restored");
        Check(runtime_online_host_state() == -1 && !g_gameplay_enabled, "the host's state does not outlive the session");
        sos::online::Snapshot closed;
        closed.closed_reason = "host_left";
        TrackHostDeparture(closed);
        unsigned later = 0;
        Check(runtime_online_departure(nullptr, 0, &later) == SOS_ONLINE_DEPARTURE_ENDED && later == id,
              "the room closing afterwards is not reported as the host leaving");
        SyncGameplay(1.7, guest, Peers(0, false));
        Check(runtime_online_departure(nullptr, 0, &later) == SOS_ONLINE_DEPARTURE_ENDED && later == id,
              "the end is recorded once, not on every pump");
        runtime_online_acknowledge_departure(id);
        ResetCalls();
    }
    {   // The host's own game never takes the end of the session from the guest.
        ResetCalls();
        g_departure = {};
        const auto host = Seated(0);
        const auto ended = pit::EncodeHostState(WireSession(host), 1, pit::kHostSessionEnded);
        Handle(1.5, host, 1, ended.data(), ended.size());
        SyncGameplay(1.6, host, Peers(1, false));
        Check(runtime_online_departure(nullptr, 0, nullptr) == SOS_ONLINE_DEPARTURE_NONE && runtime_online_host_state() == -1,
              "a host ignores a guest's claim that the session ended");
        ResetCalls();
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

sos::online::ChannelEvent LobbyText(const std::string& text) {
    return {sos::online::ChannelEvent::Kind::kText, text};
}

void DeliverInvite(const std::shared_ptr<FakeLobby::State>& lobby, const char* id) {
    lobby->incoming.push_back(LobbyText(std::string("{\"ev\":\"invite.received\",\"invite\":{\"id\":\"") + id +
                                        "\",\"host\":\"HOST-0002\",\"host_name\":\"Other\",\"players\":1,\"capacity\":2}}"));
}

std::unique_ptr<OnlineService> SignedInService(const std::shared_ptr<FakeLobby::State>& lobby) {
    sos::online::ServiceConfig config;
    config.url = "ws://lobby.test";
    config.upnp = false;
    config.identity = [] {
        sos::online::Identity identity;
        identity.token = std::string(64, 'b');
        identity.player_id = "GUES-0001";
        return identity;
    };
    config.open_channel = [lobby](const std::string&) { return std::make_unique<FakeLobby>(lobby); };
    auto service = std::make_unique<OnlineService>(std::move(config));
    service->Apply({true, "Guest", false, false, false});
    service->Update(1.0);
    service->Update(1.1);
    Check(service->SignedIn(), "the guest is signed in");
    return service;
}

void TitleRulesTests() {
    using Action = sos::online::TitleEntry::Action;
    sos::online::TitleWatch watch;
    Check(!watch.at_title(0) && !watch.in_game(0), "a booting game is neither at its title nor in a game");
    watch.Step(1, 10.0);
    Check(watch.at_title(10.2) && !watch.in_game(10.2), "a ticking title is the title");
    watch.Step(1, 12.0);
    Check(!watch.at_title(12.0) && watch.in_game(12.0), "a title that stopped ticking was left");

    sos::online::TitleEntry entry;
    sos::online::TitleEntry::Observed booting;
    entry.Begin(0);
    booting.now = 100;
    Check(entry.Step(booting) == Action::kNone && entry.active(), "a booting game is waited for");
    sos::online::TitleEntry::Observed saving;
    saving.in_game = true;
    saving.saving = true;
    saving.now = 101;
    Check(entry.Step(saving) == Action::kNone, "no return is asked for over an open save");
    saving.now = 100 + sos::online::kTitleTimeoutSeconds + 1;
    Check(entry.Step(saving) == Action::kFailed && !entry.active(), "a game that cannot be left fails the entry");

    using std::chrono::milliseconds;
    const std::chrono::steady_clock::time_point start{std::chrono::seconds(5)};
    Check(sos::local_game::PaceWait(false, start, start).count() == 0, "an unpaced game never waits");
    Check(sos::local_game::PaceWait(true, start, start + milliseconds(40)) == milliseconds(60) &&
              sos::local_game::PaceWait(true, start, start + milliseconds(100)).count() == 0,
          "a paced game submits at most ten frames a second");
}

void TitleEntryTests(const std::function<void()>& title_tick, const std::function<void()>& ui_tick, uint8_t* manager_slot) {
    TitleRulesTests();
    auto previous = std::move(g_service);
    double now = 0;
    // One pump, with the game's own UI update and, at the title, its title tick.
    const auto pump = [&](double seconds, bool title) {
        for (double end = now + seconds; now < end; now += 0.1) {
            ui_tick();
            if (title) title_tick();
            SyncLocalGame(now);
            SyncEntry(now);
        }
    };
    const auto begin = [&](const std::shared_ptr<FakeLobby::State>& lobby, bool in_pit) {
        ResetCalls();
        game = {};
        game.in_pit = in_pit;
        now = Now();
        g_title = {};
        g_entry = {};
        g_menu_exit_at = -1.0;
        g_guest_seated = false;
        SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
        g_service = SignedInService(lobby);
        DeliverInvite(lobby, "inv-a");
        g_service->Update(1.2);
        pump(1.0, true);
        pump(1.0, false);
        Check(runtime_online_local_game_in_progress(), "a game away from its title is in progress");
        Check(runtime_online_accept_invite("inv-a") == 1, "the invitation is taken up");
        Check(g_guest_phase.load() == SOS_ONLINE_GUEST_LEAVING && lobby->Count("invite.accept") == 0 &&
                  !runtime_online_saves_held() && !sos::local_game::paced.load() && calls.guest_starts == 0,
              "the local game is left first: no room, no stream, and its saves still work");
    };

    for (const bool in_pit : {false, true}) {
        const auto lobby = std::make_shared<FakeLobby::State>();
        begin(lobby, in_pit);
        game.saving = true;
        pump(2.0, false);
        Check(game.returns == 0, "an open save is waited for");
        game.saving = false;
        game.loading = true;
        pump(2.0, false);
        Check(game.returns == 0, "a level load is waited for");
        game.loading = false;
        pump(2.0, false);
        Check(game.returns == 1 && game.returned_with == reinterpret_cast<uint64_t>(game.runner.data()),
              "the game's own return is asked for once, with its live runner");
        Check(game.vfx == (in_pit ? 1 : 0) && game.players == (in_pit ? 1 : 0), "only a Pit run releases Pit players");
        Check(lobby->Count("invite.accept") == 0, "the room is not joined before the title");
        pump(2.0, true);
        Check(lobby->Count("invite.accept") == 1 && g_guest_phase.load() == SOS_ONLINE_GUEST_JOINING &&
                  sos::local_game::paced.load() && runtime_online_saves_held() && !runtime_online_local_game_in_progress(),
              "from the settled title the room is joined with the local game paced");
        runtime_online_leave_session();
        Check(g_guest_phase.load() == SOS_ONLINE_GUEST_NONE && !sos::local_game::paced.load() &&
                  !runtime_online_saves_held() && game.returns == 1,
              "disconnecting leaves the game at its title, at full rate");
        g_service->Update(11.5);
        DeliverInvite(lobby, "inv-b");
        g_service->Update(11.6);
        pump(1.0, true);
        Check(runtime_online_accept_invite("inv-b") == 1, "a later invitation is taken up");
        pump(2.0, true);
        Check(lobby->Count("invite.accept") == 2 && game.returns == 1, "at the title nothing has to be left again");
        runtime_online_leave_session();
    }

    {   // Another invitation accepted in the game releases the one accepted on the launcher.
        const auto lobby = std::make_shared<FakeLobby::State>();
        ResetCalls();
        game = {};
        g_entry = {};
        SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
        g_service = SignedInService(lobby);
        DeliverInvite(lobby, "inv-held");
        DeliverInvite(lobby, "inv-new");
        g_service->Update(1.2);
        g_pending_invite = "inv-held";
        Check(runtime_online_accept_invite("inv-new") == 1 && g_pending_invite.empty() &&
                  lobby->Count("invite.decline") == 1,
              "only the newest accepted invitation is kept");
        runtime_online_leave_session();
    }

    for (const char* way : {"no runner", "timeout", "cancel", "invite gone"}) {
        const auto lobby = std::make_shared<FakeLobby::State>();
        begin(lobby, false);
        const std::string how = way;
        g_notice[0] = '\0';
        if (how == "no runner") {
            game.runner_alive = false;
            pump(2.0, false);
        } else if (how == "timeout") {
            pump(sos::online::kTitleTimeoutSeconds + 2.0, false);
        } else if (how == "cancel") {
            pump(0.2, false);
            runtime_online_leave_session();
            pump(2.0, false);
            Check(game.returns == 0, "a cancelled entry never leaves the local game");
        } else {
            lobby->incoming.push_back(LobbyText("{\"ev\":\"invite.ended\",\"invite\":\"inv-a\",\"reason\":\"cancelled\"}"));
            g_service->Update(2.0);
            pump(0.5, false);
        }
        Check(g_guest_phase.load() == SOS_ONLINE_GUEST_NONE && !g_entry.active() && lobby->Count("invite.accept") == 0 &&
                  !g_service->snapshot().room && calls.guest_starts == 0 && !sos::local_game::paced.load(),
              "a failed or cancelled entry holds no room and starts no stream");
        if (how == "no runner" || how == "timeout") {
            Check(game.returns == (how == "timeout" ? 1 : 0) && std::strstr(g_notice, "Could not return to the title screen"),
                  "the player is told the invitation was not accepted");
        }
    }

    {   // A Pit fade left over the title is erased once, and the title counts only after its root is gone.
        std::array<uint8_t, 0x100> klass{};
        std::array<uint8_t, 0x110> statics{};
        std::array<uint8_t, 0x20> fader{}, root{};
        const auto put = [](uint8_t* at, const void* value) { std::memcpy(at, &value, sizeof(value)); };
        klass[0xe0] = 1;
        put(klass.data() + 0xb8, statics.data());
        put(statics.data() + 0x108, fader.data());
        put(fader.data() + 0x18, root.data());
        root[0x10] = 1;
        put(manager_slot, klass.data());
        game = {};
        sos_pit_online_watch_game(1);
        sos_pit_online_return_to_title();
        ui_tick();
        const uint32_t ticks = sos_pit_online_title_ticks();
        title_tick();
        title_tick();
        Check(game.erased == 1 && sos_pit_online_title_ticks() == ticks, "a covered title is not reported yet");
        root[0x10] = 0;
        title_tick();
        uint64_t left = 1;
        std::memcpy(&left, statics.data() + 0x108, sizeof(left));
        Check(sos_pit_online_title_ticks() == ticks + 1 && left == 0 && game.erased == 1, "the uncovered title is reported");
        put(manager_slot, nullptr);
        sos_pit_online_watch_game(0);
    }
    SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
    g_title = {};
    g_service = std::move(previous);
    ResetCalls();
}

} // namespace

extern "C" SosCheatWrite __real_sos_cheat_detour_write(const SosCheatDetour* detour, int install);
extern "C" SosCheatWrite __wrap_sos_cheat_detour_write(const SosCheatDetour* detour, int install) {
    if (install && fail_write_at >= 0 && writes++ == fail_write_at) return SOS_CHEAT_WRITE_PROTECT;
    return __real_sos_cheat_detour_write(detour, install);
}

extern "C" void runtime_integrity_frame() {}
extern "C" int runtime_savedata_writing(void) { return game.saving; }
extern "C" void runtime_memory_usage(uint64_t* direct, uint64_t* flexible) { *direct = *flexible = 0; }
extern "C" void pit_telemetry_frame() {}
extern "C" void pit_telemetry_service_flush() { ++result_flushes; }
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
extern "C" void runtime_stream_failure(char* out, size_t size) { std::snprintf(out, size, "%s", calls.failure.c_str()); }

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
