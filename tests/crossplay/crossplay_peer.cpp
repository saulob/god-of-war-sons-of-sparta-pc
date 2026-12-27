// One headless player of the crossplay suite: the game process's online runtime, sealed channel, game stream, H.264 codecs and
// Leaderboards delivery from the production sources, configured only by the sons_of_sparta.ini of its folder. The game is a
// numbered test picture, a tone and a scripted pad. Commands arrive on stdin; "@{...}" state lines leave on stdout.
#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#endif

#include <cmath>
#include <cstdarg>
#include <iostream>
#include <sstream>

#include "../../src/runtime_online.cpp"

#include "crossplay_pad.h"
#include "dcp_stream.h"
#include "dcp_stream_wait.h"
#include "runtime_cheats.h"
#include "sos_skip_dialogue.h"
#include "trophies/trophy_runtime.h"

namespace {

constexpr uint32_t kSourceWidth = 640, kSourceHeight = 360;
constexpr int kBlock = 32;
constexpr double kTone = 480.0;
constexpr int kRate = 48000;

std::atomic<int> pit_state{SOS_PIT_INACTIVE};
std::atomic<uint32_t> title_ticks{0};
std::atomic<bool> at_title{true}, return_asked{false}, stopping{false};
std::atomic<bool> loading{false};
std::string user_folder;

std::mutex command_mutex;
std::deque<std::string> commands;

struct Heard {
    std::mutex mutex;
    uint64_t frames = 0, loud = 0, rising = 0;
    int16_t last = 0;
} heard;

struct Watched {
    uint64_t serial = 0, pictures = 0, backwards = 0;
    int index = -1, echo = 0, width = 0, height = 0;
} watched;

uint32_t frame_index = 0;
std::vector<std::string> notices;

// A gradient with the frame number in 16 blocks of the first row and the second player's buttons in 16 blocks of the next.
void Draw(std::vector<uint8_t>& bgra, uint32_t width, uint32_t height, uint32_t index, uint32_t buttons) {
    bgra.resize(size_t(width) * height * 4);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            uint8_t* p = &bgra[(size_t(y) * width + x) * 4];
            const uint32_t bits = y < kBlock ? index : buttons;
            const bool marked = y < 2 * kBlock && x < 16 * kBlock;
            const uint8_t level = marked ? ((bits >> (x / kBlock)) & 1u ? 245 : 12) : uint8_t(60 + (x + index * 3) % 120);
            p[0] = p[1] = p[2] = level;
            p[3] = 255;
        }
    }
}

int ReadRow(const DcpStream::Picture& picture, int row) {
    if (picture.width < 16 * kBlock || picture.height < 2 * kBlock) return -1;
    int value = 0;
    for (int bit = 0; bit < 16; ++bit) {
        const size_t at = (size_t(row * kBlock + kBlock / 2) * size_t(picture.width) + size_t(bit * kBlock + kBlock / 2)) * 4;
        if (picture.bgra[at + 1] > 128) value |= 1 << bit;
    }
    return value;
}

void PlayTone() {
    std::vector<int16_t> chunk(256 * 2);
    uint64_t at = 0;
    double next = Now();
    while (!stopping) {
        for (size_t i = 0; i < 256; ++i, ++at) {
            chunk[i * 2] = int16_t(8000.0 * std::sin(2.0 * 3.14159265358979 * kTone * double(at) / kRate));
            chunk[i * 2 + 1] = int16_t(-chunk[i * 2]);
        }
        if (runtime_stream_audio_wanted()) runtime_stream_audio(0, chunk.data(), 256);
        next += 256.0 / kRate;
        if (const double wait = next - Now(); wait > 0) std::this_thread::sleep_for(std::chrono::duration<double>(wait));
        else next = Now();
    }
}

std::string Quoted(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') out += '\\';
        out += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
    }
    return out + '"';
}

template <typename List, typename Row>
std::string Rows(const List& list, Row row) {
    std::string out = "[";
    for (const auto& entry : list) out += (out.size() > 1 ? "," : "") + row(entry);
    return out + "]";
}

const char* PathName(sos::online::PeerPath path) {
    switch (path) {
    case sos::online::PeerPath::kDirect: return "direct";
    case sos::online::PeerPath::kRelay: return "relay";
    default: return "pending";
    }
}

void Report() {
    const sos::online::Snapshot s = runtime_online_overlay_snapshot();
    std::ostringstream out;
    out << "@{\"time\":" << uint64_t(Now() * 1000) << ",\"active\":" << runtime_online_active() << ",\"enabled\":" << runtime_online_play_enabled()
        << ",\"online\":" << runtime_online_status() << ",\"name\":" << Quoted(g_name) << ",\"port\":" << (g_socket ? g_socket->bound_port() : 0)
        << ",\"code\":" << Quoted(s.friend_code);
    out << ",\"friends\":" << Rows(s.friends, [](const auto& f) {
        return "{\"player\":" + Quoted(f.player) + ",\"online\":" + (f.online ? "1" : "0") + ",\"compatible\":" + (f.compatible ? "1" : "0") +
               ",\"image\":" + Quoted(f.image) + ",\"platform\":" + Quoted(f.platform) + "}";
    });
    out << ",\"lobby\":" << Rows(s.lobby, [](const auto& f) { return Quoted(f.name); });
    out << ",\"incoming\":" << Rows(s.incoming, [](const auto& r) { return Quoted(r.player); });
    out << ",\"invites\":" << Rows(s.invites, [](const auto& i) { return Quoted(i.host_name); });
    out << ",\"seat\":" << s.seat << ",\"players\":" << (s.room ? s.room->players : 0) << ",\"reconnecting\":" << s.reconnecting
        << ",\"paths\":" << Rows(s.peers, [](const auto& p) { return Quoted(PathName(p.path)); })
        << ",\"paths_ready\":" << s.paths_ready << ",\"ping\":" << runtime_online_peer_ping_ms();
    char host[96] = {};
    unsigned id = 0;
    out << ",\"can_invite\":" << runtime_online_can_invite() << ",\"phase\":" << runtime_online_guest_phase()
        << ",\"challengers\":" << runtime_online_challengers() << ",\"host_state\":" << runtime_online_host_state()
        << ",\"departure\":" << runtime_online_departure(host, sizeof(host), &id) << ",\"saves_held\":" << runtime_online_saves_held();
    const auto channel = g_channel.stats();
    out << ",\"sealed\":" << channel.sealed << ",\"opened\":" << channel.opened;
    out << ",\"host_stream\":" << runtime_stream_host_state() << ",\"guest_stream\":" << runtime_stream_guest_state()
        << ",\"sent_index\":" << frame_index << ",\"pictures\":" << watched.pictures << ",\"index\":" << watched.index
        << ",\"backwards\":" << watched.backwards << ",\"echo\":" << watched.echo << ",\"width\":" << watched.width << ",\"height\":" << watched.height;
    {
        std::lock_guard lock(heard.mutex);
        out << ",\"audio_frames\":" << heard.frames << ",\"audio_loud\":" << heard.loud << ",\"audio_rising\":" << heard.rising;
    }
    RuntimePadState second{};
    const int read = crossplay_game_reads_second(&second);
    out << ",\"second\":" << read << ",\"second_buttons\":" << second.buttons << ",\"second_x\":" << int(second.left_x)
        << ",\"second_r2\":" << int(second.r2);
    out << ",\"notices\":" << Rows(notices, [](const std::string& n) { return Quoted(n); }) << "}\n";
    const std::string line = out.str();
    std::fwrite(line.data(), 1, line.size(), stdout);
    std::fflush(stdout);
}

PitTelemetrySnapshot RunSnapshot(int64_t score, int32_t combat_ms) {
    PitTelemetrySnapshot snapshot{};
    snapshot.coop = 1;
    snapshot.score = score;
    snapshot.high_score = 0;
    snapshot.combat_ms = combat_ms;
    snapshot.agonies_known = snapshot.upgrades_known = 1;
    return snapshot;
}

// Friend commands go to the service of this process; the launcher's Online page makes the same calls.
void Execute(const std::string& line) {
    std::istringstream in(line);
    std::string verb, argument;
    in >> verb >> argument;
    int done = 1;
    if (verb == "pit") {
        pit_state = argument == "selecting" ? SOS_PIT_SELECTING : argument == "playing" ? SOS_PIT_PLAYING : SOS_PIT_INACTIVE;
    } else if (verb == "add") {
        std::lock_guard lock(g_mutex);
        done = g_service && g_service->AddFriend(argument) == sos::online::FriendRequestResult::kSent;
    } else if (verb == "befriend") {
        std::lock_guard lock(g_mutex);
        if (g_service) g_service->AcceptFriend(argument);
    } else if (verb == "refresh") {
        std::lock_guard lock(g_mutex);
        if (g_service) g_service->RefreshLobbyNow();
    } else if (verb == "invite") {
        done = runtime_online_invite(argument.c_str());
    } else if (verb == "accept" || verb == "decline") {
        const sos::online::Snapshot s = runtime_online_overlay_snapshot();
        done = !s.invites.empty() && (verb == "accept" ? runtime_online_accept_invite(s.invites.front().id.c_str())
                                                       : runtime_online_decline_invite(s.invites.front().id.c_str()));
    } else if (verb == "leave") {
        done = runtime_online_leave_session();
    } else if (verb == "acknowledge") {
        char host[96] = {};
        unsigned id = 0;
        runtime_online_departure(host, sizeof(host), &id);
        runtime_online_acknowledge_departure(id);
    } else if (verb == "pad") {
        unsigned buttons = 0;
        int x = 128, r2 = 0;
        std::sscanf(line.c_str(), "pad %u %d %d", &buttons, &x, &r2);
        crossplay_hold(buttons, x, r2);
    } else if (verb == "gamepad") {
        done = crossplay_gamepad(argument == "down");
    } else if (verb == "menu") {
        runtime_online_set_local_menu(argument == "open");
    } else if (verb == "play") {
        at_title = argument != "game";
    } else if (verb == "loading") {
        loading = argument == "on";
    } else if (verb == "background") {
        runtime_online_pump();
    } else if (verb == "run") {
        if (argument == "begin") {
            const PitTelemetrySnapshot start = RunSnapshot(0, 0);
            pit_telemetry_run_begin(&start);
        } else {
            const PitTelemetrySnapshot end = RunSnapshot(4200, 900);
            pit_telemetry_run_end(argument == "clear" ? PIT_OUTCOME_CLEAR : PIT_OUTCOME_DEFEAT, &end);
        }
    } else if (verb == "entrance") {
        runtime_online_pit_entrance();
    } else if (verb == "exit") {
        runtime_online_leave();
        stopping = true;
    } else {
        done = 0;
    }
    std::printf("!%s %d\n", line.c_str(), done);
}

}  // namespace

extern "C" {
SosPitOnlineState sos_pit_online_state(void) { return SosPitOnlineState(pit_state.load()); }
uint32_t sos_pit_online_title_ticks(void) { return title_ticks.load(); }
void sos_pit_online_watch_game(int) {}
int sos_pit_online_loading(void) { return loading; }
void sos_pit_online_return_to_title(void) { return_asked = true; }
int sos_pit_online_return_failed(void) { return 0; }
int runtime_savedata_writing(void) { return 0; }
void runtime_memory_usage(uint64_t* direct, uint64_t* flexible) { *direct = *flexible = 0; }
const char* runtime_file_user_dir(void) { return user_folder.c_str(); }
void runtime_integrity_frame(void) {}
int runtime_integrity_pit(int* preexisting) {
    if (preexisting) *preexisting = 0;
    return 0;
}
int runtime_integrity_current(void) { return 0; }
void runtime_integrity_pit_run_ended(int, int) {}
int runtime_cheats_used(void) { return 0; }
int runtime_cheats_gameplay_active(void) { return 0; }
unsigned sos_skip_dialogue_uses(void) { return 0; }
void trophy_runtime_set_unlock_listener(TrophyRuntimeUnlockListener) {}
int trophy_runtime_set_info(char*, unsigned, int32_t*) { return 0; }
void runtime_audio_viewer_open(void) {}
void runtime_audio_viewer_close(void) {}
void runtime_audio_viewer_put(const int16_t* stereo, uint32_t frames) {
    std::lock_guard lock(heard.mutex);
    for (uint32_t i = 0; i < frames; ++i) {
        const int16_t left = stereo[i * 2];
        heard.loud += left > 500 || left < -500;
        heard.rising += heard.last < 0 && left >= 0;
        heard.last = left;
    }
    heard.frames += frames;
}
uintptr_t runtime_lookup(const RuntimeExport* table, size_t count, const char* name) {
    for (size_t i = 0; i < count; ++i) {
        if (!std::strcmp(table[i].name, name)) return reinterpret_cast<uintptr_t>(table[i].function);
    }
    return 0;
}
int runtime_log_printf(const char* format, ...) {
    va_list args;
    va_start(args, format);
    const int written = std::vprintf(format, args);
    va_end(args);
    return written;
}
}

int main(int argc, char** argv) {
    if (argc < 4) {
        std::printf("usage: crossplay_peer FOLDER BUILD SECONDS\n");
        return 2;
    }
    // _IOLBF is full buffering on Windows: a program that hangs would show none of its lines.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
    std::puts("@up");  // machines.mjs: no shell says it on Windows
#endif
    const std::string folder = argv[1], build = argv[2];
    const double deadline = Now() + std::atof(argv[3]);
    const std::string settings = folder + "/sons_of_sparta.ini";
    user_folder = folder + "/user";
    crossplay_pad_start();
    loading = std::getenv("SOS_CROSSPLAY_LOADING") != nullptr;
#ifdef _WIN32
    // The same socket bound to 127.0.0.1 only: a test program listening on every address raises a firewall prompt.
    g_socket = std::make_unique<sos::online::OnlineGameSocket>();
    // The settings' own port first: the default range has fewer ports than the suite has peers.
    g_settings_file = settings;
    const uint16_t port = uint16_t(std::atoi(IniValue("online_udp_port", "0").c_str()));
    if ((!port || !g_socket->Open({port}, true)) && !g_socket->Open(GamePorts(), true)) return 3;
#endif
    runtime_online_configure(settings.c_str(), user_folder.c_str(), build.c_str());
    pit_telemetry_service_start(settings.c_str(), user_folder.c_str(), build.c_str());
    pit_telemetry_set_build(build.c_str());

    std::thread([] {
        std::string line;
        while (std::getline(std::cin, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            std::lock_guard lock(command_mutex);
            if (!line.empty()) commands.push_back(line);
        }
        stopping = true;
    }).detach();
    std::thread tone(PlayTone);

    DcpStream::Waiter waiter;
    std::vector<uint8_t> pixels;
    double next = Now(), next_report = 0, title_at = -1;
    while (!stopping && Now() < deadline) {
        const double now = Now();
        std::deque<std::string> taken;
        {
            std::lock_guard lock(command_mutex);
            taken.swap(commands);
        }
        for (const std::string& line : taken) Execute(line);
        if (at_title) ++title_ticks;
        if (return_asked.exchange(false)) {
            runtime_online_pit_exit();
            title_at = now + 0.3;
        }
        if (title_at > 0 && now >= title_at) {
            title_at = -1;
            at_title = true;
        }
        sos::local_game::frames.fetch_add(1);
        runtime_online_pump();
        char notice[192];
        while (runtime_online_take_notice(notice, sizeof(notice))) notices.push_back(notice);

        if (DcpStream::HostWantsFrame()) {
            uint32_t width = 0, height = 0;
            DcpStream::HostNoteSource(kSourceWidth, kSourceHeight);
            DcpStream::HostCaptureSize(width, height);
            RuntimePadState second{};
            crossplay_game_reads_second(&second);
            Draw(pixels, width, height, ++frame_index & 0xffff, second.buttons);
            DcpStream::HostNoteOffer(true);
            DcpStream::HostSubmitFrame(pixels.data(), width, height, width * 4);
        }
        if (const auto picture = DcpStream::GuestPicture(); picture && picture->serial != watched.serial) {
            watched.serial = picture->serial;
            const int index = ReadRow(*picture, 0);
            watched.backwards += index <= watched.index && watched.pictures > 0;
            watched.index = index;
            watched.echo = ReadRow(*picture, 1);
            watched.width = picture->width;
            watched.height = picture->height;
            ++watched.pictures;
            sos::local_game::host_pictures.fetch_add(1);
        }
        if (now >= next_report) {
            next_report = now + 0.1;
            Report();
        }
        next += 1.0 / 60.0;
        if (const double wait = next - Now(); wait > 0) waiter.SleepFor(wait);
        else next = Now();
    }
    const bool late = !stopping;
    stopping = true;
    tone.join();
    std::printf("%s\n", late ? "peer: the time limit ended it" : "peer: ended");
    std::fflush(stdout);
    std::_Exit(late ? 4 : 0);
}
