#include "sos_pit_stats.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <type_traits>

#include "pit_telemetry.h"
#include "runtime_online.h"
#include "sos_guest_call.h"
#include "sos_pit_stats_sites.h"

namespace {

// IL2CPP: a class keeps its statics at +0xb8 once +0xe0 says it is initialised (checked by scripts/pit_stats_sites.py);
// a List<T> keeps its array at +0x10 and its size at +0x18, and an array's elements start at +0x20.
constexpr size_t kClassStatics = 0xb8, kClassReady = 0xe0;
constexpr size_t kListItems = 0x10, kListSize = 0x18, kArrayLength = 0x18, kArrayData = 0x20;
constexpr int kAgoniesMax = 64;
constexpr int32_t kPlayerInstancesMax = 4;
// GeneralSaveData.PermanentUpgradesData (+0x38) holds a List<SerializablePermanentUpgradeLevel> at +0x10; an element keeps its
// type at +0x10 and its level at +0x14. Identical in CUSA57767 1.00 and 1.01.
constexpr size_t kGeneralUpgrades = 0x38, kUpgradesList = 0x10, kUpgradeType = 0x10, kUpgradeLevel = 0x14;
constexpr int kUpgradeLevelMax = 5;

const SosPitStatsBuild* g_build;
std::atomic<uintptr_t> g_image{0};

template <typename T> T Read(uintptr_t address) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
    return value;
}

// The PitModeManager statics, or 0 before the game initialised the class.
uintptr_t Statics() {
    const uintptr_t image = g_image.load(std::memory_order_acquire);
    if (!image) return 0;
    const auto klass = Read<uintptr_t>(image + g_build->manager_slot);
    if (!klass || (klass & 1u) || !Read<uint32_t>(klass + kClassReady)) return 0;
    return Read<uintptr_t>(klass + kClassStatics);
}

uintptr_t Static(uintptr_t statics, int field) { return statics + g_build->statics[field]; }

void ReadAgonies(uintptr_t statics, PitTelemetrySnapshot& out) {
    const auto list = Read<uintptr_t>(Static(statics, PIT_STATIC_AGONIES_IN_CURRENT_RUN));
    if (!list) return;
    const auto items = Read<uintptr_t>(list + kListItems);
    const auto count = Read<int32_t>(list + kListSize);
    if (count < 0 || count > kAgoniesMax || (count && (!items || Read<uint64_t>(items + kArrayLength) < uint64_t(count)))) return;
    for (int32_t i = 0; i < count; ++i) {
        const auto agony = Read<uintptr_t>(items + kArrayData + 8u * uint32_t(i));
        if (!agony) return;
        const auto type = Read<int32_t>(agony + g_build->agony[PIT_AGONY_TYPE]);
        const auto stack = Read<int32_t>(agony + g_build->agony[PIT_AGONY_STACK]);
        if (type < 0 || type >= PIT_AGONIES) return;
        if (stack > 2) return;  // every Agony stacks 0..2: anything else is not this game's data
        const int level = stack + 1 < 1 ? 1 : stack + 1;
        if (level > out.agony_level[type]) out.agony_level[type] = int8_t(level);
    }
    out.agonies_known = 1;
}

void ReadUpgrades(uintptr_t save, PitTelemetrySnapshot& out) {
    const auto data = Read<uintptr_t>(save + kGeneralUpgrades);
    const auto list = data ? Read<uintptr_t>(data + kUpgradesList) : 0;
    if (!list) return;
    const auto items = Read<uintptr_t>(list + kListItems);
    const auto count = Read<int32_t>(list + kListSize);
    if (count < 0 || count > kAgoniesMax || (count && (!items || Read<uint64_t>(items + kArrayLength) < uint64_t(count)))) return;
    int8_t levels[PIT_UPGRADES] = {};
    for (int32_t i = 0; i < count; ++i) {
        const auto entry = Read<uintptr_t>(items + kArrayData + 8u * uint32_t(i));
        if (!entry) return;
        const auto type = Read<int32_t>(entry + kUpgradeType);
        const auto level = Read<int32_t>(entry + kUpgradeLevel);
        if (type < 0 || type >= PIT_UPGRADES || level < 0 || level > kUpgradeLevelMax) return;
        levels[type] = int8_t(level);
    }
    std::memcpy(out.upgrade_level, levels, sizeof(levels));
    out.upgrades_known = 1;
}

PitTelemetrySnapshot Snapshot() {
    PitTelemetrySnapshot out{};
    out.coop = -1;
    out.score = out.high_score = -1;
    out.combat_ms = -1;
    const uintptr_t statics = Statics();
    if (!statics) return out;
    out.coop = Read<uint8_t>(Static(statics, PIT_STATIC_IS_COOP_ACTIVE)) != 0;
    out.score = Read<int32_t>(Static(statics, PIT_STATIC_CURRENT_RUN_SCORE));
    const float seconds = Read<float>(Static(statics, PIT_STATIC_CURRENT_RUN_TIME));
    if (seconds >= 0.0f && seconds < 6.0f * 3600.0f) out.combat_ms = int32_t(seconds * 1000.0f);
    if (const auto save = Read<uintptr_t>(Static(statics, PIT_STATIC_GENERAL_SAVE_DATA))) {
        out.high_score = Read<int32_t>(save + g_build->save[PIT_SAVE_HIGH_SCORE]);
        ReadUpgrades(save, out);
    }
    ReadAgonies(statics, out);
    return out;
}

void End(PitTelemetryOutcome outcome) {
    if (!pit_telemetry_run_open()) return;
    const PitTelemetrySnapshot snapshot = Snapshot();
    pit_telemetry_run_end(outcome, &snapshot);
}

int SOS_CHEAT_SYSV RunSetup(SosCheatContext*, SosCheatVector*) {
    if (!Statics()) return 0;
    const PitTelemetrySnapshot snapshot = Snapshot();
    pit_telemetry_run_begin(&snapshot);
    return 0;
}

int SOS_CHEAT_SYSV Victory(SosCheatContext*, SosCheatVector*) {
    End(PIT_OUTCOME_CLEAR);
    return 0;
}

int SOS_CHEAT_SYSV Defeat(SosCheatContext*, SosCheatVector*) {
    End(PIT_OUTCOME_DEFEAT);
    return 0;
}

int SOS_CHEAT_SYSV Reset(SosCheatContext*, SosCheatVector*) {
    End(PIT_OUTCOME_QUIT);
    return 0;
}

int SOS_CHEAT_SYSV LeftWithoutOutcome(SosCheatContext*, SosCheatVector*) {
    End(PIT_OUTCOME_UNKNOWN);
    return 0;
}

// EventModule_ReturnToMainMenu::ReturnToMainMenu runs only once the exit is confirmed; the run is closed before the
// online session hears of it, so its result is queued first.
int SOS_CHEAT_SYSV MainMenu(SosCheatContext*, SosCheatVector*) {
    End(PIT_OUTCOME_QUIT);
    runtime_online_pit_exit();
    return 0;
}

// The Pit's state machine goes away only with The Pit itself, whichever way it was left.
int SOS_CHEAT_SYSV PitTornDown(SosCheatContext*, SosCheatVector*) {
    End(PIT_OUTCOME_UNKNOWN);
    runtime_online_pit_exit();
    return 0;
}

// PitGameUtils::AddValueToScore(int): the delta in edi; its caller says what scored.
int SOS_CHEAT_SYSV AddScore(SosCheatContext* context, SosCheatVector*) {
    if (!pit_telemetry_run_open()) return 0;
    const uintptr_t statics = Statics();
    if (!statics) return 0;
    const uint64_t returned = Read<uint64_t>(sos_cheat_guest_rsp(context)) - g_image.load(std::memory_order_relaxed);
    PitScoreSource source = PIT_SCORE_OTHER;
    if (returned == g_build->returns[PIT_RET_ROOM_CLEAR]) source = PIT_SCORE_ROOM_CLEAR;
    else if (returned == g_build->returns[PIT_RET_AGONY_NEW]) source = PIT_SCORE_AGONY_NEW;
    else if (returned == g_build->returns[PIT_RET_AGONY_UPGRADE]) source = PIT_SCORE_AGONY_UPGRADE;
    else if (returned == g_build->returns[PIT_RET_COOP_KO]) source = PIT_SCORE_COOP_KO;
    pit_telemetry_score(int32_t(uint32_t(context->rdi)), source, Read<int32_t>(Static(statics, PIT_STATIC_CURRENT_RUN_SCORE)));
    return 0;
}

// PitGameUtils::AddScoreAsAgonyPoints(bool cashOut): a cash-out banks the run before the game enters Defeat.
int SOS_CHEAT_SYSV BankAshes(SosCheatContext* context, SosCheatVector*) {
    if (uint8_t(context->rdi) != 0) pit_telemetry_cash_out();
    return 0;
}

int SOS_CHEAT_SYSV GambleStart(SosCheatContext* context, SosCheatVector*) {
    if (context->rdi) pit_telemetry_challenge_start(Read<int32_t>(context->rdi + g_build->gamble_type));
    return 0;
}

// The gamble room's result callback: esi is the GambleChallengeState (1 Success, 2 Fail).
int SOS_CHEAT_SYSV GambleResult(SosCheatContext* context, SosCheatVector*) {
    pit_telemetry_challenge_result(int(int32_t(uint32_t(context->rsi))));
    return 0;
}

// The native player slot of a PlayerInstanceState, or of its Pawn: its index in PitModeManager.PlayerInstances. -1 when the
// object is no Pit player (an NPC, an enemy, a preview character, or no Pit at all).
int PlayerSlot(uintptr_t statics, uintptr_t instance, uintptr_t pawn) {
    if (!statics || !Read<uint8_t>(Static(statics, PIT_STATIC_IS_PIT_MODE))) return -1;
    const auto list = Read<uintptr_t>(Static(statics, PIT_STATIC_PLAYER_INSTANCES));
    if (!list) return -1;
    const auto items = Read<uintptr_t>(list + kListItems);
    const auto count = Read<int32_t>(list + kListSize);
    if (!items || count < 1 || count > kPlayerInstancesMax || Read<uint64_t>(items + kArrayLength) < uint64_t(count)) return -1;
    for (int32_t i = 0; i < count && i < PIT_PLAYERS; ++i) {
        const auto element = Read<uintptr_t>(items + kArrayData + 8u * uint32_t(i));
        if (!element) continue;
        if ((instance && element == instance) || (pawn && Read<uintptr_t>(element + g_build->player[PIT_PLAYER_INSTANCE_PAWN]) == pawn)) {
            return int(i);
        }
    }
    return -1;
}

// PlayerCharacterState::OnDead(Vitals): rdi is the PlayerCharacterState, rsi its Vitals.
int SOS_CHEAT_SYSV PlayerDead(SosCheatContext* context, SosCheatVector*) {
    if (!pit_telemetry_run_open() || !context->rdi) return 0;
    const auto pawn = Read<uintptr_t>(context->rdi + g_build->player[PIT_PLAYER_CHARACTER_SELF]);
    const int slot = pawn ? PlayerSlot(Statics(), 0, pawn) : -1;
    if (slot >= 0) pit_telemetry_player_death(slot, context->rsi);
    return 0;
}

// PitPlayerReviveInteractable::StopCountdownRoutine: rdi is the revive point, fallenPlayer the revived slot.
int SOS_CHEAT_SYSV RevivedByPartner(SosCheatContext* context, SosCheatVector*) {
    if (!pit_telemetry_run_open() || !context->rdi) return 0;
    const auto slot = Read<int32_t>(context->rdi + g_build->player[PIT_PLAYER_REVIVE_SLOT]);
    if (slot == 0 || slot == 1) pit_telemetry_player_revived(slot);
    return 0;
}

// PitPlayerUtils::RevivePlayer(PlayerInstanceState): the instance is matched by identity, in rdi or rsi.
int SOS_CHEAT_SYSV RevivedBySuperMove(SosCheatContext* context, SosCheatVector*) {
    if (!pit_telemetry_run_open()) return 0;
    const uintptr_t statics = Statics();
    int slot = context->rsi ? PlayerSlot(statics, context->rsi, 0) : -1;
    if (slot < 0 && context->rdi) slot = PlayerSlot(statics, context->rdi, 0);
    if (slot >= 0) pit_telemetry_player_revived(slot);
    return 0;
}

uint64_t Fnv(const uint8_t* data, size_t size) {
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    for (size_t i = 0; i < size; ++i) hash = (hash ^ data[i]) * UINT64_C(0x100000001b3);
    return hash;
}

bool Verify(const uint8_t* image, uint64_t size, const SosCheatSite& site) {
    if (site.method.end > size || site.rva != site.method.begin || site.length < 5 || site.length > 6 ||
        site.rva % SOS_CHEAT_ATOMIC_BLOCK + site.length > SOS_CHEAT_ATOMIC_BLOCK || site.executed != site.length ||
        site.rip_displacement >= 0 || site.relative_branch) return false;
    return std::memcmp(image + site.rva, site.original, site.length) == 0 &&
           Fnv(image + site.method.begin, site.method.end - site.method.begin) == site.method_hash;
}

} // namespace

int sos_pit_stats_install(uint8_t* image, uint64_t size, const char* build_key, uint8_t* stubs, size_t stubs_size,
                          char* message, size_t message_size) {
    const auto report = [=](const char* text, int hooks = 0) {
        if (message && message_size) std::snprintf(message, message_size, "%s", text);
        return hooks;
    };
    if (!sos_guest_avx()) return report("AVX is required for the Pit statistics hooks");
    const SosPitStatsBuild* build = nullptr;
    for (const auto* candidate : kPitStatsBuilds) {
        if (build_key && std::strcmp(build_key, candidate->build) == 0) build = candidate;
    }
    if (!build || size != build->image_size) return report("the Pit build is not supported");
    if (!image || !stubs || stubs_size < SOS_PIT_STATS_STUB_BYTES) return report("no room for the Pit statistics hooks");
    if (build->manager_slot + 8u > size) return report("the Pit statistics tables do not fit the image");
    constexpr std::array<SosCheatHandler, PIT_STATS_SITE_COUNT> handlers = {
        RunSetup, Victory, Defeat, Reset, LeftWithoutOutcome, PitTornDown, AddScore, BankAshes, GambleStart, GambleResult,
        PlayerDead, RevivedByPartner, RevivedBySuperMove, MainMenu,
    };
    static_assert(handlers.size() == std::extent_v<decltype(build->sites)>);
    constexpr size_t capacity = SOS_CHEAT_STUB_SIZE;
    static_assert(SOS_PIT_STATS_STUB_BYTES >= capacity * PIT_STATS_SITE_COUNT);
    std::array<SosCheatDetour, PIT_STATS_SITE_COUNT> detours{};
    // Handlers may run as soon as the first detour is live, so the build and image must already be published.
    g_build = build;
    for (size_t i = 0; i < handlers.size(); ++i) {
        const SosCheatSite& site = build->sites[i];
        if (!Verify(image, size, site)) return report("the Pit statistics code does not match");
        uint8_t* stub = stubs + i * capacity;
        if (!sos_cheat_stub_build(stub, capacity, image, &site, handlers[i]) || !sos_cheat_detour_prepare(&detours[i], image, &site, stub)) {
            return report("the Pit statistics stubs could not be prepared");
        }
    }
    g_image.store(reinterpret_cast<uintptr_t>(image), std::memory_order_release);
    pit_telemetry_set_build(build->build);
    pit_telemetry_set_death_tracking(0);
    for (size_t i = 0; i < detours.size(); ++i) {
        if (sos_cheat_detour_write(&detours[i], 1) == SOS_CHEAT_WRITE_DONE) continue;
        bool restored = true;
        while (i > 0) {
            if (sos_cheat_detour_write(&detours[--i], 0) != SOS_CHEAT_WRITE_DONE) restored = false;
        }
        g_image.store(0, std::memory_order_release);
        return report(restored ? "the Pit statistics hooks could not be installed" : "Pit statistics rollback failed",
                      restored ? 0 : -1);
    }
    pit_telemetry_set_death_tracking(1);
    return report("Pit run statistics hooks installed", int(detours.size()));
}

int sos_pit_stats_in_pit(void) {
    if (!g_image.load(std::memory_order_acquire)) return -1;
    const uintptr_t statics = Statics();
    if (!statics) return 0;
    return Read<uint8_t>(Static(statics, PIT_STATIC_IS_PIT_MODE)) != 0 || pit_telemetry_run_open();
}
