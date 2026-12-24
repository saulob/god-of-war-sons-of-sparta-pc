#include "process_memory.h"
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
#include "online/establishment.h"
#include "online/game_socket.h"
#include "online/guest_entry.h"
#include "online/identity.h"
#include "online/instance.h"
#include "online/local_addresses.h"
#include "online/online_service.h"
#include "online/pit_gate.h"
#include "online/pit_sync.h"
#include "online/relay_frame.h"
#include "online/run_end.h"
#include "online/stream_liveness.h"
#include "online/stream_protocol.h"
#include "local_game.h"
#include "peer_channel.h"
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
constexpr double kSessionEndRepeatSeconds = 0.1;
constexpr double kInputDeadSeconds = 8.0;
constexpr double kExitFlushSeconds = 1.0;
constexpr double kJoinPhaseSeconds = 30.0;
constexpr double kPendingOfferSeconds = 30.0;  // after sign-in, for the service to offer the held invitation
constexpr double kLocalSampleSeconds = 10.0;
constexpr double kLocalRateSeconds = 2.0;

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
sos::online::RunEnd g_run_end;
std::atomic<bool> g_run_close_queued{false};
std::atomic<bool> g_pit_entrance{false};
bool g_pit_left;
char g_notice[192];
std::atomic<int> g_host_state{-1};
std::atomic<bool> g_challenge_started{false};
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
std::atomic<bool> g_guest_seated{false};
std::string g_guest_host_name;
unsigned g_departure_ids;
std::mutex g_guest_ready_mutex;
std::string g_guest_ready;
std::string g_viewed_host;  // guarded by g_guest_ready_mutex
// The invitation the launcher accepted; guarded by g_mutex.
std::string g_pending_invite;
double g_pending_deadline;
double g_pending_online_since = -1;
bool g_pending_accepting;
double g_guest_deadline;

// Leaving the local game for an accepted invitation; guarded by g_mutex like the pump that drives it.
sos::online::TitleWatch g_title;
sos::online::TitleEntry g_entry;
std::string g_entry_invite;
std::atomic<double> g_menu_exit_at{-1.0};
std::atomic<bool> g_game_in_progress{false};

struct LocalRates {
    double at = 0;
    uint64_t frames = 0, pictures = 0;
    double frames_per_second = 0, pictures_per_second = 0;
} g_local_rates;
double g_local_sample_at = -1;
const char* g_local_sample_stage;

// Every datagram between host and guest travels on the direct path, sealed by the session's channel; the Worker's relay
// never carries any of it.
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
double g_next_ping, g_ping_sent;
bool g_stream_started;
bool g_relay_refused;
bool g_pad_registered;
double g_peer_deadline = -1;
std::thread g_input_thread;
std::atomic<bool> g_input_running{false};
std::atomic<bool> g_local_menu{false};
sos::peer::Channel g_channel;
std::string g_channel_binding;
double g_next_hello;
std::mutex g_peer_key_mutex;
std::string g_peer_key_room;
std::shared_ptr<sos::crypto::X25519Key> g_peer_key;
bool g_peer_key_refused;

// The key published for a room lives as long as the room; a later room gets a new one. Called from the service thread.
std::shared_ptr<sos::crypto::X25519Key> PeerKeyForRoom(const std::string& room) {
    std::lock_guard<std::mutex> lock(g_peer_key_mutex);
    if (room.empty()) return nullptr;
    if (!g_peer_key || g_peer_key_room != room) {
        auto key = std::make_shared<sos::crypto::X25519Key>();
        if (!key->Generate()) return nullptr;
        g_peer_key = std::move(key);
        g_peer_key_room = room;
    }
    return g_peer_key;
}

std::string PublishedPeerKey(const std::string& room) {
    const auto key = PeerKeyForRoom(room);
    if (!key) return std::string();
    sos::peer::PublicKey pub;
    std::memcpy(pub.data(), key->public_key(), pub.size());
    return sos::peer::PublicKeyToHex(pub);
}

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
#elif defined(__ANDROID__)
    return "Android";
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

// A queued pit.close counts only while the room that bound its run exists, so it goes before the leave.
bool LeaveRoom(const char* source) {
    if (!g_service) return false;
    SendPitRequests();
    return g_service->LeaveSession(source);
}

sos::online::ServiceConfig MakeConfig() {
    sos::online::ServiceConfig config;
    config.url = g_lobby_url;
    config.image = g_build;
    config.build = sos::online::kBuildNumber;
    config.peer_key = [](const std::string& room) { return PublishedPeerKey(room); };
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


bool SendRaw(bool to_host, const uint8_t* data, size_t size) {
    std::lock_guard lock(g_routes.mutex);
    if (!(to_host ? g_routes.host_direct : g_routes.guest_direct) || !g_socket) return false;
    return g_socket->Send(to_host ? g_routes.host : g_routes.guest, data, size);
}

bool SendSealed(bool to_host, const uint8_t* data, size_t size) {
    uint8_t sealed[sos::peer::kMaxSealed];
    const size_t sealed_size = g_channel.Seal(data, size, sealed);
    return sealed_size != 0 && SendRaw(to_host, sealed, sealed_size);
}

int SendToHost(void*, const uint8_t* data, size_t size) { return SendSealed(true, data, size) ? 1 : 0; }

int SendToGuest(void*, const uint8_t* data, size_t size) { return SendSealed(false, data, size) ? 1 : 0; }

void SendHello(bool to_host) {
    const std::vector<uint8_t> hello = g_channel.Hello();
    if (!hello.empty()) SendRaw(to_host, hello.data(), hello.size());
}

// Only the other seat's direct path counts. A hello answers a new key with this side's own; a sealed datagram opens
// into `plain`. Everything else, plain or forged, is dropped here.
size_t Unwrap(int own_seat, int from_seat, bool relayed, const uint8_t* data, size_t size, uint8_t* plain) {
    if (relayed || from_seat < 0 || from_seat == own_seat) return 0;
    if (sos::peer::IsHello(data, size)) {
        if (g_channel.OnHello(data, size) == sos::peer::HelloResult::kKeyed) {
            std::printf("[ONLINE-STREAM] peer channel keyed seat=%d\n", own_seat);
            SendHello(own_seat == 1);
        }
        return 0;
    }
    return g_channel.Open(data, size, plain);
}

void SendControl(const sos::online::Snapshot& snapshot, const std::vector<uint8_t>& datagram) {
    (snapshot.seat == 0 ? SendToGuest : SendToHost)(nullptr, datagram.data(), datagram.size());
}

// The guest's stream thread owns the socket while it watches: stream datagrams from the host's direct path go to the
// stream, every other datagram waits in the inbox for the session pump.
size_t ReceiveStreamDatagram(void*, uint8_t* buffer, size_t capacity) {
    if (!g_socket) return 0;
    uint8_t raw[sos::peer::kMaxSealed + 1];
    uint8_t plain[sos::peer::kMaxPlain];
    for (;;) {
        sos::online::Endpoint from;
        const size_t received = g_socket->Receive(raw, sizeof(raw), from);
        if (received == 0) return 0;
        const int seat = g_service ? g_service->SeatOfEndpoint(from) : -1;
        const size_t size = Unwrap(1, seat, sos::online::RelaySeatOf(from) >= 0, raw, received, plain);
        if (size == 0) continue;
        if (sos::online::stream::TypeOf(plain, size)) {
            if (size > capacity) continue;
            std::memcpy(buffer, plain, size);
            return size;
        }
        std::lock_guard lock(g_inbox_mutex);
        if (g_inbox.size() < 64) g_inbox.emplace_back(seat, std::vector<uint8_t>(plain, plain + size));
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

// The guest's physical pad goes to the host at a fixed rate, independent of the game's frame rate; while this PC's own
// online menu is open the host's player 2 gets a released pad.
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
                if (!g_local_menu.load()) runtime_pad_sample(1, &state);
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

void EndChannel() {
    if (g_channel.active()) {
        const auto stats = g_channel.stats();
        std::printf("[ONLINE-STREAM] peer channel closed sealed=%llu opened=%llu rejected=%llu early=%llu replayed=%llu hellos_rejected=%llu\n",
                    static_cast<unsigned long long>(stats.sealed), static_cast<unsigned long long>(stats.opened),
                    static_cast<unsigned long long>(stats.rejected), static_cast<unsigned long long>(stats.early),
                    static_cast<unsigned long long>(stats.replayed), static_cast<unsigned long long>(stats.hellos_rejected));
    }
    g_channel.End();
    g_channel_binding.clear();
    g_next_hello = 0;
}

// One channel per room and pair of players; a different guest, room or build starts a new one.
// The peer's key must come from the lobby service; without it there is no authenticated path and the session ends.
bool EnsureChannel(const sos::online::Snapshot& snapshot, const std::vector<sos::online::GamePeer>& peers) {
    if (!snapshot.room || snapshot.room->seats.size() < 2) return false;
    const int other = snapshot.seat == 0 ? 1 : 0;
    const sos::online::GamePeer* peer = nullptr;
    for (const sos::online::GamePeer& candidate : peers) {
        if (candidate.seat == other) peer = &candidate;
    }
    if (!peer) return false;
    sos::peer::Binding binding;
    binding.room = snapshot.room->room;
    binding.host_player = snapshot.room->seats[0].player;
    binding.guest_player = snapshot.room->seats[1].player;
    binding.build = uint32_t(sos::online::kBuildNumber);
    if (!sos::peer::PublicKeyFromHex(peer->key, binding.peer_public)) {
        if (!g_peer_key_refused) {
            g_peer_key_refused = true;
            Notice("The lobby service did not deliver a session key. Update the lobby service to play online.");
            std::printf("[ONLINE-STREAM] peer key missing or malformed seat=%d\n", snapshot.seat);
        }
        LeaveRoom("no_peer_key");
        return false;
    }
    const std::string key = binding.room + "|" + binding.host_player + "|" + binding.guest_player + "|" + peer->key;
    if (key == g_channel_binding && g_channel.active()) return true;
    EndChannel();
    const auto own = PeerKeyForRoom(binding.room);
    if (!own || !g_channel.Begin(snapshot.seat == 0 ? sos::peer::Role::kHost : sos::peer::Role::kGuest, binding, own)) {
        std::printf("[ONLINE-STREAM] peer channel could not start seat=%d\n", snapshot.seat);
        return false;
    }
    g_channel_binding = key;
    g_peer_key_refused = false;
    std::printf("[ONLINE-STREAM] peer channel started seat=%d\n", snapshot.seat);
    return true;
}

void ResetSync() {
    StopStreams();
    EndChannel();
    g_peer_key_refused = false;
    g_remote_pad.Reset();
    g_input_gate = {};
    ReleaseRemotePad();
    g_gameplay_enabled = false;
    g_host_guided = false;
    g_relay_refused = false;
    g_peer_deadline = -1;
    g_pit_left = false;
    g_challengers = SOS_ONLINE_CHALLENGERS_NATIVE;
    g_ping_seq = 0;
    g_next_ping = 0;
    g_host_state = -1;
    g_challenge_started = false;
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
    if (reason == "disconnect" || reason == "no_path" || reason == "connection_lost") return SOS_ONLINE_DEPARTURE_LOST;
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

void LogLocalGame(const char* stage, double now) {
    const sos::ProcessMemory process = sos::MemoryOfProcess();
    uint64_t direct = 0, flexible = 0;
    runtime_memory_usage(&direct, &flexible);
    const SosPitOnlineState pit = sos_pit_online_state();
    constexpr uint64_t mib = 1024 * 1024;
    std::printf("[ONLINE-LOCAL] stage=%s screen=%s pit=%s pacing=%s private=%lluMiB resident=%lluMiB guest_direct=%lluMiB "
                "guest_flexible=%lluMiB gpu=%lluMiB local_frames=%.1f/s host_pictures=%.1f/s\n",
                stage, g_title.at_title(now) ? "title" : g_title.seen() ? "game" : "boot",
                pit == SOS_PIT_PLAYING ? "playing" : pit == SOS_PIT_SELECTING ? "selecting" : "none",
                sos::local_game::paced.load() ? "10fps" : "full",
                static_cast<unsigned long long>(process.private_bytes / mib),
                static_cast<unsigned long long>(process.resident_bytes / mib),
                static_cast<unsigned long long>(direct / mib), static_cast<unsigned long long>(flexible / mib),
                static_cast<unsigned long long>(sos::local_game::gpu_bytes.load() / mib),
                g_local_rates.frames_per_second, g_local_rates.pictures_per_second);
}

void SyncLocalGame(double now) {
    g_title.Step(sos_pit_online_title_ticks(), now);
    g_game_in_progress = g_title.in_game(now);
    LocalRates& rates = g_local_rates;
    if (now - rates.at >= kLocalRateSeconds) {
        const uint64_t frames = sos::local_game::frames.load(), pictures = sos::local_game::host_pictures.load();
        rates.frames_per_second = double(frames - rates.frames) / (now - rates.at);
        rates.pictures_per_second = pictures >= rates.pictures ? double(pictures - rates.pictures) / (now - rates.at) : 0;
        rates.at = now;
        rates.frames = frames;
        rates.pictures = pictures;
    }
    if (g_local_sample_at >= 0 && now >= g_local_sample_at) {
        g_local_sample_at = -1;
        LogLocalGame(g_local_sample_stage, now);
    }
}

bool InSession(SosOnlineGuestPhase phase) {
    return phase == SOS_ONLINE_GUEST_JOINING || phase == SOS_ONLINE_GUEST_CONNECTING || phase == SOS_ONLINE_GUEST_VIEWING;
}

void SetGuestPhase(SosOnlineGuestPhase phase, double deadline) {
    const SosOnlineGuestPhase before = g_guest_phase.exchange(phase);
    g_guest_deadline = deadline;
    // The local game waits at its title for the whole session, so only the friend's picture needs the frame rate.
    sos::local_game::paced = InSession(phase);
    if (before == phase) return;
    const double now = Now();
    if (phase == SOS_ONLINE_GUEST_VIEWING) {
        g_local_sample_at = now + kLocalSampleSeconds;
        g_local_sample_stage = "streaming";
    } else if (phase == SOS_ONLINE_GUEST_NONE && InSession(before)) {
        LogLocalGame("ended", now);
        g_local_sample_at = now + kLocalSampleSeconds;
        g_local_sample_stage = "after";
    }
}

void ClearPendingJoin() {
    if (g_pending_invite.empty()) return;
    g_pending_invite.clear();
    g_pending_accepting = false;
    g_pending_online_since = -1;
    std::error_code ec;
    std::filesystem::remove(std::filesystem::path(g_user_dir) / "online_join.ini", ec);
}

void EndEntry() {
    g_entry.Cancel();
    g_entry_invite.clear();
    sos_pit_online_watch_game(0);
}

// Nothing has been taken from the service yet, so refusing the invitation is all a failed entry has to undo.
void AbandonEntry(const char* why, bool decline) {
    if (decline && g_service) g_service->DeclineInvite(g_entry_invite);
    if (g_entry_invite == g_pending_invite) ClearPendingJoin();
    EndEntry();
    SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
    Notice(why);
}

// The same conditions the service itself accepts under, checked before the local game is left for nothing.
bool CanAccept(const sos::online::Snapshot& snapshot, const std::string& invite) {
    if (snapshot.connection != sos::online::Connection::kOnline || snapshot.joining) return false;
    if (snapshot.room && (snapshot.seat != 0 || snapshot.room->state != sos::online::RoomState::kOpen ||
                          snapshot.room->players > 1)) return false;
    return std::any_of(snapshot.invites.begin(), snapshot.invites.end(),
                       [&](const sos::online::Invite& entry) { return entry.id == invite; });
}

void BeginEntry(const std::string& invite, double now) {
    g_entry_invite = invite;
    g_entry.Begin(now);
    sos_pit_online_watch_game(1);
    SetGuestPhase(SOS_ONLINE_GUEST_LEAVING, 0);
    LogLocalGame("before", now);
}

void SyncEntry(double now) {
    if (!g_entry.active()) return;
    const sos::online::Snapshot snapshot = g_service->snapshot();
    if (std::none_of(snapshot.invites.begin(), snapshot.invites.end(),
                     [](const sos::online::Invite& entry) { return entry.id == g_entry_invite; })) {
        // The service offers a held invitation again after a reconnect.
        if (g_entry_invite == g_pending_invite && snapshot.connection != sos::online::Connection::kOnline) EndEntry();
        else AbandonEntry("The invitation is no longer available.", false);
        return;
    }
    const char* failed = "Could not return to the title screen. The invitation was not accepted.";
    if (sos_pit_online_return_failed()) {
        AbandonEntry(failed, true);
        return;
    }
    const double exit_at = g_menu_exit_at.load();
    sos::online::TitleEntry::Observed seen;
    seen.at_title = g_title.at_title(now);
    seen.in_game = g_title.in_game(now);
    seen.loading = sos_pit_online_loading() != 0;
    seen.saving = runtime_savedata_writing() != 0;
    seen.returning = exit_at > g_title.seen_at() && now - exit_at < sos::online::kReturnInFlightSeconds;
    seen.now = now;
    switch (g_entry.Step(seen)) {
    case sos::online::TitleEntry::Action::kNone: break;
    case sos::online::TitleEntry::Action::kReturn:
        sos_pit_online_return_to_title();
        break;
    case sos::online::TitleEntry::Action::kReady: {
        LogLocalGame("title", now);
        const std::string invite = g_entry_invite;
        EndEntry();
        if (g_service->AcceptInvite(invite)) {
            if (invite == g_pending_invite) g_pending_accepting = true;
            SetGuestPhase(SOS_ONLINE_GUEST_JOINING, now + kJoinPhaseSeconds);
        } else {
            if (invite == g_pending_invite) ClearPendingJoin();
            SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
            Notice("Could not join The Pit session.");
        }
        break;
    }
    case sos::online::TitleEntry::Action::kFailed:
        AbandonEntry(failed, true);
        break;
    }
}

// Kept until this player is seated, so a lost connection leaves it to be offered and accepted again.
void SyncPendingJoin(double now, const sos::online::Snapshot& snapshot) {
    if (g_pending_invite.empty()) return;
    const bool connected = snapshot.connection == sos::online::Connection::kOnline;
    if (snapshot.room && snapshot.seat == 1) {
        ClearPendingJoin();
        return;
    }
    if (g_pending_accepting) {
        if (snapshot.joining) return;
        if (connected) ClearPendingJoin();
        else g_pending_accepting = false;
        return;
    }
    if (g_entry.active()) return;
    if (!connected) g_pending_online_since = -1;
    else if (g_pending_online_since < 0) g_pending_online_since = now;
    const bool offered = std::any_of(snapshot.invites.begin(), snapshot.invites.end(),
                                     [](const sos::online::Invite& entry) { return entry.id == g_pending_invite; });
    const bool missing = !offered && g_pending_online_since >= 0 && now - g_pending_online_since >= kPendingOfferSeconds;
    if (missing || now >= g_pending_deadline) {
        Notice("The invitation expired");
        ClearPendingJoin();
    } else if (offered && CanAccept(snapshot, g_pending_invite)) {
        Notice("Accepting the invitation");
        BeginEntry(g_pending_invite, now);
    }
}

void Handle(double now, const sos::online::Snapshot& snapshot, int seat, const uint8_t* data, size_t size) {
    const bool host = snapshot.seat == 0;
    if (host && seat == 1) g_peer_deadline = now + kInputDeadSeconds;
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
            if (int(state) == int(SOS_PIT_PLAYING)) g_challenge_started = true;
        }
        return;
    }
    if (pit::DecodePong(data, size, &session, &seq, &tick)) {
        if (g_service && session == WireSession(snapshot) && seq == g_ping_seq) {
            // The echoed tick is the other player's clock, which only means something on that computer.
            const double rtt = (now - g_ping_sent) * 1000.0;
            if (rtt >= 0 && rtt < 2000) g_service->SetPeerRtt(host ? 1 : 0, int(rtt));
        }
        return;
    }
}

void ReadPackets(double now, const sos::online::Snapshot& snapshot) {
    if (!g_socket) return;
    uint8_t raw[sos::peer::kMaxSealed + 1];
    uint8_t buffer[sos::peer::kMaxPlain];
    for (;;) {
        sos::online::Endpoint from;
        const size_t received = g_socket->Receive(raw, sizeof(raw), from);
        if (received == 0) break;
        const int seat = g_service ? g_service->SeatOfEndpoint(from) : -1;
        const size_t size = Unwrap(snapshot.seat, seat, sos::online::RelaySeatOf(from) >= 0, raw, received, buffer);
        if (size == 0) continue;
        if (sos::online::stream::TypeOf(buffer, size)) {
            if (snapshot.seat == 0) runtime_stream_host_packet(buffer, size);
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
    if (!g_channel.confirmed() && now >= g_next_hello) {
        g_next_hello = now + 0.25;
        SendHello(snapshot.seat != 0);
    }
    if (snapshot.seat == 0) {
        const bool ending = g_run_end.announcing();
        const int state = ending ? int(pit::kHostSessionEnded) : int(sos_pit_online_state());
        if (state != g_sent_state || now >= g_next_state) {
            g_sent_state = state;
            g_next_state = now + (ending ? kSessionEndRepeatSeconds : kPingSeconds);
            SendControl(snapshot, pit::EncodeHostState(WireSession(snapshot), ++g_host_state_seq, uint32_t(state)));
        }
    }
    if (now < g_next_ping) return;
    g_next_ping = now + kPingSeconds;
    g_ping_sent = now;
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
    LeaveRoom("relay_only");
    return false;
}

std::string StreamFailure() {
    char why[256] = {};
    runtime_stream_failure(why, sizeof(why));
    return why;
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
    SetGuestPhase(SOS_ONLINE_GUEST_CONNECTING, Now() + kJoinPhaseSeconds);
    std::printf("guest connected: the host's game stream starts seat=%d session=%08x\n", snapshot.seat, WireSession(snapshot));
}

void SyncGuestPhase(double now, const sos::online::Snapshot& snapshot) {
    const auto phase = g_guest_phase.load();
    if (phase == SOS_ONLINE_GUEST_NONE) return;
    // Nothing is joined yet: an earlier room's closing reason must not end the entry.
    if (phase == SOS_ONLINE_GUEST_LEAVING) {
        if (!g_entry.active() && g_pending_invite.empty()) SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
        return;
    }
    const bool guest = snapshot.room && snapshot.seat == 1;
    if ((!guest && !snapshot.joining && g_pending_invite.empty()) || !snapshot.closed_reason.empty()) {
        SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
        return;
    }
    if (phase == SOS_ONLINE_GUEST_CONNECTING && runtime_stream_guest_state() == RUNTIME_STREAM_LIVE) {
        {
            std::lock_guard lock(g_guest_ready_mutex);
            g_viewed_host = snapshot.room ? snapshot.room->seats[0].name : std::string("the host");
        }
        SetGuestPhase(SOS_ONLINE_GUEST_VIEWING, 0);
        std::printf("guest sees the host's game\n");
    } else if (phase != SOS_ONLINE_GUEST_VIEWING && now >= g_guest_deadline) {
        LeaveRoom("stream_timeout");
        ClearPendingJoin();
        SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
        Notice(guest ? "Could not show the host's game." : "Could not join The Pit session.");
        std::printf("guest preparation ended reason=timeout seat=%d\n", snapshot.seat);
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
    if (!EnsureChannel(snapshot, peers)) return;
    // An ending session keeps the channel to say so, and nothing else of the guest reaches the game.
    if (g_pit_left || g_run_end.announcing()) {
        ReleaseRemotePad();
        g_challengers = SOS_ONLINE_CHALLENGERS_NATIVE;
        return;
    }
    StartHostStream(snapshot);
    if (runtime_stream_host_state() == RUNTIME_STREAM_FAILED) {
        const std::string why = StreamFailure();
        Notice(("The game stream could not start: " + why).c_str());
        LeaveRoom("stream_failed");
        return;
    }
    // One native player 2 once the guest's input arrives, read exactly as a second physical controller.
    const auto view = g_remote_pad.Current(now);
    if (view.connected) {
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
                                                                 : SOS_ONLINE_CHALLENGERS_REMOTE_PENDING;
}

void GuestSession(const sos::online::Snapshot& snapshot, const std::vector<sos::online::GamePeer>& peers, bool remote) {
    if (!remote) return;
    if (!RequireDirect(snapshot, peers)) return;
    PublishRoutes(peers);
    if (!EnsureChannel(snapshot, peers)) return;
    StartGuestStream(snapshot);
    if (runtime_stream_guest_state() == RUNTIME_STREAM_FAILED) {
        const std::string why = StreamFailure();
        Notice(("The host's game could not be shown: " + why).c_str());
        std::printf("[ONLINE-STREAM] guest leaves: %s\n", why.c_str());
        RecordDeparture(SOS_ONLINE_DEPARTURE_LOST, snapshot.room ? snapshot.room->seats[0].name : std::string());
        g_guest_seated = false;
        LeaveRoom("stream_failed");
        ResetSync();
        SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
    }
}

// The host closed the session: the guest leaves its own room, so the service never reports a host that left.
void GuestSessionEnded(const sos::online::Snapshot& snapshot) {
    const std::string host = snapshot.room && !snapshot.room->seats.empty() ? snapshot.room->seats[0].name : g_guest_host_name;
    RecordDeparture(SOS_ONLINE_DEPARTURE_ENDED, host);
    g_guest_seated = false;
    LeaveRoom("session_ended");
    ResetSync();
    SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
    std::printf("[ONLINE] session ended by the host\n");
}

// A dead peer keeps its seat for as long as the service holds it, so silence ends the session here, counted for the host
// from the moment the guest takes the seat. An emptied seat is a leave the service already reported.
bool EndLostSession(double now, const sos::online::Snapshot& snapshot, bool remote) {
    const bool host = snapshot.seat == 0;
    const size_t other = host ? 1 : 0;
    if (!snapshot.room || snapshot.seat < 0 || snapshot.room->seats.size() < 2 ||
        snapshot.room->seats[other].state == sos::online::SeatState::kEmpty || (host && runtime_pad_physical_second())) {
        g_peer_deadline = -1;
        return false;
    }
    if (host && g_peer_deadline < 0) g_peer_deadline = now + sos::online::kEstablishmentBudgetSeconds + kInputDeadSeconds;
    if (!host && remote && g_stream_started) g_peer_deadline = now + sos::online::stream::kHostSilentSeconds;
    if (g_peer_deadline < 0 || now <= g_peer_deadline) return false;
    const std::string name = snapshot.room->seats[other].name;
    if (!host) {
        RecordDeparture(SOS_ONLINE_DEPARTURE_LOST, name);
        g_guest_seated = false;
        SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
    }
    LeaveRoom("peer_lost");
    ResetSync();
    Notice(("Lost contact with " + name).c_str());
    std::printf("[ONLINE] session ended: contact lost seat=%d\n", snapshot.seat);
    return true;
}

bool PitClosesPending() {
    {
        std::lock_guard pit(g_pit_mutex);
        for (const auto& request : g_pit_requests) {
            if (request[0] == "close") return true;
        }
    }
    return std::any_of(g_pit_waiting.begin(), g_pit_waiting.end(), [](const PitRequest& request) { return request.op == "close"; });
}

// Host: the guest hears the end first and leaves its own room; the host leaves when the guest is gone or after a short
// grace. A queued result always goes before the leave.
void SyncRunEnd(double now) {
    const sos::online::Snapshot snapshot = g_service->snapshot();
    sos::online::RunEnd::Observed seen;
    seen.run_closed = g_run_close_queued.exchange(false);
    seen.hosting = snapshot.room && snapshot.seat == 0;
    seen.closes_pending = PitClosesPending();
    seen.back_in_pit = g_pit_entrance || sos_pit_online_state() == SOS_PIT_SELECTING;
    seen.left_pit = g_pit_left;
    seen.guest_present = RemoteSeat(snapshot);
    seen.now = now;
    const bool waiting = g_run_end.waiting();
    switch (g_run_end.Step(seen)) {
    case sos::online::RunEnd::Action::kNone:
        if (!waiting && g_run_end.waiting() && !g_pit_left)
            std::printf("[ONLINE] run ended: the session ends when the game is back in The Pit\n");
        break;
    case sos::online::RunEnd::Action::kAnnounce:
        g_service->ExpectRoomEnd();
        g_next_state = 0;
        ReleaseRemotePad();
        std::printf("[ONLINE] telling the guest the session ends reason=%s\n", g_pit_left ? "pit_exit" : "run_end");
        break;
    case sos::online::RunEnd::Action::kLeave:
        Notice("The session ended.");
        LeaveRoom(g_pit_left ? "pit_exit" : "run_end");
        std::printf("[ONLINE] session released\n");
        break;
    }
}

void SyncGameplay(double now, const sos::online::Snapshot& snapshot, const std::vector<sos::online::GamePeer>& peers) {
    const bool host = snapshot.seat == 0;
    const bool seated = snapshot.room && snapshot.seat >= 0;
    const bool occupied = seated && RemoteSeat(snapshot) && !(host && runtime_pad_physical_second());
    const bool remote = occupied && snapshot.paths_ready;
    if (!remote) {
        if (g_stream_started || g_input_running) StopStreams();
        if (!occupied) EndChannel();
        if (host) {
            g_remote_pad.Reset();
            g_input_gate = {};
            HostSession(now, snapshot, peers, false);
        }
        if (!seated) ResetSync();
        g_challengers = host && occupied ? SOS_ONLINE_CHALLENGERS_REMOTE_PENDING : SOS_ONLINE_CHALLENGERS_NATIVE;
        g_gameplay_enabled = false;
        EndLostSession(now, snapshot, false);
        return;
    }
    if (host) {
        HostSession(now, snapshot, peers, true);
        ReadPackets(now, snapshot);
    } else {
        GuestSession(snapshot, peers, true);
        if (!g_guest_reads) ReadPackets(now, snapshot);
        DrainInbox(now, snapshot);
        if (g_host_state.load() == int(pit::kHostSessionEnded)) {
            GuestSessionEnded(snapshot);
            g_gameplay_enabled = false;
            return;
        }
    }
    if (EndLostSession(now, snapshot, true)) return;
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
    SyncPendingJoin(now, snapshot);
    SyncEntry(now);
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
    g_enabled = EnvBool("SOS_ONLINE", IniBool("online_enabled", false));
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
    g_pending_accepting = false;
    g_pending_online_since = -1;
    SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
    if (!g_enabled) {
        std::printf("Online runtime opt-in=0\n");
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
        if (at > 0 && at <= now && now - at < sos::online::kInviteHoldSeconds && !g_pending_invite.empty()) {
            g_pending_deadline = Now() + double(sos::online::kInviteHoldSeconds - (now - at));
            SetGuestPhase(SOS_ONLINE_GUEST_LEAVING, 0);
            std::printf("pending invitation from launcher\n");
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

// Every caller ends the process next: results reach the disk and the service hears it, bounded, with no thread to join.
void runtime_online_leave(void) {
    pit_telemetry_service_flush();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(kExitFlushSeconds);
    std::unique_lock<std::mutex> lock(g_mutex, std::try_to_lock);
    while (!lock.owns_lock() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        (void)lock.try_lock();
    }
    if (!lock.owns_lock() || !g_service) return;
    SendPitRequests();
    // Quitting before the join releases the host.
    if (!g_pending_invite.empty() && !g_pending_accepting) {
        g_service->DeclineInvite(g_pending_invite);
        ClearPendingJoin();
    }
    g_service->LeaveForExit(kExitFlushSeconds);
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
    SyncLocalGame(now);
    SyncSession(now);
    SendPitRequests();
    SyncRunEnd(now);
}

void runtime_online_pit_request(const char *op, const char *run, const char *outcome) {
    if (!op || !run) return;
    std::lock_guard pit(g_pit_mutex);
    if (g_pit_requests.size() < 16) g_pit_requests.push_back({op, run, outcome ? outcome : ""});
    if (std::strcmp(op, "close") == 0) {
        g_pit_entrance = false;
        g_run_close_queued = true;
    }
}

void runtime_online_pit_entrance(void) {
    g_pit_entrance = true;
}

void runtime_online_pit_exit(void) {
    g_menu_exit_at = Now();
    std::lock_guard lock(g_mutex);
    if (!g_service || g_pit_left) return;
    const sos::online::Snapshot snapshot = g_service->snapshot();
    if (snapshot.joining || snapshot.seat == 1) return;
    if (!snapshot.room) {
        if (snapshot.hosting || snapshot.creating_session) LeaveRoom("pit_exit");
        return;
    }
    g_pit_left = true;
    ReleaseRemotePad();
    g_challengers = SOS_ONLINE_CHALLENGERS_NATIVE;
    std::printf("[ONLINE] the game left The Pit: ending the session\n");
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
    if (!g_service || !invite || !*invite || g_entry.active() || !CanAccept(g_service->snapshot(), invite)) return 0;
    // A different invitation replaces the launcher's one, whose host is released.
    if (!g_pending_invite.empty() && g_pending_invite != invite) {
        g_service->DeclineInvite(g_pending_invite);
        ClearPendingJoin();
    }
    BeginEntry(invite, Now());
    return 1;
}

int runtime_online_decline_invite(const char *invite) {
    std::lock_guard lock(g_mutex);
    if (!g_service || !invite || !*invite) return 0;
    if (g_pending_invite == invite) ClearPendingJoin();
    g_service->DeclineInvite(invite);
    return 1;
}

int runtime_online_leave_session(void) {
    std::lock_guard lock(g_mutex);
    const bool pending = !g_pending_invite.empty() || g_entry.active();
    const std::string unanswered = g_entry.active() ? g_entry_invite : g_pending_accepting ? "" : g_pending_invite;
    if (!unanswered.empty() && g_service) g_service->DeclineInvite(unanswered);
    EndEntry();
    ClearPendingJoin();
    g_guest_seated = false;
    SetGuestPhase(SOS_ONLINE_GUEST_NONE, 0);
    const bool left = LeaveRoom("overlay");
    ResetSync();
    if (left || pending) std::printf("Pit session ended reason=local_leave\n");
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

int runtime_online_guest_awaiting_challenge(char *host, unsigned size) {
    if (g_guest_phase.load() != SOS_ONLINE_GUEST_VIEWING || g_challenge_started.load()) return 0;
    if (host && size) {
        std::lock_guard lock(g_guest_ready_mutex);
        std::snprintf(host, size, "%s", g_viewed_host.c_str());
    }
    return 1;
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

// The local game's own saves, including those of its return to the title, are written until the invitation is taken.
int runtime_online_saves_held(void) {
    return InSession(g_guest_phase.load()) || g_guest_seated ? 1 : 0;
}

int runtime_online_local_game_in_progress(void) {
    return g_game_in_progress.load() ? 1 : 0;
}

void runtime_online_set_local_menu(int open) {
    g_local_menu.store(open != 0);
}

}  // extern "C"

bool runtime_online_has_invites() {
    return g_has_invites.load();
}

sos::online::Snapshot runtime_online_overlay_snapshot() {
    std::lock_guard lock(g_mutex);
    return g_service ? g_service->snapshot() : sos::online::Snapshot{};
}
