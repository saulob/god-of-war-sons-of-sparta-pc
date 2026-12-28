#include "runtime_mods.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "mods.h"
#include "runtime_cheats.h"
#include "sos_mod_api.h"
#include "utf8.h"

namespace {

constexpr size_t kStubAlignment = 16;
constexpr size_t kLineBytes = 1024;
constexpr size_t kLines = 8192;  // a power of two; loading a save can bring thousands of lines at once
constexpr size_t kMostNotices = 8;
constexpr auto kNoticeGap = std::chrono::seconds(8);
constexpr auto kWriterPause = std::chrono::milliseconds(20);

// Everything a mod holds a pointer to: made before it starts and kept until the process ends.
struct LoadedMod {
    SosModHost host{};  // first, so a host is its LoadedMod
    sos::Mod mod;
    std::string folder;
    std::vector<std::string> values;  // of mod.options
};

std::vector<std::unique_ptr<LoadedMod>> g_mods;
std::string g_save_dir;

// Lines and notices of the mods, written by one thread. Hooks run on the game's threads, which its garbage collector may stop
// at any point, so putting one in takes no lock: a full queue drops the line.
struct Line {
    std::atomic<size_t> turn;
    const LoadedMod* from;
    bool notice;
    char text[kLineBytes];
};
std::unique_ptr<Line[]> g_lines;
std::atomic<size_t> g_next{0};
std::atomic<uint32_t> g_dropped{0};
std::mutex g_notice_mutex;
std::deque<std::string> g_notices;

const LoadedMod* ModOf(const SosModHost* host) { return reinterpret_cast<const LoadedMod*>(host); }

void Put(const SosModHost* host, const char* text, bool notice) {
    if (!host || !text || !g_lines) return;
    size_t at = g_next.load(std::memory_order_relaxed);
    for (;;) {
        Line& line = g_lines[at & (kLines - 1)];
        const auto ahead = static_cast<ptrdiff_t>(line.turn.load(std::memory_order_acquire) - at);
        if (ahead < 0) {
            g_dropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (ahead > 0) {
            at = g_next.load(std::memory_order_relaxed);
            continue;
        }
        if (!g_next.compare_exchange_weak(at, at + 1, std::memory_order_relaxed)) continue;
        line.from = ModOf(host);
        line.notice = notice;
        const size_t length = strnlen(text, kLineBytes - 1);
        std::memcpy(line.text, text, length);
        line.text[length] = 0;
        line.turn.store(at + 1, std::memory_order_release);
        return;
    }
}

void ShowNotice(std::string text) {
    const std::scoped_lock lock{g_notice_mutex};
    if (g_notices.size() < kMostNotices) g_notices.push_back(std::move(text));
}

void PrintLine(const LoadedMod& mod, std::string text) {
    std::replace_if(text.begin(), text.end(), [](unsigned char c) { return c < 0x20; }, ' ');
    std::printf("Mod %s: %s\n", mod.mod.id.c_str(), text.c_str());
}

void WriteLines() {
    for (size_t head = 0;;) {
        bool wrote = false;
        for (;; ++head) {
            Line& line = g_lines[head & (kLines - 1)];
            if (line.turn.load(std::memory_order_acquire) != head + 1) break;
            std::string text = line.text;
            const LoadedMod& mod = *line.from;
            const bool notice = line.notice;
            line.turn.store(head + kLines, std::memory_order_release);
            PrintLine(mod, notice ? "notice: " + text : text);
            if (notice) ShowNotice(std::move(text));
            wrote = true;
        }
        if (const uint32_t dropped = g_dropped.exchange(0, std::memory_order_relaxed)) {
            std::printf("Mods: %u lines lost, the queue was full\n", dropped);
            wrote = true;
        }
        if (wrote) std::fflush(stdout);
        std::this_thread::sleep_for(kWriterPause);
    }
}

const char* HostOption(const SosModHost* host, const char* key) {
    if (!host || !key) return nullptr;
    const LoadedMod& mod = *ModOf(host);
    const sos::ModOption* option = mod.mod.FindOption(key);
    return option ? mod.values[size_t(option - mod.mod.options.data())].c_str() : nullptr;
}
void HostLog(const SosModHost* host, const char* text) { Put(host, text, false); }
void HostNotice(const SosModHost* host, const char* text) { Put(host, text, true); }
void HostMarkModified(const SosModHost*) { runtime_cheats_note_item(); }

size_t StubRoom(const sos::Mod& mod) { return (mod.stub_bytes + kStubAlignment - 1) / kStubAlignment * kStubAlignment; }

// SOS_MODS=id,id turns exactly these on for one run, whatever the launcher saved (SOS_MODS=none: no mods).
bool Asked(const char* list, const std::string& id) {
    for (std::string_view rest(list); !rest.empty();) {
        const size_t comma = rest.find(',');
        if (rest.substr(0, comma) == id) return true;
        rest = comma == std::string_view::npos ? std::string_view() : rest.substr(comma + 1);
    }
    return false;
}

void TurnOnlineOff() {
#ifdef _WIN32
    _putenv_s("SOS_ONLINE", "0");
#else
    setenv("SOS_ONLINE", "0", 1);
#endif
}

void TurnedAway(const sos::Mod& mod, const std::string& problem) {
    std::printf("Mods: %s is off: %s\n", mod.id.c_str(), problem.c_str());
    ShowNotice(mod.name + " is off\n" + problem);
}

SosModStart LoadStart(const sos::Mod& mod, std::string& why) {
#ifdef _WIN32
    // Its own folder and the system's: never the current folder or PATH.
    const HMODULE library = LoadLibraryExW(mod.library.c_str(), nullptr,
                                           LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!library) {
        why = "its library could not be loaded, Windows error " + std::to_string(GetLastError());
        return nullptr;
    }
    const auto start = reinterpret_cast<SosModStart>(reinterpret_cast<void*>(GetProcAddress(library, SOS_MOD_START_NAME)));
    if (!start) why = "its library has no " SOS_MOD_START_NAME;
    return start;
#else
    (void)mod;
    why = "mods are available on Windows only";
    return nullptr;
#endif
}

} // namespace

extern "C" size_t runtime_mods_select(const char* user_dir, const char* build_key, char* save_dir, size_t save_dir_size) {
    const std::filesystem::path user = sos::PathFromUtf8(user_dir ? user_dir : "user");
    const std::vector<sos::Mod> found = sos::FindMods(sos::ModsDirectory());
    const sos::ModSettings settings(user);
    const char* asked = std::getenv("SOS_MODS");
    std::string own;  // the mods with saves of their own: each combination has its folder, so none meets saves made without it
    for (const sos::Mod& mod : found) {
        if (asked ? !Asked(asked, mod.id) : !settings.IsOn(mod.id)) continue;
        std::string problem = mod.problem;
        if (problem.empty() && !mod.Supports(build_key ? build_key : "")) problem = "It does not support this game version.";
        if (!problem.empty()) {
            TurnedAway(mod, problem);
            continue;
        }
        auto loaded = std::make_unique<LoadedMod>();
        loaded->mod = mod;
        loaded->folder = sos::Utf8(mod.folder);
        for (const sos::ModOption& option : mod.options) loaded->values.push_back(settings.Get(mod, option));
        if (mod.own_saves) own += (own.empty() ? "" : "+") + mod.id;
        g_mods.push_back(std::move(loaded));
    }
    // SOS_MOD_SAVES=user keeps the saves in the user folder, for a run that already has a folder of its own (--user).
    const char* saves = std::getenv("SOS_MOD_SAVES");
    if (!own.empty() && !(saves && std::strcmp(saves, "user") == 0)) {
        const std::filesystem::path folder = user / "mods" / own;
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        const std::string text = sos::Utf8(folder);
        if (error || text.size() >= save_dir_size) {
            // Never on the normal saves.
            std::erase_if(g_mods, [](const std::unique_ptr<LoadedMod>& loaded) {
                if (loaded->mod.own_saves) TurnedAway(loaded->mod, "Its save folder could not be made.");
                return loaded->mod.own_saves;
            });
        } else {
            std::snprintf(save_dir, save_dir_size, "%s", text.c_str());
        }
    }
    g_save_dir = save_dir;
    size_t room = 0;
    bool gameplay = false;
    for (const std::unique_ptr<LoadedMod>& loaded : g_mods) {
        room += StubRoom(loaded->mod);
        gameplay = gameplay || loaded->mod.gameplay;
    }
    if (gameplay) TurnOnlineOff();
    if (!g_mods.empty()) std::printf("Mods: %zu on, saves in %s%s\n", g_mods.size(), save_dir, gameplay ? ", Online Play off" : "");
    return room;
}

extern "C" int runtime_mods_start(uint8_t* image, uint64_t size, const char* build_key, uint8_t* stubs, size_t stubs_size,
                                  char* message, size_t message_size) {
    if (g_mods.empty()) return 0;
    g_lines = std::make_unique<Line[]>(kLines);
    for (size_t i = 0; i < kLines; ++i) g_lines[i].turn.store(i, std::memory_order_relaxed);
    std::thread(WriteLines).detach();
    int on = 0;
    size_t used = 0;
    for (const std::unique_ptr<LoadedMod>& loaded : g_mods) {
        const sos::Mod& mod = loaded->mod;
        const size_t room = StubRoom(mod);
        char text[512] = "";
        std::string why;
        int hooks = 0;
        if (used + room > stubs_size) {
            why = "no room for its hooks";
        } else if (const SosModStart start = LoadStart(mod, why)) {
            SosModHost& host = loaded->host;
            host.api_version = SOS_MOD_API_VERSION;
            host.struct_size = sizeof(SosModHost);
            host.mod_id = mod.id.c_str();
            host.port_version = SOS_PORT_VERSION;
            host.build_key = build_key;
            host.image = image;
            host.image_size = size;
            host.stubs = stubs + used;
            host.stubs_size = mod.stub_bytes;
            host.mod_dir = loaded->folder.c_str();
            host.save_dir = g_save_dir.c_str();
            host.option = HostOption;
            host.log = HostLog;
            host.notice = HostNotice;
            host.mark_modified = HostMarkModified;
            hooks = start(&host, text, sizeof(text));
            text[sizeof(text) - 1] = 0;
            why = text;
        }
        used += room;
        std::printf("Mods: %s %s is %s: %s\n", mod.id.c_str(), mod.version.c_str(), hooks > 0 ? "on" : "off", why.c_str());
        if (hooks < 0) {
            std::snprintf(message, message_size, "The mod %s could not be undone: %s", mod.name.c_str(), why.c_str());
            return -1;
        }
        if (hooks) {
            ++on;
            if (mod.gameplay) runtime_cheats_note_gameplay_mod();
        } else ShowNotice(mod.name + " is off, this is the normal game\n" + why);
    }
    return on;
}

extern "C" int runtime_mods_take_notice(char* out, size_t size) {
    static std::chrono::steady_clock::time_point next;
    const auto now = std::chrono::steady_clock::now();
    const std::scoped_lock lock{g_notice_mutex};
    if (g_notices.empty() || now < next || !out || !size) return 0;
    std::snprintf(out, size, "%s", g_notices.front().c_str());
    g_notices.pop_front();
    next = now + kNoticeGap;
    return 1;
}
