// The Pit hooks this processor's build installs for each version of the game: the production installers on the verified native
// methods of both boot images, which scripts/pit_online_sites.py and scripts/pit_stats_sites.py extract. Nothing executes them.
//   crossplay_hooks FOLDER   reads FOLDER/BUILD.sites and FOLDER/BUILD.stats; exit 0 passed, 1 failed, 3 without the methods
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include "pit_telemetry.h"
#include "runtime_online.h"
#include "sos_guest_call.h"
#include "sos_pit_online.h"
#include "sos_pit_online_sites.h"
#include "sos_pit_stats.h"
#include "sos_pit_stats_sites.h"

extern "C" {
int runtime_online_play_enabled(void) { return 1; }
SosOnlineChallengers runtime_online_challengers(void) { return SOS_ONLINE_CHALLENGERS_NATIVE; }
void runtime_online_pit_exit(void) {}
void runtime_online_pit_entrance(void) {}
void pit_telemetry_cash_out(void) {}
void pit_telemetry_challenge_result(int) {}
void pit_telemetry_challenge_start(int) {}
void pit_telemetry_player_death(int, uintptr_t) {}
void pit_telemetry_player_revived(int) {}
void pit_telemetry_run_begin(const PitTelemetrySnapshot*) {}
void pit_telemetry_run_end(PitTelemetryOutcome, const PitTelemetrySnapshot*) {}
int pit_telemetry_run_open(void) { return 0; }
void pit_telemetry_score(int32_t, PitScoreSource, int64_t) {}
void pit_telemetry_set_build(const char*) {}
void pit_telemetry_set_death_tracking(int) {}
#if !defined(__x86_64__) && !defined(_M_X64)
int guest_cpu_feature(GuestFeature) { return 1; }
uintptr_t guest_host_function(const void* function, const char*) { return reinterpret_cast<uintptr_t>(function); }
void guest_cpu_invalidate_code(uint64_t, uint64_t) {}
uint64_t guest_call(uintptr_t, const uint64_t*, unsigned) { return 0; }
uint64_t guest_call_full(uintptr_t, const uint64_t*, unsigned, const uint64_t*, unsigned, uint64_t[2]) { return 0; }
#endif
}

namespace {

constexpr size_t kPage = 65536;
int checks, failures;

void Check(bool ok, const std::string& what) {
    ++checks;
    if (ok) return;
    ++failures;
    std::printf("[fail] %s\n", what.c_str());
}

// The address space of one boot image, of which only the pages in use exist.
class Image {
public:
    explicit Image(size_t size) : size_(size) {
#ifdef _WIN32
        base_ = static_cast<uint8_t*>(VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS));
#else
        void* base = mmap(nullptr, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        base_ = base == MAP_FAILED ? nullptr : static_cast<uint8_t*>(base);
#endif
    }
    ~Image() {
        if (!base_) return;
#ifdef _WIN32
        VirtualFree(base_, 0, MEM_RELEASE);
#else
        munmap(base_, size_);
#endif
    }
    Image(const Image&) = delete;
    uint8_t* Use(size_t begin, size_t length) {
        const size_t first = begin & ~(kPage - 1), last = (begin + length + kPage - 1) & ~(kPage - 1);
        if (!base_ || last > size_) return nullptr;
#ifdef _WIN32
        if (!VirtualAlloc(base_ + first, last - first, MEM_COMMIT, PAGE_EXECUTE_READWRITE)) return nullptr;
#else
        if (mprotect(base_ + first, last - first, PROT_READ | PROT_WRITE)) return nullptr;
#endif
        return base_ + begin;
    }
    uint8_t* data() const { return base_; }

private:
    uint8_t* base_ = nullptr;
    size_t size_;
};

using Install = int (*)(uint8_t*, uint64_t, const char*, uint8_t*, size_t, char*, size_t);

struct Game {
    std::string build;
    uint64_t image_size;
    std::vector<SosCheatSite> sites;
    std::vector<SosCheatRange> methods;  // in the order of the file
    std::vector<char> code;
};

// The hooks the installer writes into `game` when the loader names it `key` with an image of `size` bytes.
int InstalledAs(const Game& game, const std::string& key, uint64_t size, Install install, size_t stub_bytes, const std::string& what) {
    const size_t stubs_at = (size_t(game.image_size > size ? game.image_size : size) + 2 * kPage - 1) & ~(kPage - 1);
    Image image(stubs_at + 2 * kPage);
    size_t read = 0;
    for (const SosCheatRange& method : game.methods) {
        uint8_t* at = image.Use(method.begin, method.end - method.begin);
        if (!at || read + (method.end - method.begin) > game.code.size()) {
            Check(false, what + ": the methods do not fit");
            return -1;
        }
        std::memcpy(at, game.code.data() + read, method.end - method.begin);
        read += method.end - method.begin;
    }
    uint8_t* stubs = image.Use(stubs_at, stub_bytes);
    if (!stubs) {
        Check(false, what + ": no room for the stubs");
        return -1;
    }
    char message[160] = {};
    const int hooks = install(image.data(), size, key.c_str(), stubs, stub_bytes, message, sizeof(message));
    size_t written = 0, intact = 0;
    for (const SosCheatSite& site : game.sites) {
        written += image.data()[site.rva] == 0xe9;
        intact += std::memcmp(image.data() + site.rva, site.original, site.length) == 0;
    }
    if (hooks > 0) Check(written == game.sites.size(), what + ": every hook is written");
    else Check(intact == game.sites.size(), what + ": a refused game stays untouched");
    return hooks;
}

template <typename Build>
std::vector<Game> Load(const std::string& folder, const char* extension, const Build* const (&builds)[2]) {
    std::vector<Game> games;
    for (const Build* build : builds) {
        Game game{build->build, build->image_size, {std::begin(build->sites), std::end(build->sites)}, {}, {}};
        for (const SosCheatSite& site : game.sites) game.methods.push_back(site.method);
        if constexpr (requires { build->functions; }) {
            for (const auto& function : build->functions) game.methods.push_back({function.begin, function.end});
        }
        std::ifstream input(folder + "/" + game.build + extension, std::ios::binary);
        if (!input) return {};
        game.code.assign(std::istreambuf_iterator<char>(input), {});
        games.push_back(std::move(game));
    }
    return games;
}

void Test(const std::vector<Game>& games, const char* name, Install install, size_t stub_bytes) {
    for (size_t i = 0; i < games.size(); ++i) {
        const Game &own = games[i], &other = games[1 - i];
        const std::string what = own.build.substr(own.build.size() - 4) + ": " + name;
        const int hooks = InstalledAs(own, own.build, own.image_size, install, stub_bytes, what);
        Check(hooks == int(own.sites.size()), what + " installs its own hooks (" + std::to_string(hooks) + ")");
        Check(InstalledAs(own, other.build, own.image_size, install, stub_bytes, what) == 0, what + " refuses the other version's name");
        Check(InstalledAs(own, other.build, other.image_size, install, stub_bytes, what) == 0, what + " refuses the other version's hooks");
        Check(InstalledAs(own, "CUSA57767-9.99", own.image_size, install, stub_bytes, what) == 0, what + " refuses an unknown version");
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const std::vector<Game> online = Load(argv[1], ".sites", kPitOnlineBuilds), stats = Load(argv[1], ".stats", kPitStatsBuilds);
    if (online.empty() || stats.empty()) {
        std::printf("no native methods of both game versions\n");
        return 3;
    }
    Test(online, "the online Pit", sos_pit_online_install, SOS_PIT_ONLINE_STUB_BYTES);
    Test(stats, "the Pit statistics", sos_pit_stats_install, SOS_PIT_STATS_STUB_BYTES);
    std::printf("hooks: %d of %d checks passed; %zu and %zu hooks per version\n", checks - failures, checks, online[0].sites.size(), stats[0].sites.size());
    return failures ? 1 : 0;
}
