#include "runtime_online.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "online/constants.h"
#include "online/game_socket.h"
#include "online/identity.h"
#include "online/instance.h"
#include "online/local_addresses.h"
#include "online/online_service.h"
#include "online/pit_gate.h"
#include "online/pit_sync.h"
#include "online/relay_frame.h"
#include "online/stream_protocol.h"
#include "pit_telemetry.h"
#include "runtime.h"
#include "runtime_integrity.h"
#include "runtime_stream.h"
#include "sos_pit_online.h"

#ifndef SOS_PORT_VERSION
#define SOS_PORT_VERSION "unknown"
#endif

namespace {

using Clock = std::chrono::steady_clock;
using sos::online::OnlineService;
namespace pit = sos::online::pit;
using pit::Pad;

constexpr double kBindRetrySeconds = 5.0;
constexpr double kPingSeconds = 1.0;
constexpr double kInputDeadSeconds = 8.0;

std::mutex g_mutex;
std::mutex g_notice_mutex;
std::unique_ptr<sos::online::OnlineGameSocket> g_socket;
std::unique_ptr<OnlineService> g_service;
std::unique_ptr<sos::online::InstanceLock> g_lock;
std::string g_settings_file, g_user_dir, g_build;
std::string g_name = "Player";
bool g_configured, g_enabled, g_lobby_visible, g_upnp = true;
// This player's Leaderboards consent, sent in the hello (docs/ONLINE.md, Leaderboards).
bool g_lb_publish, g_lb_participation = true;
// Pit runs the host's game bound or closed, waiting for the pump to tell the service: {op, run, outcome}.
std::mutex g_pit_mutex;
std::deque<std::array<std::string, 3>> g_pit_requests;
std::string g_lobby_url = sos::online::kDefaultServiceUrl;
std::string g_stun = sos::online::kDefaultStunServers;
uint16_t g_udp_port;
double g_next_bind_try;
uint32_t g_session;
std::atomic<bool> g_gameplay_enabled{false}, g_has_invites{false};
std::atomic<SosOnlineGuestPhase> g_guest_phase{SOS_ONLINE_GUEST_NONE};
std::atomic<SosOnlineChallengers> g_challengers{SOS_ONLINE_CHALLENGERS_NATIVE};
bool g_host_guided;
char g_notice[192];
std::atomic<int> g_host_state{-1};
uint32_t g_host_state_seq;
int g_sent_state = -1;
double g_next_state;
// What a guest is told once the host's game is gone; kept across stream teardown until it is acknowledged.
struct Departure {
    SosOnlineDeparture kind = SOS_ONLINE_DEPARTURE_NONE;
    std::string host;
    unsigned id = 0;
} g_departure;
std::mutex g_departure_mutex;
bool g_guest_seated;
std::string g_guest_host_name;
unsigned g_departure_ids;
std::mutex g_guest_ready_mutex;
std::string g_guest_ready;
std::string g_pending_invite;
double g_pending_deadline;
double g_guest_deadline;

// Media only ever travels on a direct path: the Worker's relay carries input and control, never a game stream.
struct Routes {
    std::mutex mutex;
    sos::online::Endpoint host, guest;
    bool host_direct = false, guest_direct = false;
} g_routes;

std::mutex g_inbox_mutex;
std::deque<std::pair<int, std::vector<uint8_t>>> g_inbox;
std::atomic<bool> g_guest_reads{false};

pit::RemotePad g_remote_pad;
pit::InputGate g_input_gate;
uint32_t g_ping_seq;
double g_next_ping;
bool g_stream_started;
bool g_relay_refused;
bool g_pad_registered;
bool g_input_lost;
std::thread g_input_thread;
std::atomic<bool> g_input_running{false};

double Now() {
    return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
}

std::string Trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n')) {
        text.remove_suffix(1);
    }
    return std::string(text);
}

std::string IniValue(std::string_view key, std::string_view fallback) {
    std::FILE* file = std::fopen(g_settings_file.c_str(), "rb");
    if (!file) return std::string(fallback);
    char line[1024];
    std::string found(fallback);
    while (std::fgets(line, sizeof(line), file)) {
        const std::string text = Trim(line);
        if (text.empty() || text[0] == '#' || text[0] == ';') continue;
        const size_t eq = text.find('=');
        if (eq == std::string::npos) continue;
        if (Trim(std::string_view(text).substr(0, eq)) == key) found = Trim(std::string_view(text).substr(eq + 1));
    }
    std::fclose(file);
    return found;
}

bool IniBool(std::string_view key, bool fallback) {
    const std::string value = IniValue(key, fallback ? "1" : "0");
    return value == "1" || value == "true" || value == "on" || value == "yes";
}

const char* EnvValue(const char* name) {
    const char* value = std::getenv(name);
    return value && *value ? value : nullptr;
}

bool EnvBool(const char* name, bool fallback) {
    const char* value = EnvValue(name);
    if (!value) return fallback;
    const std::string_view text(value);
    if (text == "0" || text == "false" || text == "off" || text == "no") return false;
    if (text == "1" || text == "true" || text == "on" || text == "yes") return true;
    return fallback;
}

int EnvPort() {
    const char* value = std::getenv("SOS_ONLINE_PORT");
    if (!value || !*value) return 0;
    const long port = std::strtol(value, nullptr, 10);
    return port >= 1024 && port <= 65535 ? int(port) : 0;
}

const char* PlatformName() {
#if defined(_WIN32)
    return "Windows";
#else
    const std::string product = [] {
        std::FILE* file = std::fopen("/sys/devices/virtual/dmi/id/product_name", "rb");
        if (!file) return std::string();
        char text[128] = {};
        std::fgets(text, sizeof(text) - 1, file);
        std::fclose(file);
        return Trim(text);
    }();
    return product == "Jupiter" || product == "Galileo" ? "Steam Deck" : "Linux";
#endif
}

std::vector<uint16_t> GamePorts() {
    if (const int configured = EnvPort()) return {uint16_t(configured)};
    if (g_udp_port) return {g_udp_port};
    return sos::online::GamePortRange();
}

std::string ReadBuildKey(const char* build) {
    return build && *build ? build : sos::online::kImageId;
}

// The Leaderboards notice version this build asks for (launcher/online_settings.h kLeaderboardsNoticeVersion).
constexpr int kLeaderboardsNotice = 1;

// A run binds only while the service shows this host with its guest seated; otherwise it stays unattributed. A request the
// transport could not take (a short connection loss) is retried for a bounded time, but only while the same guest stays
// seated: the lobby binds whoever is seated when the bind arrives, so a seat that changed hands drops the bind.
constexpr double kPitBindWaitSeconds = 90.0;
constexpr double kPitCloseWaitSeconds = 300.0;
struct PitRequest {
    std::string op, run, outcome;
    double queued = 0;
};
std::deque<PitRequest> g_pit_waiting;

void SendPitRequests() {
    const double now = Now();
    {
        std::lock_guard pit(g_pit_mutex);
        for (auto& [op, run, outcome] : g_pit_requests) g_pit_waiting.push_back({op, run, outcome, now});
        g_pit_requests.clear();
    }
    const bool guest = g_service->HostingGuest();
    std::vector<std::string> unbound;
    for (auto it = g_pit_waiting.begin(); it != g_pit_waiting.end();) {
        const bool bind = it->op == "bind";
        bool done = false;
        if (bind && !guest) {
            std::printf("[ONLINE] Pit run %.8s bind dropped (no seated guest)\n", it->run.c_str());
            done = true;
        } else if (!bind && std::find(unbound.begin(), unbound.end(), it->run) != unbound.end()) {
            ++it;
            continue;
        } else if (bind ? g_service->BindPitRun(it->run) : g_service->ClosePitRun(it->run, it->outcome)) {
            std::printf("[ONLINE] Pit run %.8s %s sent\n", it->run.c_str(), bind ? "bind" : "close");
            done = true;
        } else if (now - it->queued > (bind ? kPitBindWaitSeconds : kPitCloseWaitSeconds)) {
            std::printf("[ONLINE] Pit run %.8s %s not sent (no service)\n", it->run.c_str(), bind ? "bind" : "close");
            done = true;
        } else if (bind) {
            unbound.push_back(it->run);
        }
        it = done ? g_pit_waiting.erase(it) : std::next(it);
    }
}

sos::online::ServiceConfig MakeConfig() {
    sos::online::ServiceConfig config;
    config.url = g_lobby_url;
    config.image = g_build;
    config.build = sos::online::kBuildNumber;
    config.version = SOS_PORT_VERSION;
    config.platform = PlatformName();
    config.stun = g_stun;
    config.upnp = g_upnp;
    config.lan = sos::online::LocalCandidates();
    config.game_socket = g_socket.get();
    config.game_ports = GamePorts();
    config.identity = [] {
        if (g_lock) return sos::online::LoadOrCreateIdentity(g_user_dir);
        return sos::online::MakeEphemeralIdentity();
    };
    config.log = [](const std::string& line) {
        if (line.rfind("[ONLINE", 0) == 0) std::printf("%s\n", line.c_str());
        else std::printf("[ONLINE] %s\n", line.c_str());
        std::fflush(stdout);
    };
    return config;
}

bool EnsureSocket() {
    if (!g_socket) g_socket = std::make_unique<sos::online::OnlineGameSocket>();
    if (g_socket->is_open()) return true;
    const double now = Now();
    if (now < g_next_bind_try) return false;
    g_next_bind_try = now + kBindRetrySeconds;
    if (g_socket->Open(GamePorts())) {
        std::printf("[ONLINE] gameplay socket bound port=%u\n", unsigned(g_socket->bound_port()));
        return true;
    }
    std::printf("[ONLINE] gameplay socket bind failed ports=%u-%u\n", unsigned(sos::online::kFirstGamePort),
                unsigned(sos::online::kLastGamePort));
    return false;
}

void Notice(const char* text) {
    if (!text || !*text) return;
    std::lock_guard lock(g_notice_mutex);
    std::snprintf(g_notice, sizeof(g_notice), "%s", text);
    std::printf("[ONLINE] %s\n", text);
}

bool RemoteSeat(const sos::online::Snapshot& snapshot) {
    return snapshot.room && snapshot.seat >= 0 &&
           snapshot.room->seats.size() > 1 &&
           snapshot.room->seats[0].state == sos::online::SeatState::kConnected &&
           snapshot.room->seats[1].state == sos::online::SeatState::kConnected;
}

Pad ToPad(const RuntimePadState& state) {
    Pad pad;
    pad.buttons = state.buttons;
    pad.left_x = state.left_x;
    pad.left_y = state.left_y;
    pad.right_x = state.right_x;
    pad.right_y = state.right_y;
    pad.l2 = state.l2;
    pad.r2 = state.r2;
    return pad;
}

RuntimePadState ToRuntime(const Pad& pad) {
    RuntimePadState state{};
    state.buttons = pad.buttons;
    state.left_x = pad.left_x;
    state.left_y = pad.left_y;
    state.right_x = pad.right_x;
    state.right_y = pad.right_y;
    state.l2 = pad.l2;
    state.r2 = pad.r2;
    state.connected = 1;
    return state;
}


uint32_t WireSession(const sos::online::Snapshot& snapshot) {
    if (!snapshot.room) return 0;
    uint32_t hash = 2166136261u;
    for (const unsigned char c : snapshot.room->room) hash = (hash ^ c) * 16777619u;
    return hash | 1u;
}

sos::online::RoomRules BaseRules() {
    return {{"mode", 1}, {"players", 2}, {"protocol", 3}};
}

uint32_t Milliseconds(double now) {
    return uint32_t(now * 1000.0) | 1u;
}


int SendToHost(void*, const uint8_t* data, size_t size) {
    std::lock_guard lock(g_routes.mutex);
    if (!g_routes.host_direct || !g_socket) return 0;
    return g_socket->Send(g_routes.host, data, size) ? 1 : 0;
}

int SendToGuest(void*, const uint8_t* data, size_t size) {
    std::lock_guard lock(g_routes.mutex);
    if (!g_routes.guest_direct || !g_socket) return 0;
    return g_socket->Send(g_routes.guest, data, size) ? 1 : 0;
}

void SendControl(const sos::online::Snapshot& snapshot, const std::vector<uint8_t>& datagram) {
    (snapshot.seat == 0 ? SendToGuest : SendToHost)(nullptr, datagram.data(), datagram.size());
}

// The guest's stream thread owns the socket while it watches: stream datagrams from the host's direct path go to the
// stream, every other datagram waits in the inbox for the session pump.
size_t ReceiveStreamDatagram(void*, uint8_t* buffer, size_t capacity) {
    if (!g_socket) return 0;
    for (;;) {
        sos::online::Endpoint from;
        const size_t size = g_socket->Receive(buffer, capacity, from);
        if (size == 0) return 0;
        const int seat = g_service ? g_service->SeatOfEndpoint(from) : -1;
        if (sos::online::stream::TypeOf(buffer, size)) {
            if (seat == 0 && sos::online::RelaySeatOf(from) < 0) return size;
            continue;
        }
        std::lock_guard lock(g_inbox_mutex);
        if (g_inbox.size() < 64) g_inbox.emplace_back(seat, std::vector<uint8_t>(buffer, buffer + size));
    }
}

void ResetRoutes() {
    std::lock_guard lock(g_routes.mutex);
    g_routes.host_direct = g_routes.guest_direct = false;
}

void PublishRoutes(const std::vector<sos::online::GamePeer>& peers) {
    sos::online::Endpoint host, guest;
    bool host_direct = false, guest_direct = false;
    for (const auto& peer : peers) {
        if (peer.seat == 0) {
            host = peer.endpoint;
            host_direct = !peer.relay;
        } else if (peer.seat == 1) {
            guest = peer.endpoint;
            guest_direct = !peer.relay;
        }
    }
    std::lock_guard lock(g_routes.mutex);
    g_routes.host = host;
    g_routes.guest = guest;
    g_routes.host_direct = host_direct;
    g_routes.guest_direct = guest_direct;
}

void StopGuestInput() {
    g_input_running = false;
    if (g_input_thread.joinable()) g_input_thread.join();
}

// The guest's physical pad goes to the host at a fixed rate, independent of the game's frame rate.
void StartGuestInput(uint32_t session) {
    StopGuestInput();
    g_input_running = true;
    g_input_thread = std::thread([session] {
        sos::online::SendClock clock(pit::kInputHz);
        uint32_t seq = 0;
        while (g_input_running) {
            const double now = Now();
            if (clock.Due(now)) {
                RuntimePadState state{};
                runtime_pad_sample(1, &state);
                pit::InputPacket input;
                input.session = session;
                input.seq = ++seq;
                input.tick = Milliseconds(now);
                input.seat = 1;
                input.pad = ToPad(state);
                const std::vector<uint8_t> datagram = pit::EncodeInput(input);
                SendToHost(nullptr, datagram.data(), datagram.size());
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });
}

void StopStreams() {
    StopGuestInput();
    runtime_stream_host_stop();
    runtime_stream_guest_stop();
    g_guest_reads = false;
    runtime_pad_set_viewer(0);
    {
        std::lock_guard lock(g_inbox_mutex);
        g_inbox.clear();
    }
    ResetRoutes();
    g_stream_started = false;
}

void ReleaseRemotePad() {
    if (!g_pad_registered) return;
    g_pad_registered = false;
    runtime_pad_set_remote(2, nullptr, 0);
}

void ResetSync() {
    StopStreams();
    g_remote_pad.Reset();
    g_input_gate = {};
    ReleaseRemotePad();
    g_gameplay_enabled = false;
    g_host_guided = false;
    g_relay_refused = false;
    g_input_lost = false;
    g_challengers = SOS_ONLINE_CHALLENGERS_NATIVE;
    g_ping_seq = 0;
    g_next_ping = 0;
    g_host_state = -1;
    g_host_state_seq = 0;
    g_sent_state = -1;
    g_next_state = 0;
}

void RecordDeparture(SosOnlineDeparture kind, const std::string& host) {
    std::lock_guard lock(g_departure_mutex);
    g_departure.kind = kind;
    g_departure.host = host.empty() ? "The host" : host;
    g_departure.id = ++g_departure_ids;
}

SosOnlineDeparture DepartureFor(const std::string& reason) {
    if (reason == "host_left" || reason == "cancelled") return SOS_ONLINE_DEPARTURE_LEFT;
    if (reason == "disconnect" || reason == "no_path") return SOS_ONLINE_DEPARTURE_LOST;
    return reason.empty() ? SOS_ONLINE_DEPARTURE_NONE : SOS_ONLINE_DEPARTURE_ENDED;
}

// A guest's own leave clears the room's reason, so only a room closed by the host or the network leaves one to report.
void TrackHostDeparture(const sos::online::Snapshot& snapshot) {
    if (snapshot.room && snapshot.seat == 1) {
        g_guest_seated = true;
        if (!snapshot.room->seats.empty() && !snapshot.room->seats[0].name.empty()) {
            g_guest_host_name = snapshot.room->seats[0].name;
        }
        return;
    }
    if (!g_guest_seated) return;
    g_guest_seated = false;
    const SosOnlineDeparture kind = DepartureFor(snapshot.closed_reason);
    if (kind != SOS_ONLINE_DEPARTURE_NONE) {
        RecordDeparture(kind, g_guest_host_name);
        std::printf("[ONLINE] host departure recorded reason=%s\n", snapshot.closed_reason.c_str());
    }
}

void SetGuestPhase(SosOnlineGuestPhase phase, double deadline) {
    g_guest_phase.store(phase);
    g_guest_deadline = deadline;
}

void ClearPendingJoin() {
    if (g_pending_invite.empty()) return;
    g_pending_invite.clear();
    std::error_code ec;
    std::filesystem::remove(std::filesystem::path(g_user_dir) / "online_join.ini", ec);
}

void Handle(double now, const sos::online::Snapshot& snapshot, int seat, const uint8_t* data, size_t size) {
    const bool host = snapshot.seat == 0;
    if (const auto input = pit::DecodeInput(data, size)) {
        if (!host) return;
        if (g_input_gate.Check(*input, seat, WireSession(snapshot)) != pit::Verdict::kAccepted) return;
        g_remote_pad.Accept(input->pad, now);
        return;
    }
    uint32_t session = 0, seq = 0, tick = 0;
    if (pit::DecodePing(data, size, &session, &seq, &tick)) {
        if (session == WireSession(snapshot)) SendControl(snapshot, pit::EncodePong(session, seq, Milliseconds(now)));
        return;
    }
    uint32_t state = 0;
    if (pit::DecodeHostState(data, size, &session, &seq, &state)) {
        if (!host && seat == 0 && session == WireSession(snapshot) && seq > g_host_state_seq) {
            g_host_state_seq = seq;
            g_host_state = int(state);
        }
        return;
    }
    if (pit::DecodePong(data, size, &session, &seq, &tick)) {
        if (g_service && session == WireSession(snapshot) && seq == g_ping_seq) {
            const double rtt = now * 1000.0 - double(tick & 0xffffffffu);
            if (rtt >= 0 && rtt < 2000) g_service->SetPeerRtt(host ? 1 : 0, int(rtt));
        }
        return;
    }
}

void ReadPackets(double now, const sos::online::Snapshot& snapshot) {
    if (!g_socket) return;
    uint8_t buffer[sos::online::stream::kMaxDatagram + 1];
    for (;;) {
        sos::online::Endpoint from;
        const size_t size = g_socket->Receive(buffer, sizeof(buffer), from);
        if (size == 0) break;
        const int seat = g_service ? g_service->SeatOfEndpoint(from) : -1;
        if (sos::online::RelaySeatOf(from) >= 0 && seat < 0) continue;
        if (sos::online::stream::TypeOf(buffer, size)) {
            if (snapshot.seat == 0 && seat == 1 && sos::online::RelaySeatOf(from) < 0) runtime_stream_host_packet(buffer, size);
            continue;
        }
        Handle(now, snapshot, seat, buffer, size);
    }
}

void DrainInbox(double now, const sos::online::Snapshot& snapshot) {
    std::deque<std::pair<int, std::vector<uint8_t>>> taken;
    {
        std::lock_guard lock(g_inbox_mutex);
        taken.swap(g_inbox);
    }
    for (const auto& [seat, data] : taken) Handle(now, snapshot, seat, data.data(), data.size());
}

void SendPing(double now, const sos::online::Snapshot& snapshot) {
    if (snapshot.seat == 0) {
        const int state = int(sos_pit_online_state());
        if (state != g_sent_state || now >= g_next_state) {
            g_sent_state = state;
            g_next_state = now + kPingSeconds;
            SendControl(snapshot, pit::EncodeHostState(WireSession(snapshot), ++g_host_state_seq, uint32_t(state)));
        }
    }
    if (now < g_next_ping) return;
    g_next_ping = now + kPingSeconds;
    SendControl(snapshot, pit::EncodePing(WireSession(snapshot), ++g_ping_seq, Milliseconds(now)));
}

// Media needs a direct path; a seat that can only be reached through the relay is told so instead of loading the Worker.
bool RequireDirect(const sos::online::Snapshot& snapshot, const std::vector<sos::online::GamePeer>& peers) {
    if (g_relay_refused) return false;
    bool direct = false, relayed = false;
    for (const auto& peer : peers) {
        if (peer.seat == snapshot.seat) continue;
        (peer.relay ? relayed : direct) = true;
    }
    if (direct || !relayed) return direct;
    g_relay_refused = true;
    Notice("Only a relayed connection is available. Watching a game needs a direct connection.");
    std::printf("[ONLINE-STREAM] refused: the peer is reachable only through the relay\n");
    g_service->LeaveSession("relay_only");
    return false;
}

void StartHostStream(const sos::online::Snapshot& snapshot) {
    if (g_stream_started) return;
    g_stream_started = true;
    runtime_stream_host_start(WireSession(snapshot), SendToGuest, nullptr);
}

void StartGuestStream(const sos::online::Snapshot& snapshot) {
    if (g_stream_started) return;
    g_stream_started = true;
    g_guest_reads = true;
    runtime_pad_set_viewer(1);
    runtime_stream_guest_start(WireSession(snapshot), SendToHost, ReceiveStreamDatagram, nullptr);
    StartGuestInput(WireSession(snapshot));
    SetGuestPhase(SOS_ONLINE_GUEST_CONNECTING, Now() + 30.0);
    std::printf("[DEBUG_SAULO] guest connected: the host's game stream starts seat=%d session=%08x\n", snapshot.seat, WireSession(snapshot));
}

void SyncGuestPhase(double now, const sos::online::Snapshot& snapshot) {
    const auto phase = g_guest_phase.load();
    if (phase == SOS_ONLINE_GUEST_NONE) return;
    const bool guest = snapshot.room && snapshot.seat == 1;
    if ((!guest && !snapshot.joining && g_pending_invite.empty()) || !snapshot.closed_reason.empty()) {
        SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
        return;
    }
    if (phase == SOS_ONLINE_GUEST_CONNECTING && runtime_stream_guest_state() == RUNTIME_STREAM_LIVE) {
        SetGuestPhase(SOS_ONLINE_GUEST_VIEWING, 0);
        const std::string watching = (snapshot.room ? snapshot.room->seats[0].name : std::string("the host")) + "'s game. F9 opens the menu to leave.";
        Notice(watching.c_str());
        std::printf("[DEBUG_SAULO] guest sees the host's game\n");
    } else if (phase != SOS_ONLINE_GUEST_VIEWING && now >= g_guest_deadline) {
        g_service->LeaveSession("stream_timeout");
        ClearPendingJoin();
        SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
        Notice(guest ? "Could not show the host's game." : "Could not join The Pit session.");
        std::printf("[DEBUG_SAULO] guest preparation ended reason=timeout seat=%d\n", snapshot.seat);
    }
}

void HostSession(double now, const sos::online::Snapshot& snapshot, const std::vector<sos::online::GamePeer>& peers, bool remote) {
    if (!remote) {
        g_host_guided = false;
        ReleaseRemotePad();
        return;
    }
    if (!RequireDirect(snapshot, peers)) return;
    PublishRoutes(peers);
    StartHostStream(snapshot);
    if (runtime_stream_host_state() == RUNTIME_STREAM_FAILED) {
        const std::string why = runtime_stream_failure();
        Notice(("The game stream could not start: " + why).c_str());
        g_service->LeaveSession("stream_failed");
        return;
    }
    if (g_remote_pad.ready() && now - g_remote_pad.heard() > kInputDeadSeconds) {
        const std::string lost = "Lost contact with " + snapshot.room->seats[1].name;
        Notice(lost.c_str());
        g_remote_pad.Reset();
        g_input_gate = {};
        ReleaseRemotePad();
        g_input_lost = true;
        g_host_guided = false;
    }
    // One native player 2 once the guest's input arrives; the pad is neutral until native two-player play begins.
    const bool playing = sos_pit_online_state() == SOS_PIT_PLAYING;
    const auto view = g_remote_pad.Current(now, playing);
    if (view.connected) {
        g_input_lost = false;
        const RuntimePadState state = ToRuntime(view.pad);
        runtime_pad_set_remote(2, &state, 1);
        g_pad_registered = true;
        runtime_user_login(2);
        if (!g_host_guided) {
            g_host_guided = true;
            std::lock_guard ready_lock(g_guest_ready_mutex);
            g_guest_ready = snapshot.room->seats[1].name;
        }
    }
    g_challengers = view.connected && runtime_pad_remote_ready() ? SOS_ONLINE_CHALLENGERS_REMOTE_READY
                    : g_input_lost                               ? SOS_ONLINE_CHALLENGERS_NATIVE
                                                                 : SOS_ONLINE_CHALLENGERS_REMOTE_PENDING;
}

void GuestSession(const sos::online::Snapshot& snapshot, const std::vector<sos::online::GamePeer>& peers, bool remote) {
    if (!remote) return;
    if (!RequireDirect(snapshot, peers)) return;
    PublishRoutes(peers);
    StartGuestStream(snapshot);
    if (runtime_stream_guest_state() == RUNTIME_STREAM_FAILED) {
        const std::string why = runtime_stream_failure();
        Notice(("The host's game could not be shown: " + why).c_str());
        std::printf("[ONLINE-STREAM] guest leaves: %s\n", why.c_str());
        RecordDeparture(SOS_ONLINE_DEPARTURE_LOST, snapshot.room ? snapshot.room->seats[0].name : std::string());
        g_guest_seated = false;
        g_service->LeaveSession("stream_failed");
        ResetSync();
        SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
    }
}

void SyncGameplay(double now, const sos::online::Snapshot& snapshot, const std::vector<sos::online::GamePeer>& peers) {
    const bool host = snapshot.seat == 0;
    const bool seated = snapshot.room && snapshot.seat >= 0;
    const bool occupied = seated && RemoteSeat(snapshot) && !(host && runtime_pad_physical_second());
    const bool remote = occupied && snapshot.paths_ready;
    if (!remote) {
        if (g_stream_started || g_input_running) StopStreams();
        if (host) {
            g_remote_pad.Reset();
            g_input_gate = {};
            HostSession(now, snapshot, peers, false);
        }
        if (!seated) ResetSync();
        g_challengers = host && occupied ? SOS_ONLINE_CHALLENGERS_REMOTE_PENDING : SOS_ONLINE_CHALLENGERS_NATIVE;
        g_gameplay_enabled = false;
        return;
    }
    if (host) {
        HostSession(now, snapshot, peers, true);
        ReadPackets(now, snapshot);
    } else {
        GuestSession(snapshot, peers, true);
        if (!g_guest_reads) ReadPackets(now, snapshot);
        DrainInbox(now, snapshot);
    }
    SendPing(now, snapshot);
    g_gameplay_enabled = true;
}

void SyncSession(double now) {
    if (!g_service) return;
    const sos::online::Snapshot snapshot = g_service->snapshot();
    const uint32_t session = uint32_t(snapshot.session_generation);
    if (g_session != session) {
        ResetSync();
        g_session = session;
    }
    g_has_invites.store(!snapshot.invites.empty());
    TrackHostDeparture(snapshot);
    for (const std::string& notice : g_service->TakeNotices()) Notice(notice.c_str());
    if (!g_pending_invite.empty()) {
        bool found = false;
        for (const sos::online::Invite& invite : snapshot.invites) {
            if (invite.id != g_pending_invite) continue;
            if (g_service->AcceptInvite(g_pending_invite)) {
                Notice("Accepting the invitation");
                ClearPendingJoin();
            }
            found = true;
            break;
        }
        if (!found && now >= g_pending_deadline) {
            Notice("The invitation expired");
            ClearPendingJoin();
        }
    }
    SyncGameplay(now, g_service->snapshot(), g_service->GamePeers());
    if (g_guest_phase.load() != SOS_ONLINE_GUEST_NONE) SyncGuestPhase(now, g_service->snapshot());
}

}  // namespace

extern "C" {

void runtime_online_configure(const char *settings_file, const char *user_dir, const char *build) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_settings_file = settings_file ? settings_file : "";
    g_user_dir = user_dir ? user_dir : "user";
    g_build = ReadBuildKey(build);
    g_configured = true;
    g_enabled = EnvBool("SOS_ONLINE", false);
    g_name = EnvValue("SOS_ONLINE_NAME") ? EnvValue("SOS_ONLINE_NAME") : IniValue("online_name", "Player");
    g_lobby_visible = IniBool("online_lobby_visible", IniBool("show_in_lobby", false));
    g_lb_participation = IniBool("leaderboard_participation", true);
    g_lb_publish = g_enabled && g_lb_participation && std::atoi(IniValue("leaderboards_notice", "0").c_str()) >= kLeaderboardsNotice;
    g_upnp = EnvBool("SOS_UPNP", IniBool("online_upnp", true));
    const int configured_port = EnvPort() ? EnvPort() : std::atoi(IniValue("online_udp_port", "0").c_str());
    g_udp_port = configured_port >= 1024 && configured_port <= 65535 ? uint16_t(configured_port) : 0;
    g_lobby_url = EnvValue("SOS_LOBBY") ? EnvValue("SOS_LOBBY")
                                       : IniValue("online_lobby", sos::online::kDefaultServiceUrl);
    g_stun = EnvValue("SOS_STUN") ? EnvValue("SOS_STUN") : IniValue("online_stun", sos::online::kDefaultStunServers);
    g_pending_invite.clear();
    SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
    if (!g_enabled) {
        std::printf("[DEBUG_SAULO] Online runtime opt-in=0\n");
        return;
    }
    const std::filesystem::path join_file = std::filesystem::path(g_user_dir) / "online_join.ini";
    std::error_code join_ec;
    if (std::filesystem::exists(join_file, join_ec)) {
        std::FILE* file = std::fopen(join_file.string().c_str(), "rb");
        long long at = 0;
        char line[256];
        while (file && std::fgets(line, sizeof(line), file)) {
            const std::string text = Trim(line);
            const size_t eq = text.find('=');
            if (eq == std::string::npos) continue;
            if (Trim(std::string_view(text).substr(0, eq)) == "invite") g_pending_invite = Trim(std::string_view(text).substr(eq + 1));
            if (Trim(std::string_view(text).substr(0, eq)) == "at") at = std::atoll(text.c_str() + eq + 1);
        }
        if (file) std::fclose(file);
        const long long now = (long long)std::time(nullptr);
        if (at > 0 && at <= now && now - at <= 600 && !g_pending_invite.empty()) {
            g_pending_deadline = Now() + 30.0;
            SetGuestPhase(SOS_ONLINE_GUEST_JOINING, g_pending_deadline);
            std::printf("[DEBUG_SAULO] pending invitation from launcher\n");
        } else {
            g_pending_invite.clear();
            std::filesystem::remove(join_file, join_ec);
        }
    }
    std::printf("[ONLINE] settings enabled=%d name=%s build=%s\n", g_enabled ? 1 : 0, g_name.c_str(), g_build.c_str());
    if (!EnsureSocket()) {
        SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
        return;
    }
    if (!g_lock) g_lock = sos::online::InstanceLock::TryAcquire(g_user_dir);
    g_service = std::make_unique<OnlineService>(MakeConfig());
    g_service->Apply({true, g_name, g_lobby_visible, g_lb_publish, g_lb_participation});
}

int runtime_online_active(void) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_configured && g_enabled && g_service != nullptr;
}

int runtime_online_play_enabled(void) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_configured && g_enabled;
}

void runtime_online_leave(void) {
    std::lock_guard<std::mutex> lock(g_mutex);
    ResetSync();
    if (g_service) g_service->LeaveSession("exit");
    g_service.reset();
    g_has_invites.store(false);
    SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
    if (g_socket) g_socket->CloseRelay();
}

int runtime_online_status(void) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_service && g_service->SignedIn() ? 1 : 0;
}

uintptr_t runtime_online_resolve(const char *name) {
    (void)name;
    return 0;
}

void runtime_online_pump(void) {
    runtime_integrity_frame();
    pit_telemetry_frame();
    std::lock_guard lock(g_mutex);
    if (!g_service || !EnsureSocket()) {
        std::lock_guard pit(g_pit_mutex);
        g_pit_requests.clear();
        g_pit_waiting.clear();
        return;
    }
    const double now = Now();
    g_service->Apply({true, g_name, g_lobby_visible, g_lb_publish, g_lb_participation});
    g_service->Update(now);
    SyncSession(now);
    SendPitRequests();
}

void runtime_online_pit_request(const char *op, const char *run, const char *outcome) {
    if (!op || !run) return;
    std::lock_guard pit(g_pit_mutex);
    if (g_pit_requests.size() < 16) g_pit_requests.push_back({op, run, outcome ? outcome : ""});
}

int runtime_online_pit_guest(void) {
    if (g_challengers.load() != SOS_ONLINE_CHALLENGERS_REMOTE_READY) return 0;
    return runtime_online_host() && runtime_online_remote_connected();
}

int runtime_online_can_invite(void) {
    std::lock_guard lock(g_mutex);
    sos::online::Snapshot snapshot;
    if (g_service) snapshot = g_service->snapshot();
    const SosPitOnlineState state = sos_pit_online_state();
    const bool selecting = state == SOS_PIT_SELECTING;
    const bool playing = state == SOS_PIT_PLAYING;
    const bool second = runtime_pad_physical_second();
    const sos::online::InviteGate gate = sos::online::InviteGateFor(
        g_configured, g_enabled, g_service != nullptr, selecting || playing, playing, second, snapshot.joining,
        !snapshot.invited.empty(), snapshot.seat, snapshot.room.has_value(),
        snapshot.room && snapshot.room->state == sos::online::RoomState::kOpen, snapshot.room ? snapshot.room->players : 0);
    static int last_visible = -1;
    static std::string last_reason;
    if (last_visible != gate.visible || last_reason != gate.reason) {
        last_visible = gate.visible;
        last_reason = gate.reason;
        std::printf("[ONLINE] invite shortcut %s reason=%s pit=%d selecting=%d physical2=%d\n",
                    gate.visible ? "visible" : "hidden", gate.reason, selecting || playing, selecting, second);
    }
    return gate.visible ? 1 : 0;
}

int runtime_online_remote_connected(void) {
    std::lock_guard lock(g_mutex);
    if (!g_service) return 0;
    const sos::online::Snapshot snapshot = g_service->snapshot();
    return snapshot.room && RemoteSeat(snapshot) && snapshot.paths_ready ? 1 : 0;
}

int runtime_online_host(void) {
    std::lock_guard lock(g_mutex);
    if (!g_service) return 0;
    return g_service->snapshot().seat == 0 ? 1 : 0;
}

int runtime_online_seat(void) {
    std::lock_guard lock(g_mutex);
    if (!g_service) return -1;
    return g_service->snapshot().seat;
}

int runtime_online_session_generation(void) {
    std::lock_guard lock(g_mutex);
    return int(g_session);
}

int runtime_online_peer_ping_ms(void) {
    std::lock_guard lock(g_mutex);
    if (!g_service) return -1;
    for (const auto& peer : g_service->snapshot().peers) {
        if (peer.rtt_ms) return *peer.rtt_ms;
    }
    return -1;
}

int runtime_online_invite(const char *player) {
    std::lock_guard lock(g_mutex);
    if (!g_service || !player || !*player || sos_pit_online_state() != SOS_PIT_SELECTING ||
        runtime_pad_physical_second()) return 0;
    return g_service->SendInvite(player, BaseRules()) ? 1 : 0;
}

int runtime_online_cancel_invite(void) {
    return runtime_online_leave_session();
}

int runtime_online_accept_invite(const char *invite) {
    std::lock_guard lock(g_mutex);
    if (!g_service || !invite || !*invite || !g_service->AcceptInvite(invite)) return 0;
    SetGuestPhase(SOS_ONLINE_GUEST_JOINING, Now() + 30.0);
    return 1;
}

int runtime_online_decline_invite(const char *invite) {
    std::lock_guard lock(g_mutex);
    if (!g_service || !invite || !*invite) return 0;
    g_service->DeclineInvite(invite);
    return 1;
}

int runtime_online_leave_session(void) {
    std::lock_guard lock(g_mutex);
    const bool pending = !g_pending_invite.empty();
    ClearPendingJoin();
    g_guest_seated = false;
    SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
    const bool left = g_service && g_service->LeaveSession("overlay");
    ResetSync();
    if (left || pending) std::printf("[DEBUG_SAULO] Pit session ended reason=local_leave\n");
    return left || pending;
}

int runtime_online_reopen_session(void) {
    std::lock_guard lock(g_mutex);
    if (!g_service) return 0;
    return g_service->ReopenRoom(BaseRules()) ? 1 : 0;
}

int runtime_online_take_notice(char *out, unsigned size) {
    std::lock_guard lock(g_notice_mutex);
    if (!out || !size || !g_notice[0]) return 0;
    std::snprintf(out, size, "%s", g_notice);
    g_notice[0] = '\0';
    return 1;
}

SosOnlineGuestPhase runtime_online_guest_phase(void) {
    return g_guest_phase.load();
}

SosOnlineChallengers runtime_online_challengers(void) {
    return g_challengers.load();
}

int runtime_online_host_state(void) {
    return g_host_state.load();
}

int runtime_online_guest_waiting(void) {
    return g_guest_phase.load() == SOS_ONLINE_GUEST_VIEWING && g_host_state.load() == int(SOS_PIT_SELECTING) ? 1 : 0;
}

int runtime_online_take_guest_ready(char *name, unsigned size) {
    std::lock_guard lock(g_guest_ready_mutex);
    if (!name || !size || g_guest_ready.empty()) return 0;
    std::snprintf(name, size, "%s", g_guest_ready.c_str());
    g_guest_ready.clear();
    return 1;
}

SosOnlineDeparture runtime_online_departure(char *host, unsigned size, unsigned *id) {
    std::lock_guard lock(g_departure_mutex);
    if (g_departure.kind == SOS_ONLINE_DEPARTURE_NONE) return SOS_ONLINE_DEPARTURE_NONE;
    if (host && size) std::snprintf(host, size, "%s", g_departure.host.c_str());
    if (id) *id = g_departure.id;
    return g_departure.kind;
}

void runtime_online_acknowledge_departure(unsigned id) {
    std::lock_guard lock(g_departure_mutex);
    if (g_departure.id == id) g_departure.kind = SOS_ONLINE_DEPARTURE_NONE;
}

void runtime_online_set_gameplay_enabled(int enabled) {
    g_gameplay_enabled = enabled != 0;
}

int runtime_online_gameplay_active(void) {
    return g_gameplay_enabled ? 1 : 0;
}

int runtime_online_viewing(void) {
    return g_guest_phase.load() == SOS_ONLINE_GUEST_VIEWING ? 1 : 0;
}

}  // extern "C"

bool runtime_online_has_invites() {
    return g_has_invites.load();
}

sos::online::Snapshot runtime_online_overlay_snapshot() {
    std::lock_guard lock(g_mutex);
    return g_service ? g_service->snapshot() : sos::online::Snapshot{};
}
