// The Pit statistics detours on the real method bytes of CUSA57767 1.00 and 1.01 (scripts/pit_stats_sites.py --fixtures):
// fingerprints, rollback, the stolen prologues executed with their own stack, the score call sites told apart by their
// return address, and the runs pit_telemetry.c records from fake native state. argv[1] holds the fixtures.
#include <windows.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "pit_telemetry.h"
#include "sos_pit_stats.h"
#include "sos_pit_stats_sites.h"

namespace {

int checks;
int fail_write_at = -1, writes;
std::vector<PitTelemetryRun> finished;
int ids;
uint64_t clock_ms = 10'000;
int pit_exits;
size_t results_at_exit;

void Check(bool ok, const char* what) {
    ++checks;
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        std::exit(1);
    }
}

void NewId(char out[PIT_TELEMETRY_ID]) { std::snprintf(out, PIT_TELEMETRY_ID, "%032x", ++ids); }
void Finished(const PitTelemetryRun* run) { finished.push_back(*run); }
int Zero() { return 0; }
unsigned NoSkips() { return 0; }
int Clean(int* preexisting) {
    *preexisting = 0;
    return 0;
}
uint64_t Clock() { return clock_ms; }

// The fake game state the hooks read, laid out at the offsets the table verified.
struct Native {
    alignas(16) std::array<uint8_t, 0x200> klass{};
    alignas(16) std::array<uint8_t, 0x200> statics{};
    alignas(16) std::array<uint8_t, 0x40> save{};
    alignas(16) std::array<uint8_t, 0x40> list{};
    alignas(16) std::array<uint8_t, 0x60> array{};
    alignas(16) std::array<std::array<uint8_t, 0x40>, 2> agonies{};
    alignas(16) std::array<uint8_t, 0x40> challenge{};
    alignas(16) std::array<uint8_t, 0x40> upgrade_data{};
    alignas(16) std::array<uint8_t, 0x40> upgrade_list{};
    alignas(16) std::array<uint8_t, 0x60> upgrade_array{};
    alignas(16) std::array<std::array<uint8_t, 0x20>, 2> upgrade_entries{};
    alignas(16) std::array<uint8_t, 0x40> players{};
    alignas(16) std::array<uint8_t, 0x40> player_array{};
    alignas(16) std::array<std::array<uint8_t, 0x40>, 2> instances{};
    alignas(16) std::array<std::array<uint8_t, 0x20>, 3> pawns{};
    alignas(16) std::array<std::array<uint8_t, 0x80>, 3> characters{};
    alignas(16) std::array<uint8_t, 0x100> revive_point{};
};

template <typename T> void Put(uint8_t* at, T value) { std::memcpy(at, &value, sizeof(value)); }

void Fill(Native& n, const SosPitStatsBuild& b, int coop, int32_t score) {
    Put<uint32_t>(n.klass.data() + 0xe0, 1);
    Put<uintptr_t>(n.klass.data() + 0xb8, reinterpret_cast<uintptr_t>(n.statics.data()));
    uint8_t* s = n.statics.data();
    s[b.statics[PIT_STATIC_IS_PIT_MODE]] = 1;
    s[b.statics[PIT_STATIC_IS_COOP_ACTIVE]] = uint8_t(coop);
    Put<int32_t>(s + b.statics[PIT_STATIC_CURRENT_RUN_SCORE], score);
    Put<float>(s + b.statics[PIT_STATIC_CURRENT_RUN_TIME], 75.5f);
    Put<uintptr_t>(s + b.statics[PIT_STATIC_GENERAL_SAVE_DATA], reinterpret_cast<uintptr_t>(n.save.data()));
    Put<int32_t>(n.save.data() + b.save[PIT_SAVE_HIGH_SCORE], 4321);
    Put<uintptr_t>(s + b.statics[PIT_STATIC_AGONIES_IN_CURRENT_RUN], reinterpret_cast<uintptr_t>(n.list.data()));
    Put<uintptr_t>(n.list.data() + 0x10, reinterpret_cast<uintptr_t>(n.array.data()));
    Put<int32_t>(n.list.data() + 0x18, 2);
    Put<uint64_t>(n.array.data() + 0x18, 4);
    const int types[2] = {1, 6}, stacks[2] = {1, 0};
    for (int i = 0; i < 2; ++i) {
        Put<uintptr_t>(n.array.data() + 0x20 + 8 * i, reinterpret_cast<uintptr_t>(n.agonies[size_t(i)].data()));
        Put<int32_t>(n.agonies[size_t(i)].data() + b.agony[PIT_AGONY_TYPE], types[i]);
        Put<int32_t>(n.agonies[size_t(i)].data() + b.agony[PIT_AGONY_STACK], stacks[i]);
    }
    Put<int32_t>(n.challenge.data() + b.gamble_type, 6);
    Put<uintptr_t>(n.save.data() + 0x38, reinterpret_cast<uintptr_t>(n.upgrade_data.data()));
    Put<uintptr_t>(n.upgrade_data.data() + 0x10, reinterpret_cast<uintptr_t>(n.upgrade_list.data()));
    Put<uintptr_t>(n.upgrade_list.data() + 0x10, reinterpret_cast<uintptr_t>(n.upgrade_array.data()));
    Put<int32_t>(n.upgrade_list.data() + 0x18, 2);
    Put<uint64_t>(n.upgrade_array.data() + 0x18, 4);
    const int upgrade_types[2] = {5, 12}, upgrade_levels[2] = {2, 1};
    for (int i = 0; i < 2; ++i) {
        Put<uintptr_t>(n.upgrade_array.data() + 0x20 + 8 * i, reinterpret_cast<uintptr_t>(n.upgrade_entries[size_t(i)].data()));
        Put<int32_t>(n.upgrade_entries[size_t(i)].data() + 0x10, upgrade_types[i]);
        Put<int32_t>(n.upgrade_entries[size_t(i)].data() + 0x14, upgrade_levels[i]);
    }
    // PlayerInstances: Kratos and Deimos, each with its Pawn; a third character (an NPC) has a Pawn of its own.
    Put<uintptr_t>(s + b.statics[PIT_STATIC_PLAYER_INSTANCES], reinterpret_cast<uintptr_t>(n.players.data()));
    Put<uintptr_t>(n.players.data() + 0x10, reinterpret_cast<uintptr_t>(n.player_array.data()));
    Put<int32_t>(n.players.data() + 0x18, 2);
    Put<uint64_t>(n.player_array.data() + 0x18, 2);
    for (size_t i = 0; i < 3; ++i) {
        if (i < 2) {
            Put<uintptr_t>(n.player_array.data() + 0x20 + 8 * i, reinterpret_cast<uintptr_t>(n.instances[i].data()));
            Put<uintptr_t>(n.instances[i].data() + b.player[PIT_PLAYER_INSTANCE_PAWN], reinterpret_cast<uintptr_t>(n.pawns[i].data()));
        }
        Put<uintptr_t>(n.characters[i].data() + b.player[PIT_PLAYER_CHARACTER_SELF], reinterpret_cast<uintptr_t>(n.pawns[i].data()));
    }
}

using GuestMethod = uint64_t (SOS_CHEAT_SYSV *)(uint64_t, uint64_t);

void Run(const SosPitStatsBuild& build, const std::filesystem::path& fixture) {
    for (size_t i = 0; i < std::size(build.sites); ++i) {
        const auto& site = build.sites[i];
        Check(site.rva == site.method.begin && site.rva % 16 + site.length <= 16, "each hook is one aligned method entry");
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
    auto* image = static_cast<uint8_t*>(VirtualAlloc(nullptr, stub_offset + SOS_PIT_STATS_STUB_BYTES, MEM_RESERVE, PAGE_NOACCESS));
    Check(image != nullptr, "reserve a synthetic guest image");
    const auto commit = [&](size_t begin, size_t end) {
        uint8_t* page = image + (begin & ~size_t(4095u));
        Check(VirtualAlloc(page, size_t(image + ((end + 4095u) & ~size_t(4095u)) - page), MEM_COMMIT, PAGE_EXECUTE_READWRITE) != nullptr,
              "commit a fixture page");
    };
    for (const auto& site : build.sites) {
        commit(site.rva, site.method.end);
        input.read(reinterpret_cast<char*>(image + site.rva), site.method.end - site.rva);
        Check(input.good(), "read the verified native method fixture");
    }
    commit(build.manager_slot, build.manager_slot + 8);
    for (const uint32_t ret : build.returns) commit(ret - 5, ret + 1);
    uint8_t* stubs = image + stub_offset;
    Check(VirtualAlloc(stubs, SOS_PIT_STATS_STUB_BYTES, MEM_COMMIT, PAGE_EXECUTE_READWRITE) != nullptr, "commit the stubs");
    const auto unchanged = [&] {
        for (const auto& site : build.sites)
            Check(std::memcmp(image + site.rva, site.original, site.length) == 0, "the verified entry bytes are intact");
    };
    char message[160];
    const auto install = [&] {
        return sos_pit_stats_install(image, build.image_size, build.build, stubs, SOS_PIT_STATS_STUB_BYTES, message, sizeof(message));
    };
    Check(sos_pit_stats_install(image, build.image_size, "CUSA00000-1.00", stubs, SOS_PIT_STATS_STUB_BYTES, message, sizeof(message)) == 0,
          "another build is left alone");
    auto& fingerprint = image[build.sites[3].method.end - 1];
    fingerprint ^= 0x80;
    Check(install() == 0, "a mismatched whole-method fingerprint prevents every write");
    unchanged();
    fingerprint ^= 0x80;
    writes = 0;
    fail_write_at = 4;
    Check(install() == 0, "a partial write failure rolls every hook back");
    unchanged();
    fail_write_at = -1;
    Check(install() == PIT_STATS_SITE_COUNT, message);

    std::array<GuestMethod, PIT_STATS_SITE_COUNT> methods{};
    for (size_t i = 0; i < methods.size(); ++i) {
        const auto& site = build.sites[i];
        Check(image[site.rva] == 0xe9, "the method entry jumps to its detour");
        std::vector<uint8_t> tail = {0x48, 0x89, 0xf8, 0x48, 0x31, 0xf0};
        if (site.length == 6) tail.insert(tail.end(), {0x41, uint8_t(site.original[5] + 8u)});
        else tail.push_back(uint8_t(site.original[4] + 8u));
        tail.insert(tail.end(), {0x5d, 0xc3});
        std::memcpy(image + site.rva + site.length, tail.data(), tail.size());
        FlushInstructionCache(GetCurrentProcess(), image + site.rva, site.length + tail.size());
        methods[i] = reinterpret_cast<GuestMethod>(image + site.rva);
    }
    // A call from each score site of the game: its return address is what tells them apart.
    std::array<GuestMethod, PIT_RET_COUNT> from{};
    for (size_t i = 0; i < from.size(); ++i) {
        const uint32_t ret = build.returns[i];
        const int32_t rel = int32_t(int64_t(build.sites[PIT_STATS_ADD_SCORE].rva) - int64_t(ret));
        image[ret - 5] = 0xe8;
        std::memcpy(image + ret - 4, &rel, 4);
        image[ret] = 0xc3;
        FlushInstructionCache(GetCurrentProcess(), image + ret - 5, 6);
        from[i] = reinterpret_cast<GuestMethod>(image + ret - 5);
    }
    const auto invoke = [&](size_t method, uint64_t a, uint64_t b) {
        Check(methods[method](a, b) == (a ^ b), "the detour preserves the guest arguments and stack");
    };

    Native native;
    Fill(native, build, 0, 0);
    finished.clear();
    invoke(PIT_STATS_RUN_SETUP, 0x10, 0x20);
    Check(finished.empty(), "the class is not initialised yet: nothing is read");
    const uintptr_t klass = reinterpret_cast<uintptr_t>(native.klass.data());
    std::memcpy(image + build.manager_slot, &klass, sizeof(klass));
    Check(sos_pit_stats_in_pit() == 1, "Pit mode is read from the game's own flag");
    invoke(PIT_STATS_RUN_SETUP, 0x10, 0x20);
    from[PIT_RET_ROOM_CLEAR](50, 0);
    from[PIT_RET_ROOM_CLEAR](150, 0);
    from[PIT_RET_AGONY_NEW](250, 0);
    invoke(PIT_STATS_ADD_SCORE, 1000, 0);
    invoke(PIT_STATS_GAMBLE_START, reinterpret_cast<uintptr_t>(native.challenge.data()), 0);
    invoke(PIT_STATS_GAMBLE_RESULT, 0x30, 1);
    Put<int32_t>(native.statics.data() + build.statics[PIT_STATIC_CURRENT_RUN_SCORE], 1450);
    invoke(PIT_STATS_BANK_ASHES, 1, 0);
    clock_ms += 90'000;
    invoke(PIT_STATS_DEFEAT, 0x10, 0x20);
    Check(finished.size() == 1, "one run");
    const PitTelemetryRun& r = finished[0];
    Check(r.outcome == PIT_OUTCOME_CASH_OUT, "a bank with cashOut before Defeat is Willful Retreat");
    Check(r.score == 1450 && r.high_score_before == 4321, "the native score and high score");
    Check(r.rooms_cleared == 2 && r.agony_changes == 1, "room clears and Agony picks by their call sites");
    Check(r.agonies[1] == 2 && r.agonies[6] == 1 && r.agonies[0] == 0, "the Agony list: type and stack + 1");
    Check(r.challenge_count == 1 && r.challenges[0].type == 6 && r.challenges[0].result == 1, "Deadeye completed");
    Check(r.upgrades_known && r.upgrades[5] == 2 && r.upgrades[12] == 1 && r.upgrades[1] == 0 && r.initial_upgrades[5] == 2,
          "the permanent upgrade levels by type");
    Check(r.combat_ms == 75500 && r.elapsed_ms == 90'000, "native combat time and wall clock");
    Check(r.mode == PIT_MODE_SOLO, "solo");

    Fill(native, build, 1, 9000);
    invoke(PIT_STATS_RUN_SETUP, 0x10, 0x20);
    invoke(PIT_STATS_VICTORY, 0x10, 0x20);
    invoke(PIT_STATS_RESET, 0x10, 0x20);
    Check(finished.size() == 2 && finished[1].outcome == PIT_OUTCOME_CLEAR && finished[1].rooms_cleared == PIT_ROOMS &&
              finished[1].mode == PIT_MODE_LOCAL_COOP,
          "a local co-op clear, and the reset after it adds nothing");
    invoke(PIT_STATS_RUN_SETUP, 0x10, 0x20);
    invoke(PIT_STATS_RESET, 0x10, 0x20);
    Check(finished.back().outcome == PIT_OUTCOME_QUIT, "the pause menu's exit is a quit");
    invoke(PIT_STATS_RUN_SETUP, 0x10, 0x20);
    invoke(PIT_STATS_STATE_MACHINE_DISABLE, 0x10, 0x20);
    Check(finished.back().outcome == PIT_OUTCOME_UNKNOWN, "leaving The Pit without an outcome is unknown");
    Check(pit_exits == 1 && results_at_exit == finished.size(), "the Pit torn down ends the online session, after the result");
    invoke(PIT_STATS_RUN_SETUP, 0x10, 0x20);
    invoke(PIT_STATS_INITIAL_SETUP, 0x10, 0x20);
    Check(finished.back().outcome == PIT_OUTCOME_UNKNOWN && finished.size() == 5, "the lobby reset closes an open run once");
    Check(pit_exits == 1, "a lobby reset inside The Pit ends no session");
    // Deaths and revives from the game's own events, attributed by the player slot the instance list gives.
    pit_telemetry_set_death_tracking(1);
    Fill(native, build, 1, 0);
    const auto character = [&](size_t i) { return reinterpret_cast<uintptr_t>(native.characters[i].data()); };
    const auto vitals = [](size_t i) { return uint64_t(0x7000 + i); };
    invoke(PIT_STATS_PLAYER_DEAD, character(0), vitals(0));
    Check(finished.back().outcome == PIT_OUTCOME_UNKNOWN, "no run is open: a death outside a run changes nothing");
    invoke(PIT_STATS_RUN_SETUP, 0x10, 0x20);
    invoke(PIT_STATS_PLAYER_DEAD, character(1), vitals(1));
    invoke(PIT_STATS_PLAYER_DEAD, character(1), vitals(1));
    pit_telemetry_frame();
    invoke(PIT_STATS_PLAYER_DEAD, character(2), vitals(2));
    Put<int32_t>(native.revive_point.data() + build.player[PIT_PLAYER_REVIVE_SLOT], 1);
    invoke(PIT_STATS_REVIVE_PARTNER, reinterpret_cast<uintptr_t>(native.revive_point.data()), 0);
    invoke(PIT_STATS_PLAYER_DEAD, character(1), vitals(1));
    invoke(PIT_STATS_PLAYER_DEAD, character(0), vitals(0));
    pit_telemetry_frame();
    invoke(PIT_STATS_REVIVE_PLAYER, 0, reinterpret_cast<uintptr_t>(native.instances[0].data()));
    invoke(PIT_STATS_DEFEAT, 0x10, 0x20);
    const PitTelemetryRun& coop = finished.back();
    Check(coop.deaths_known && coop.deaths[0] == 1 && coop.deaths[1] == 2, "Deimos twice and Kratos once; a repeat in one frame and an NPC never count");
    Check(coop.revives[1] == 1 && coop.revives[0] == 1, "a partner revive and a super move revive, each for its own slot");
    Fill(native, build, 1, 0);
    native.statics[build.statics[PIT_STATIC_IS_PIT_MODE]] = 0;
    invoke(PIT_STATS_RUN_SETUP, 0x10, 0x20);
    invoke(PIT_STATS_PLAYER_DEAD, character(0), vitals(0));
    native.statics[build.statics[PIT_STATIC_IS_PIT_MODE]] = 1;
    invoke(PIT_STATS_DEFEAT, 0x10, 0x20);
    Check(finished.back().deaths[0] == 0, "outside Pit mode a player death is not a Pit death");
    Put<int32_t>(native.list.data() + 0x18, 9);
    invoke(PIT_STATS_RUN_SETUP, 0x10, 0x20);
    invoke(PIT_STATS_DEFEAT, 0x10, 0x20);
    Check(!finished.back().agonies_known, "a list larger than its array is not read");
    const size_t before = finished.size();
    Fill(native, build, 1, 350);
    invoke(PIT_STATS_RUN_SETUP, 0x10, 0x20);
    from[PIT_RET_ROOM_CLEAR](50, 0);
    invoke(PIT_STATS_MAIN_MENU, 0x10, 0x20);
    Check(finished.size() == before + 1 && finished.back().outcome == PIT_OUTCOME_QUIT && finished.back().score == 350 &&
              finished.back().rooms_cleared == 1 && finished.back().deaths[0] == 0 && finished.back().timing_known,
          "Return to Main Menu is a quit with the run's own score and rooms");
    Check(pit_exits == 2 && results_at_exit == finished.size(), "and ends the online session after the result");
    invoke(PIT_STATS_STATE_MACHINE_DISABLE, 0x10, 0x20);
    invoke(PIT_STATS_MAIN_MENU, 0x10, 0x20);
    Check(finished.size() == before + 1 && pit_exits == 4, "with no run open nothing more is recorded");
    std::printf("%s: %d hooks executed on the real method entries\n", build.build, int(PIT_STATS_SITE_COUNT));
    std::memset(image + build.manager_slot, 0, 8);
}

} // namespace

extern "C" void runtime_online_pit_exit() {
    ++pit_exits;
    results_at_exit = finished.size();
}

extern "C" SosCheatWrite __real_sos_cheat_detour_write(const SosCheatDetour* detour, int install);
extern "C" SosCheatWrite __wrap_sos_cheat_detour_write(const SosCheatDetour* detour, int install) {
    if (install && fail_write_at >= 0 && writes++ == fail_write_at) return SOS_CHEAT_WRITE_PROTECT;
    return __real_sos_cheat_detour_write(detour, install);
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const PitTelemetrySink sink = {nullptr, Finished, NewId, nullptr, nullptr, nullptr};
    pit_telemetry_set_sink(&sink);
    const PitTelemetryProbes probes = {Zero, NoSkips, Clean, Zero, Zero, Clock, Clock};
    pit_telemetry_set_probes(&probes);
    for (const SosPitStatsBuild* build : kPitStatsBuilds) {
        pit_telemetry_reset();
        pit_exits = 0;
        Run(*build, std::filesystem::path(argv[1]) / (std::string(build->build) + ".stats"));
    }
    std::printf("pit statistics native tests: %d checks passed\n", checks);
    return 0;
}
