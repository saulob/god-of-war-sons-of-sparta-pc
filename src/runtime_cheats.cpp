#include "runtime_cheats.h"
#include "runtime_cheats_abi.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <sstream>
#include <string>

#include "sos_cheats.h"
#include "sos_gate_pass.h"

namespace {

using namespace sos::cheats;

enum UnitId { kGod, kSuperArmor, kSpirit, kMagic, kDamage, kMovement, kJump, kGate, kWallet, kUnitCount };

constexpr int kMaxSites = 4;
constexpr int kMaxFunctions = 32;
constexpr size_t kNativeObject = 0x10;
constexpr size_t kMaxHp = 0x38, kCurrentHp = 0x40, kGreyHp = 0x44;
constexpr size_t kCurrentSpirit = 0x20, kMaxSpirit = 0x24;
constexpr size_t kCurrentMana = 0x28, kManaTickTarget = 0x10;
constexpr size_t kHitAffectedBySuperArmor = 0x43;
constexpr size_t kHitReactorThisOffset = 0x70;
constexpr size_t kArgsInstigator = 0x18;
constexpr size_t kDamageValue = 0x10, kUnmodifiableDamage = 0x35;
constexpr size_t kJumpContext = 0x58;
constexpr size_t kWalletCount = 0x20;
constexpr uint64_t kActionWaitMs = 1000;
constexpr uint64_t kNoticeMs = 2000;

struct UnitSpec {
    const char* name;
    int sites[kMaxSites];
    int site_count;
    int functions[kMaxFunctions];
    int function_count;
};

constexpr UnitSpec kSpecs[kUnitCount] = {
    {"God Mode", {SOS_CHEAT_SITE_GOD_HP, SOS_CHEAT_SITE_GOD_GREY}, 2, {SOS_CHEAT_FN_GET_GAME_OBJECT, SOS_CHEAT_FN_IS_PLAYER}, 2},
    {"Super Armor",
     {SOS_CHEAT_SITE_SUPER_ARMOR_REACT, SOS_CHEAT_SITE_SUPER_ARMOR_IMPULSE, SOS_CHEAT_SITE_SUPER_ARMOR_TRIGGER_KB,
      SOS_CHEAT_SITE_SUPER_ARMOR_LAST_IMPULSE},
     4,
     {SOS_CHEAT_FN_GET_GAME_OBJECT, SOS_CHEAT_FN_IS_PLAYER},
     2},
    {"Infinite Spartan Spirit", {SOS_CHEAT_SITE_SPIRIT}, 1, {SOS_CHEAT_FN_GET_GAME_OBJECT, SOS_CHEAT_FN_IS_PLAYER}, 2},
    {"Infinite Magic", {SOS_CHEAT_SITE_MAGIC, SOS_CHEAT_SITE_MAGIC_EVENT, SOS_CHEAT_SITE_MAGIC_TICK}, 3,
     {SOS_CHEAT_FN_GET_GAME_OBJECT, SOS_CHEAT_FN_IS_PLAYER}, 2},
    {"Damage Multiplier", {SOS_CHEAT_SITE_DAMAGE}, 1, {SOS_CHEAT_FN_GET_GAME_OBJECT, SOS_CHEAT_FN_IS_PLAYER}, 2},
    {"Movement Speed", {SOS_CHEAT_SITE_MOVEMENT}, 1,
     {SOS_CHEAT_FN_GET_GAME_OBJECT, SOS_CHEAT_FN_IS_PLAYER, SOS_CHEAT_FN_SLOPE_ALIGNED}, 3},
    {"Jump Height", {SOS_CHEAT_SITE_JUMP}, 1, {SOS_CHEAT_FN_GET_GAME_OBJECT, SOS_CHEAT_FN_IS_PLAYER, SOS_CHEAT_FN_JUMP_ANGLE}, 3},
    {"Pass Through Gates", {SOS_CHEAT_SITE_GATE_MOVE, SOS_CHEAT_SITE_GATE_BLOCKED, SOS_CHEAT_SITE_GATE_LOCK}, 3,
     {SOS_CHEAT_FN_GET_GAME_OBJECT, SOS_CHEAT_FN_IS_PLAYER, SOS_CHEAT_FN_TRANSFORM_OF, SOS_CHEAT_FN_PARENT_OF,
      SOS_CHEAT_FN_CHILD_COUNT, SOS_CHEAT_FN_CHILD_AT, SOS_CHEAT_FN_OBJECT_NAME, SOS_CHEAT_FN_LAYER,
      SOS_CHEAT_FN_INSTANCE_ID, SOS_CHEAT_FN_HIT_COLLIDER, SOS_CHEAT_FN_IS_TRIGGER, SOS_CHEAT_FN_ENABLED,
      SOS_CHEAT_FN_ATTACHED_RIGIDBODY, SOS_CHEAT_FN_BODY_TYPE, SOS_CHEAT_FN_COLLIDER_BOUNDS,
      SOS_CHEAT_FN_IGNORE_COLLISION, SOS_CHEAT_FN_GET_IGNORE_COLLISION, SOS_CHEAT_FN_COMPONENT_COUNT,
      SOS_CHEAT_FN_COMPONENT_AT, SOS_CHEAT_FN_MOVE_POSITION, SOS_CHEAT_FN_MY_POSITION_2D},
     21},
    {"Item actions", {SOS_CHEAT_SITE_WALLET_TICK}, 1,
     {SOS_CHEAT_FN_GET_PAWN, SOS_CHEAT_FN_PLAYER_INDEX, SOS_CHEAT_FN_TRY_GET_WALLET, SOS_CHEAT_FN_ITEM_BY_ID,
      SOS_CHEAT_FN_WALLET_AMOUNT, SOS_CHEAT_FN_WALLET_ADD, -1},
     7},
};

struct Unit {
    SosCheatDetour detours[kMaxSites]{};
    int detour_count = 0;
    bool available = false;
    const char* why = "not a supported game build";
    std::atomic<bool> active{false};
    std::atomic<int> factor{kOff};
    bool failed = false;
    bool pending = false;
};

bool GateCrossingOpen();

Unit units[kUnitCount];
SosCheatBindings game{};
Saved saved;
Session session;
std::recursive_mutex lock;
std::mutex gate_lifecycle;  // a crossing cannot start between Off deciding it is idle and removing the hooks
std::atomic<bool> used{false};
std::atomic<void (*)(int)> activity_sink{nullptr};
std::atomic<bool> any_available{false};
std::atomic<bool> online_locked{false};
std::atomic<bool> gameplay_mod{false};
std::atomic<bool> settings_configured{false};  // the settings file asked for cheats, also while Online Play clears them

constexpr UnitId UnitOf(Toggle toggle) {
    switch (toggle) {
    case Toggle::GodMode: return kGod;
    case Toggle::SuperArmor: return kSuperArmor;
    case Toggle::InfiniteSpirit: return kSpirit;
    case Toggle::InfiniteMagic: return kMagic;
    case Toggle::PassThroughGates: return kGate;
    }
    return kGod;
}

constexpr UnitId UnitOf(Multiplier multiplier) {
    switch (multiplier) {
    case Multiplier::Damage: return kDamage;
    case Multiplier::MovementSpeed: return kMovement;
    case Multiplier::JumpHeight: return kJump;
    }
    return kDamage;
}

uint64_t NowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

template <typename T> T& Field(void* object, size_t offset) {
    return *reinterpret_cast<T*>(static_cast<uint8_t*>(object) + offset);
}

bool Alive(void* object) { return object != nullptr && Field<void*>(object, kNativeObject) != nullptr; }

bool PlayerObject(void* game_object) { return Alive(game_object) && game.is_player(game_object, nullptr) != 0; }

bool OnPlayer(void* component) { return Alive(component) && PlayerObject(game.get_game_object(component, nullptr)); }

constexpr UnitId UnitOfSite(int site) {
    for (int id = 0; id < kUnitCount; ++id) {
        for (int s = 0; s < kSpecs[id].site_count; ++s) {
            if (kSpecs[id].sites[s] == site) return UnitId(id);
        }
    }
    return kUnitCount;
}

// Hook runs and the runs that changed the game: process totals, and the totals when the cheat was last turned On. A log
// line marks the first of each after every On; handlers only add to relaxed atomics, so frequent hooks stay cheap.
struct Activity {
    std::atomic<uint64_t> runs{0}, effects{0};
    std::atomic<uint64_t> runs_at_on{0}, effects_at_on{0};
    std::atomic<bool> run_logged{false}, effect_logged{false};
};
Activity activity[kUnitCount];

bool FirstSinceOn(std::atomic<bool>& logged) {
    return !logged.load(std::memory_order_relaxed) && !logged.exchange(true, std::memory_order_relaxed);
}

void NoteRun(UnitId id) {
    activity[id].runs.fetch_add(1, std::memory_order_relaxed);
    if (id != kWallet && FirstSinceOn(activity[id].run_logged)) {
        std::printf("Cheats: %s hook executed\n", kSpecs[id].name);
    }
}

void NoteEffect(UnitId id) {
    activity[id].effects.fetch_add(1, std::memory_order_relaxed);
    if (id != kWallet && FirstSinceOn(activity[id].effect_logged)) {
        std::printf("Cheats: %s effect applied\n", kSpecs[id].name);
    }
}

void OpenActivity(UnitId id) {
    Activity& a = activity[id];
    a.runs_at_on.store(a.runs.load(std::memory_order_relaxed), std::memory_order_relaxed);
    a.effects_at_on.store(a.effects.load(std::memory_order_relaxed), std::memory_order_relaxed);
    a.run_logged.store(false, std::memory_order_relaxed);
    a.effect_logged.store(false, std::memory_order_relaxed);
}

uint64_t RunsSinceOn(UnitId id) {
    return activity[id].runs.load(std::memory_order_relaxed) - activity[id].runs_at_on.load(std::memory_order_relaxed);
}

void CloseActivity(UnitId id) {
    if (id == kWallet) return;
    const uint64_t runs = RunsSinceOn(id);
    const uint64_t effects =
        activity[id].effects.load(std::memory_order_relaxed) - activity[id].effects_at_on.load(std::memory_order_relaxed);
    if (runs == 0) {
        std::printf("Cheats: %s hook never ran while On\n", kSpecs[id].name);
    } else {
        std::printf("Cheats: %s hook ran %llu times while On, effect applied %llu times\n", kSpecs[id].name,
                    static_cast<unsigned long long>(runs), static_cast<unsigned long long>(effects));
    }
}

void MarkUsed() {
    if (!used.exchange(true)) {
        std::printf("Cheats: used this session\n");
    }
}

void NoteActivity(int kind) {
    if (void (*sink)(int) = activity_sink.load(std::memory_order_acquire)) sink(kind);
}

// Every site of one cheat goes in or out together: a site that cannot be written rolls back the ones this call wrote.
// A Failed cheat is partly patched, so sites already in the wanted state are left as they are.
SosCheatWrite Transition(Unit& unit, bool install) {
    bool wrote[kMaxSites] = {};
    SosCheatWrite result = SOS_CHEAT_WRITE_DONE;
    for (int i = 0; i < unit.detour_count; ++i) {
        if (sos_cheat_detour_state(&unit.detours[i]) == (install ? 1 : 0)) {
            continue;
        }
        result = sos_cheat_detour_write(&unit.detours[i], install);
        if (result != SOS_CHEAT_WRITE_DONE) {
            break;
        }
        wrote[i] = true;
    }
    if (result != SOS_CHEAT_WRITE_DONE) {
        for (int i = 0; i < unit.detour_count; ++i) {
            if (wrote[i]) sos_cheat_detour_write(&unit.detours[i], !install);
        }
    }
    return result;
}

bool Installed(const Unit& unit) {
    for (int i = 0; i < unit.detour_count; ++i) {
        if (sos_cheat_detour_state(&unit.detours[i]) != 0) {
            return true;
        }
    }
    return false;
}

const char* WriteFailure(SosCheatWrite result) {
    return result == SOS_CHEAT_WRITE_PROTECT ? "the game code could not be made writable"
                                             : "the game code at a site is not the original";
}

// The cheat stops taking effect before its code is removed, so a call already in flight behaves as Off. A restore that
// fails leaves the cheat Failed, never Off.
bool Enable(UnitId id) {
    if (online_locked.load(std::memory_order_relaxed)) return false;
    Unit& unit = units[id];
    if (unit.active.load()) {
        return true;
    }
    if (!unit.available) {
        return false;
    }
    if (unit.pending) {
        unit.pending = false;
        unit.active.store(true);
        if (id != kWallet) {
            MarkUsed();
            NoteActivity(SOS_CHEAT_ACTIVITY_ENABLED);
        }
        return true;
    }
    OpenActivity(id);
    const SosCheatWrite result = Transition(unit, true);
    if (result != SOS_CHEAT_WRITE_DONE) {
        std::printf("Cheats: %s not turned on: %s\n", kSpecs[id].name, WriteFailure(result));
        if (result == SOS_CHEAT_WRITE_MISMATCH) {
            unit.available = false;
            unit.why = "the game code at a site changed";
        }
        unit.failed = Installed(unit);
        return false;
    }
    unit.failed = false;
    unit.active.store(true);
    if (id != kWallet) {
        MarkUsed();
        NoteActivity(SOS_CHEAT_ACTIVITY_ENABLED);
    }
    return true;
}

void Disable(UnitId id) {
    Unit& unit = units[id];
    const bool was = unit.active.exchange(false);
    if (!was && !unit.failed && !unit.pending) {
        return;
    }
    // Off during a crossing must keep the gate hooks installed until the player is out of the gate. The lock also keeps a
    // crossing from starting between this check and the restore, which would leave its pairs ignored with no handler.
    std::unique_lock<std::mutex> gate_guard;
    if (id == kGate) {
        gate_guard = std::unique_lock<std::mutex>(gate_lifecycle);
        if (GateCrossingOpen()) {
            if (!unit.pending) {
                std::printf("Cheats: %s disable pending\n", kSpecs[id].name);
            }
            unit.pending = true;
            return;
        }
    }
    CloseActivity(id);
    const SosCheatWrite result = Transition(unit, false);
    unit.failed = result != SOS_CHEAT_WRITE_DONE && Installed(unit);
    unit.pending = false;
    if (unit.failed) {
        std::printf("Cheats: %s is still patched: %s; it has no effect\n", kSpecs[id].name, WriteFailure(result));
    }
}

bool SetToggleUnit(UnitId id, bool on) {
    if (on) {
        return Enable(id);
    }
    Disable(id);
    return true;
}

bool SetFactorUnit(UnitId id, int value) {
    Unit& unit = units[id];
    if (online_locked.load(std::memory_order_relaxed)) {
        unit.factor.store(kOff);
        Disable(id);
        return false;
    }
    if (value <= kOff) {
        unit.factor.store(kOff);
        Disable(id);
        return true;
    }
    if (!Enable(id)) {
        return false;
    }
    unit.factor.store(value);
    return true;
}

int StateOf(UnitId id) {
    if (online_locked.load(std::memory_order_relaxed)) return SOS_CHEAT_OFF;
    const Unit& unit = units[id];
    if (unit.failed) {
        return SOS_CHEAT_FAILED;
    }
    if (!unit.available) {
        return SOS_CHEAT_UNAVAILABLE;
    }
    if (unit.pending) {
        return SOS_CHEAT_PENDING;
    }
    return unit.active.load() ? SOS_CHEAT_ON : SOS_CHEAT_OFF;
}

std::string ActiveSummary() {
    std::string out;
    const auto add = [&out](const std::string& text) { out += (out.empty() ? "" : ", ") + text; };
    for (const ToggleInfo& info : kToggles) {
        if (StateOf(UnitOf(info.toggle)) == SOS_CHEAT_ON) {
            add(info.label);
        }
    }
    for (const MultiplierInfo& info : kMultipliers) {
        const UnitId id = UnitOf(info.multiplier);
        if (StateOf(id) == SOS_CHEAT_ON) {
            add(std::string(info.label) + " " + ChoiceLabel(info.multiplier, units[id].factor.load()));
        }
    }
    return out;
}

// ---- handlers: game thread ----------------------------------------------------------------------------------------

void WriteVitals(void* vitals, float& amount, const Vitals& held) {
    if (held.hp != Field<float>(vitals, kCurrentHp) || held.grey != Field<float>(vitals, kGreyHp) || held.amount != amount) {
        NoteEffect(kGod);
    }
    Field<float>(vitals, kCurrentHp) = held.hp;
    Field<float>(vitals, kGreyHp) = held.grey;
    amount = held.amount;
}

SOS_CHEAT_SYSV int GodHp(SosCheatContext* context, SosCheatVector* vectors) {
    void* vitals = reinterpret_cast<void*>(context->rbx);
    if (!units[kGod].active.load(std::memory_order_relaxed) || !OnPlayer(vitals)) {
        return 0;
    }
    WriteVitals(vitals, vectors[0].f[0],
                HeldHealth(true, true, Field<float>(vitals, kMaxHp),
                           {Field<float>(vitals, kCurrentHp), Field<float>(vitals, kGreyHp), vectors[0].f[0]}));
    return 0;
}

SOS_CHEAT_SYSV int GodGrey(SosCheatContext* context, SosCheatVector* vectors) {
    void* vitals = reinterpret_cast<void*>(context->rbx);
    if (!units[kGod].active.load(std::memory_order_relaxed) || !OnPlayer(vitals)) {
        return 0;
    }
    WriteVitals(vitals, vectors[0].f[0],
                HeldGreyHealth(true, true, Field<float>(vitals, kMaxHp),
                               {Field<float>(vitals, kCurrentHp), Field<float>(vitals, kGreyHp), vectors[0].f[0]}));
    return 0;
}

SOS_CHEAT_SYSV int Spirit(SosCheatContext* context, SosCheatVector* vectors) {
    void* spirit = reinterpret_cast<void*>(context->rbx);
    if (!units[kSpirit].active.load(std::memory_order_relaxed) || !OnPlayer(spirit)) {
        return 0;
    }
    const Meter held = HeldSpirit(true, true, Field<float>(spirit, kMaxSpirit),
                                  {Field<float>(spirit, kCurrentSpirit), vectors[1].f[0]});
    if (held.current != Field<float>(spirit, kCurrentSpirit) || held.delta != vectors[1].f[0]) {
        NoteEffect(kSpirit);
    }
    Field<float>(spirit, kCurrentSpirit) = held.current;
    vectors[1].f[0] = held.delta;
    return 0;
}

enum class ManaPath { Offset, Event, Tick };

int HoldMana(ManaPath path, void* mana, void* source, float& value) {
    if (!units[kMagic].active.load() || !Alive(mana) || !std::isfinite(value)) {
        return 0;
    }
    const bool delta = path == ManaPath::Tick;
    const float current = Field<float>(mana, kCurrentMana);
    if (!std::isfinite(current) || value >= (delta ? 0.0f : current)) {
        return 0;
    }
    void* target = source;
    if (path == ManaPath::Offset) {
        target = game.get_game_object(mana, nullptr);
    } else if (delta) {
        target = source ? Field<void*>(source, kManaTickTarget) : nullptr;
    }
    const bool prevent = PlayerObject(target) && units[kMagic].active.load();
    if (prevent) {
        value = delta ? 0.0f : current;
        NoteEffect(kMagic);
    }
    return 0;
}

SOS_CHEAT_SYSV int Magic(SosCheatContext* context, SosCheatVector* vectors) {
    return HoldMana(ManaPath::Offset, reinterpret_cast<void*>(context->rbx), nullptr, vectors[0].f[0]);
}

SOS_CHEAT_SYSV int MagicEvent(SosCheatContext* context, SosCheatVector* vectors) {
    return HoldMana(ManaPath::Event, reinterpret_cast<void*>(context->r15), reinterpret_cast<void*>(context->r14),
                    vectors[0].f[0]);
}

SOS_CHEAT_SYSV int MagicTick(SosCheatContext* context, SosCheatVector* vectors) {
    return HoldMana(ManaPath::Tick, reinterpret_cast<void*>(context->rbx), reinterpret_cast<void*>(context->r14),
                    vectors[0].f[0]);
}

// EventModule_Damage::ApplyModule: scales the private cloned DamageConfig before TakeDamage runs,
// so no shared config is mutated and no host frame sits on the stack during death callbacks or unwinding.
SOS_CHEAT_SYSV int Damage(SosCheatContext* context, SosCheatVector*) {
    const int factor = units[kDamage].factor.load(std::memory_order_relaxed);
    void* args = reinterpret_cast<void*>(context->rbx);
    void* target = reinterpret_cast<void*>(context->r12);
    void* config = reinterpret_cast<void*>(context->r13);
    if (!units[kDamage].active.load(std::memory_order_relaxed) || factor <= kOff || args == nullptr || config == nullptr) {
        return 0;
    }
    void* source = Field<void*>(args, kArgsInstigator);
    float& damage = Field<float>(config, kDamageValue);
    const bool target_player = !Alive(target) || OnPlayer(target);
    if (!MultipliesHit(factor, PlayerObject(source), target_player, Field<uint8_t>(config, kUnmodifiableDamage) != 0, damage)) {
        return 0;
    }
    const float original = damage;
    damage = MultipliedDamage(factor, original);
    NoteEffect(kDamage);
    return 0;
}

// HitReactor::OnHitReceived: marks the player's HitEventData with the game's native hitAffectedBySuperArmor flag so
// HitReactionElement::CheckIfConditionsAreMet skips normal stun/stagger/knockdown while keeping allowedInSuperArmor.
SOS_CHEAT_SYSV int SuperArmorReact(SosCheatContext* context, SosCheatVector*) {
    if (!units[kSuperArmor].active.load(std::memory_order_relaxed)) {
        return 0;
    }
    void* hit = reinterpret_cast<void*>(context->rbx);
    void* reactor = context->rbp ? *reinterpret_cast<void**>(context->rbp - kHitReactorThisOffset) : nullptr;
    if (hit == nullptr || !SuperArmorActive(true, OnPlayer(reactor))) {
        return 0;
    }
    Field<uint8_t>(hit, kHitAffectedBySuperArmor) = 1;
    NoteEffect(kSuperArmor);
    return 0;
}

int SuperArmorSkip(bool applies) {
    if (applies) {
        NoteEffect(kSuperArmor);
    }
    return applies ? 1 : 0;
}

// Hittable::ExecuteHitEvent: zeros the player's hit-impulse vector before movement.ApplyForce(Vector2).
SOS_CHEAT_SYSV int SuperArmorImpulse(SosCheatContext* context, SosCheatVector* vectors) {
    if (!units[kSuperArmor].active.load(std::memory_order_relaxed)) {
        return 0;
    }
    void* movement = reinterpret_cast<void*>(context->r12);
    if (!SuperArmorActive(true, OnPlayer(movement))) {
        return 0;
    }
    vectors[0].f[0] = 0.0f;
    vectors[0].f[1] = 0.0f;
    return SuperArmorSkip(true);
}

// EventModule_ApplyKnockbackFromTrigger::ApplyKnockback: skips charaMove.ApplyForce(knockbackForce) for players.
SOS_CHEAT_SYSV int SuperArmorTriggerKnockback(SosCheatContext* context, SosCheatVector*) {
    if (!units[kSuperArmor].active.load(std::memory_order_relaxed)) {
        return 0;
    }
    void* movement = reinterpret_cast<void*>(context->rbx);
    return SuperArmorSkip(SuperArmorActive(true, OnPlayer(movement)));
}

// EventModule_ApplyImpulseFromLastReceivedHit::ApplyModule: skips ApplyForceToTarget for players.
SOS_CHEAT_SYSV int SuperArmorLastHitImpulse(SosCheatContext* context, SosCheatVector*) {
    if (!units[kSuperArmor].active.load(std::memory_order_relaxed)) {
        return 0;
    }
    void* target = reinterpret_cast<void*>(context->rdi);
    return SuperArmorSkip(SuperArmorActive(true, PlayerObject(target)));
}

// Replaces TickPseudoPhysics's call to GetSlopeAlignedVersionOfMovementDelta with the input delta, so only the input
// movement changes: gravity, knockback, scripted movement and root motion are added after it.
SOS_CHEAT_SYSV int Movement(SosCheatContext* context, SosCheatVector* vectors) {
    const int speed = units[kMovement].factor.load(std::memory_order_relaxed);
    if (!units[kMovement].active.load(std::memory_order_relaxed) || speed <= kOff) {
        return 0;
    }
    void* movement = reinterpret_cast<void*>(context->rdi);
    const SosVector2 aligned = game.slope_aligned(movement, {vectors[0].f[0], vectors[0].f[1]},
                                                  reinterpret_cast<void*>(context->rsi));
    const bool player = OnPlayer(movement);
    const Vector2 result = InputMovement(speed, player, {aligned.x, aligned.y});
    if (player) {
        NoteEffect(kMovement);
    }
    vectors[0].f[0] = result.x;
    vectors[0].f[1] = result.y;
    return 1;
}

// After the jump coroutine's GetJumpAngleAsForwardDirectionVector: its result times the jump magnitude is the jump's
// one impulse. Scripted launches do not come here.
SOS_CHEAT_SYSV int Jump(SosCheatContext* context, SosCheatVector* vectors) {
    const int factor = units[kJump].factor.load(std::memory_order_relaxed);
    if (!units[kJump].active.load(std::memory_order_relaxed) || factor <= kOff) {
        return 0;
    }
    void* state = reinterpret_cast<void*>(context->rbx);
    const bool player = OnPlayer(Field<void*>(state, kJumpContext));
    const Vector2 direction = JumpDirection(factor, player, {vectors[0].f[0], vectors[0].f[1]});
    if (player) {
        NoteEffect(kJump);
    }
    vectors[0].f[0] = direction.x;
    vectors[0].f[1] = direction.y;
    return 0;
}

// ---- Pass Through Gates ----------------------------------------------------------------------------------------------

using namespace sos::gatepass;

constexpr size_t kHitPlayerMovement = 0x30;  // EvaluateFilter's TryGetComponent<PlayerMovement> result, after the hit
constexpr size_t kHitNormal = 0x10;
constexpr size_t kHitColliderId = 0x20;
constexpr size_t kHitSize = 0x24;
constexpr size_t kInputX = 0x2c;  // MovementComponent.currentMovementInput.x
constexpr float kGateInput = 0.5f;
constexpr float kGateClearance = 0.01f;
constexpr float kGateAbandonDistance = 1.0f;
constexpr float kTeleportDistance = 1.0f;
constexpr int kGateAwayTicks = 30;
constexpr int kMaxPassMembers = 8;
constexpr int kMaxPassDecisions = 32;
constexpr int kPassDepth = 4;
constexpr int kDefaultLayer = 0;
constexpr int kNoBody = -1;
constexpr uint64_t kGateRequestMs = 250;
constexpr uint64_t kGateStaleMs = 500;

void* NameString(void* object) { return Alive(object) ? game.object_name(object, nullptr) : nullptr; }

void NameOf(void* object, char* out, size_t size) {
    size_t used = 0;
    void* name = NameString(object);
    if (name != nullptr) {
        const auto* chars = reinterpret_cast<const char16_t*>(static_cast<uint8_t*>(name) + 0x14);
        const int length = Field<int>(name, 0x10);
        for (int i = 0; i < length && used + 1 < size; ++i) {
            out[used++] = chars[i] >= 32 && chars[i] < 127 ? static_cast<char>(chars[i]) : '?';
        }
    }
    out[used] = '\0';
}

void* TransformOf(void* component) { return Alive(component) ? game.transform_of(component, nullptr) : nullptr; }
void* ParentOf(void* transform) { return Alive(transform) ? game.parent_of(transform, nullptr) : nullptr; }
int InstanceIdOf(void* object) { return Alive(object) ? game.instance_id(object, nullptr) : 0; }

// RaycastHit2D.collider resolves the instance ID: null once the collider is destroyed, and for anything that is not a Collider2D.
void* ColliderById(int id) {
    alignas(8) uint8_t hit[kHitSize] = {};
    std::memcpy(hit + kHitColliderId, &id, sizeof(id));
    return game.hit_collider(hit, nullptr);
}

bool Solid(void* collider) { return Alive(collider) && game.is_trigger(collider, nullptr) == 0; }

bool ColliderEnabled(void* collider) { return Alive(collider) && game.enabled(collider, nullptr) != 0; }

int BodyOf(void* collider) {
    void* body = Alive(collider) ? game.attached_rigidbody(collider, nullptr) : nullptr;
    return Alive(body) ? game.body_type(body, nullptr) : kNoBody;
}

struct PassDecision {
    int id = 0;
    Family family = Family::NoPass;
    int key = 0;
    int root_level = 0;
};

PassDecision Identify(void* collider, int id) {
    PassDecision decision;
    decision.id = id;
    void* transforms[kPassDepth] = {};
    NameSignal signals[kPassDepth];
    int levels = 0;
    for (void* transform = TransformOf(collider); levels < kPassDepth && Alive(transform);
         transform = ParentOf(transform), ++levels) {
        char name[64];
        NameOf(transform, name, sizeof(name));
        transforms[levels] = transform;
        signals[levels] = Signal(name);
    }
    if (levels == 0) {
        return decision;
    }
    void* game_object = Alive(collider) ? game.get_game_object(collider, nullptr) : nullptr;
    if (!Alive(game_object)) {
        return decision;
    }
    if (game.layer(game_object, nullptr) != kDefaultLayer) {
        return decision;
    }
    if (signals[0].excluded) {
        return decision;
    }
    for (int level = 1; level < levels; ++level) {
        if (signals[level].dropthrough) {
            return decision;
        }
    }
    Family family = Family::NoPass;
    int anchor = -1;
    for (int level = 0; level < levels; ++level) {
        const NameSignal& signal = signals[level];
        const bool counts =
            level == 0 ||
            (!signal.excluded && (signal.family == Family::Collider ? level == 1 && signal.collider_only : !signal.plural));
        if (signal.family != Family::NoPass && counts && (anchor < 0 || signal.family < family)) {
            family = signal.family;
            anchor = level;
        }
    }
    if (anchor < 0) {
        return decision;
    }
    if (KinematicRejected(family, BodyOf(collider))) {
        return decision;
    }
    int root = anchor;
    while (family != Family::Collider && root + 1 < levels && signals[root + 1].family == family &&
           !signals[root + 1].plural && !signals[root + 1].excluded) {
        ++root;
    }
    decision.family = family;
    decision.root_level = root;
    decision.key = InstanceIdOf(transforms[root]);
    return decision;
}

// Per scene, so a wall pressed against every frame is named once; instance IDs may name other objects in the next scene.
PassDecision decisions[kMaxPassDecisions];
int next_decision = 0;

PassDecision Decide(void* collider, int id) {
    if (id == 0) {
        return PassDecision{};
    }
    if (!Solid(collider)) {
        PassDecision none;
        none.id = id;
        return none;
    }
    for (const PassDecision& decision : decisions) {
        if (decision.id == id) {
            return decision;
        }
    }
    const PassDecision decision = Identify(collider, id);
    decisions[next_decision] = decision;
    next_decision = (next_decision + 1) % kMaxPassDecisions;
    return decision;
}

void Reject(int id) {
    for (PassDecision& decision : decisions) {
        if (decision.id == id) {
            decision.family = Family::NoPass;
        }
    }
}

Span HorizontalSpan(void* collider) {
    const SosBounds bounds = game.collider_bounds(collider, nullptr);
    return {bounds.center_x - bounds.extent_x, bounds.center_x + bounds.extent_x};
}

struct GateCrossing {
    uintptr_t player = 0;
    Family family = Family::NoPass;
    int direction = 0;  // -1 to the left, 1 to the right
    int players[2] = {};
    int members[kMaxPassMembers] = {};
    int member_count = 0;
    bool original[2][kMaxPassMembers] = {};
    uint64_t last_tick = 0;
    SosVector2 position{}, delta{};
    int away_ticks = 0;
};
GateCrossing crossing;
std::atomic<bool> crossing_open{false};

bool GateCrossingOpen() { return crossing_open.load(std::memory_order_relaxed); }

struct GateRequest {
    uintptr_t player = 0;
    int seed = 0;
    int direction = 0;
    uint64_t at = 0;
};
GateRequest request;

bool CrossingMember(int id) {
    for (int m = 0; m < crossing.member_count; ++m) {
        if (crossing.members[m] == id) {
            return true;
        }
    }
    return false;
}

void AddMember(int id) {
    if (id != 0 && !CrossingMember(id) && crossing.member_count < kMaxPassMembers) {
        crossing.members[crossing.member_count++] = id;
    }
}

void AddSolidColliders(void* transform, Family family) {
    void* game_object = Alive(transform) ? game.get_game_object(transform, nullptr) : nullptr;
    const int components = Alive(game_object) ? game.component_count(game_object, nullptr) : 0;
    for (int i = 0; i < components; ++i) {
        void* component = game.component_at(game_object, i, nullptr);
        const int id = InstanceIdOf(component);
        void* member = id != 0 ? ColliderById(id) : nullptr;
        if (Solid(member) && ColliderEnabled(member) && !KinematicRejected(family, BodyOf(member))) {
            AddMember(id);
        }
    }
}

void AddFamily(void* root, Family family) {
    AddSolidColliders(root, family);
    const int children = Alive(root) ? game.child_count(root, nullptr) : 0;
    for (int i = 0; i < children; ++i) {
        void* child = game.child_at(root, i, nullptr);
        char name[64];
        NameOf(child, name, sizeof(name));
        if (!Signal(name).excluded) {
            AddSolidColliders(child, family);
        }
    }
}

bool CrossingPlayerSpan(Span* span) {
    void* main = ColliderById(crossing.players[0]);
    if (!Alive(main)) {
        return false;
    }
    *span = HorizontalSpan(main);
    void* falling = ColliderById(crossing.players[1]);
    if (Alive(falling) && ColliderEnabled(falling)) {
        *span = Union(*span, HorizontalSpan(falling));
    }
    return true;
}

int FamilySpan(Span* family) {
    int live = 0;
    for (int m = 0; m < crossing.member_count; ++m) {
        void* member = ColliderById(crossing.members[m]);
        if (!Alive(member)) {
            continue;
        }
        const Span span = HorizontalSpan(member);
        *family = live == 0 ? span : Union(*family, span);
        ++live;
    }
    return live;
}

void SetPairs(bool ignore) {
    for (int p = 0; p < 2; ++p) {
        void* collider = ColliderById(crossing.players[p]);
        for (int m = 0; Alive(collider) && m < crossing.member_count; ++m) {
            void* member = ColliderById(crossing.members[m]);
            if (Alive(member)) {
                const uint8_t value = ignore || crossing.original[p][m] ? 1 : 0;
                game.ignore_collision(collider, member, value, nullptr);
            }
        }
    }
}

// -1 without that player collider.
int IgnoredPairs(int p) {
    void* collider = ColliderById(crossing.players[p]);
    if (!Alive(collider)) {
        return -1;
    }
    int ignored = 0;
    for (int m = 0; m < crossing.member_count; ++m) {
        void* member = ColliderById(crossing.members[m]);
        if (Alive(member) && game.get_ignore_collision(collider, member, nullptr) != 0) {
            ++ignored;
        }
    }
    return ignored;
}

const char* FamilyName(Family family) {
    switch (family) {
    case Family::Gate: return "gate";
    case Family::Barrier: return "barrier";
    case Family::Block: return "block";
    case Family::Collider: return "collider";
    case Family::NoPass: break;
    }
    return "none";
}

void EndCrossing(const char* reason) {
    if (crossing.family == Family::NoPass) {
        return;
    }
    const Family family = crossing.family;
    const int members = crossing.member_count;
    SetPairs(false);
    crossing = GateCrossing{};
    crossing_open.store(false, std::memory_order_relaxed);
    std::printf("Cheats: Pass Through Gates collisions restored (%s, %s, %d colliders)\n", reason,
                FamilyName(family), members);
}

void BeginCrossing(void* movement, int seed, int direction, uint64_t now) {
    void* seed_collider = ColliderById(seed);
    const PassDecision decision = Decide(seed_collider, seed);
    void* main = Field<void*>(movement, 0x90);
    if (decision.family == Family::NoPass || !Alive(main)) {
        return;
    }
    if (KinematicRejected(decision.family, BodyOf(seed_collider))) {
        Reject(seed);
        return;
    }
    void* root = TransformOf(seed_collider);
    for (int level = 0; level < decision.root_level; ++level) {
        root = ParentOf(root);
    }
    if (InstanceIdOf(root) != decision.key) {
        return;
    }
    crossing = GateCrossing{};
    crossing.player = reinterpret_cast<uintptr_t>(movement);
    crossing.family = decision.family;
    crossing.direction = direction;
    crossing.last_tick = now;
    crossing.position = game.my_position_2d(movement, nullptr);
    crossing.players[0] = InstanceIdOf(main);
    crossing.players[1] = InstanceIdOf(Field<void*>(movement, 0x178));
    AddMember(seed);
    AddFamily(root, decision.family);
    if (crossing.member_count == 0) {
        crossing = GateCrossing{};
        return;
    }
    for (int p = 0; p < 2; ++p) {
        void* collider = ColliderById(crossing.players[p]);
        for (int m = 0; Alive(collider) && m < crossing.member_count; ++m) {
            void* member = ColliderById(crossing.members[m]);
            crossing.original[p][m] =
                Alive(member) && game.get_ignore_collision(collider, member, nullptr) != 0;
        }
    }
    SetPairs(true);
    crossing_open.store(true, std::memory_order_relaxed);
    NoteEffect(kGate);
    char name[64];
    NameOf(root, name, sizeof(name));
    std::printf("Cheats: Pass Through Gates crossing started (%s \"%s\", %d colliders, %d pairs)\n",
                FamilyName(decision.family), name, crossing.member_count, crossing.member_count * 2);
}

void BeginCrossingWhenOn(void* movement, int seed, int direction, uint64_t now) {
    const std::lock_guard guard(gate_lifecycle);
    if (units[kGate].active.load(std::memory_order_relaxed)) {
        BeginCrossing(movement, seed, direction, now);
    }
}

void ContinueCrossing(void* movement, SosVector2 delta, uint64_t now, bool on) {
    const SosVector2 position = game.my_position_2d(movement, nullptr);
    Span player{}, family{};
    const bool player_live = InstanceIdOf(Field<void*>(movement, 0x90)) == crossing.players[0] &&
                             InstanceIdOf(Field<void*>(movement, 0x178)) == crossing.players[1] &&
                             CrossingPlayerSpan(&player);
    const int live = player_live ? FamilySpan(&family) : 0;
    const bool teleported = std::fabs(position.x - crossing.position.x - crossing.delta.x) > kTeleportDistance ||
                            std::fabs(position.y - crossing.position.y - crossing.delta.y) > kTeleportDistance;
    // A tick gap means a world transition, physics lock or pause.
    bool end = now - crossing.last_tick > kGateStaleMs || !player_live || live < crossing.member_count || teleported;
    if (!end) {
        const bool past = Past(player, family, crossing.direction, kGateClearance);
        if (!on) {
            // Off waits until the player is out of the gate, then gives the collisions back.
            end = past || !Overlaps(player, family);
        } else if (past) {
            end = true;
        } else if (Before(player, family, crossing.direction) > kGateClearance) {
            const bool toward = Field<float>(movement, kInputX) * static_cast<float>(crossing.direction) >= kGateInput;
            crossing.away_ticks = toward ? 0 : crossing.away_ticks + 1;
            end = crossing.away_ticks >= kGateAwayTicks ||
                  Before(player, family, crossing.direction) > kGateAbandonDistance;
        } else {
            crossing.away_ticks = 0;
        }
    }
    if (end) {
        EndCrossing(on ? "crossing completed" : "disabled after the crossing");
        return;
    }
    const int falling = IgnoredPairs(1);
    if (IgnoredPairs(0) < live || (falling >= 0 && falling < live)) {
        SetPairs(true);
    }
    crossing.last_tick = now;
    crossing.position = position;
    crossing.delta = delta;
}

void GatePassTick(void* movement, SosVector2 delta) {
    const auto player = reinterpret_cast<uintptr_t>(movement);
    const uint64_t now = NowMs();
    if (crossing.family != Family::NoPass && crossing.player != player) {
        if (now - crossing.last_tick < kGateStaleMs) {
            return;
        }
        EndCrossing("other player");
    }
    const bool on = units[kGate].active.load(std::memory_order_relaxed);
    if (crossing.family != Family::NoPass) {
        ContinueCrossing(movement, delta, now, on);
        return;
    }
    const GateRequest pending = request;
    request = GateRequest{};
    if (!on) {
        return;
    }
    // PS4's LazyPlayerPhysicsContactMap caches coverage floats, not a PlayerPhysicsContactMap; CollisionBlockedAhead is
    // the only safe source of a gate collider.
    if (pending.seed != 0 && pending.player == player && now - pending.at <= kGateRequestMs) {
        BeginCrossingWhenOn(movement, pending.seed, pending.direction, now);
    }
    if (crossing.family != Family::NoPass) {
        crossing.delta = delta;
    }
}

// Instance IDs may name other objects in the next scene: the crossing ends while the old scene is still intact.
void ForgetGates(const char* reason) {
    if (crossing.family != Family::NoPass) {
        EndCrossing(reason);
    }
    request = GateRequest{};
    for (PassDecision& decision : decisions) {
        decision = PassDecision{};
    }
    next_decision = 0;
}

bool WorldTransitionLock(void* lock_id) {
    constexpr char kLock[] = "WorldTransitioning";
    if (lock_id == nullptr || Field<int>(lock_id, 0x10) != static_cast<int>(sizeof(kLock) - 1)) {
        return false;
    }
    const auto* chars = reinterpret_cast<const char16_t*>(static_cast<uint8_t*>(lock_id) + 0x14);
    for (size_t i = 0; i + 1 < sizeof(kLock); ++i) {
        if (chars[i] != static_cast<char16_t>(kLock[i])) {
            return false;
        }
    }
    return true;
}

SOS_CHEAT_SYSV int GateMove(SosCheatContext* context, SosCheatVector* vectors) {
    void* movement = reinterpret_cast<void*>(context->rdi);
    const SosVector2 delta{vectors[0].f[0], vectors[0].f[1]};
    GatePassTick(movement, delta);
    game.move_position(movement, delta, nullptr);
    return 1;
}

// Replaces CollisionBlockedAhead's hit.collider. For the player with Pass Through Gates on and the stick pointing into it,
// a gate hit reads as no hit, so the movement states keep moving toward the gate; any other evaluation sees the collider.
SOS_CHEAT_SYSV int GateBlocked(SosCheatContext* context, SosCheatVector*) {
    auto* hit = reinterpret_cast<uint8_t*>(context->rdi);
    void* collider = hit != nullptr ? game.hit_collider(hit, nullptr) : nullptr;
    void* movement = hit != nullptr ? Field<void*>(hit, kHitPlayerMovement) : nullptr;
    if (collider == nullptr || movement == nullptr) {
        return 0;
    }
    const int id = Field<int>(hit, kHitColliderId);
    const auto player = reinterpret_cast<uintptr_t>(movement);
    if (crossing.player == player && CrossingMember(id)) {
        context->rax = 0;
        return 1;
    }
    if (!units[kGate].active.load(std::memory_order_relaxed) || !Alive(movement)) {
        return 0;
    }
    const float input = Field<float>(movement, kInputX);
    const SosVector2 normal = Field<SosVector2>(hit, kHitNormal);
    if (std::fabs(input) < kGateInput || !OnPlayer(movement)) {
        return 0;
    }
    const PassDecision decision = Decide(collider, id);
    if (input * normal.x >= 0.0f || decision.family == Family::NoPass) {
        return 0;
    }
    request = {player, id, input < 0.0f ? -1 : 1, NowMs()};
    context->rax = 0;
    return 1;
}

// Observes SetPhysicsLockState after its prologue (movement in rbx, lock ID in r14, enabled in r15d): the player's
// WorldTransitioning lock turns on before the old scene is torn down.
SOS_CHEAT_SYSV int GatePhysicsLock(SosCheatContext* context, SosCheatVector*) {
    if ((context->r15 & 0xff) != 0 && WorldTransitionLock(reinterpret_cast<void*>(context->r14)) &&
        OnPlayer(reinterpret_cast<void*>(context->rbx))) {
        ForgetGates("world transition");
    }
    return 0;
}

// ---- item actions ----------------------------------------------------------------------------------------------------

enum : int { kIdle, kQueued, kRunning };
std::atomic<int> wallet_state{kIdle};
std::atomic<int> wallet_action{0};
std::atomic<uint64_t> wallet_requested{0};
std::atomic<const char*> notices[kActionCount]{};
std::atomic<uint64_t> notice_until[kActionCount]{};

void Notice(Action action, const char* text) {
    notices[Index(action)].store(text);
    notice_until[Index(action)].store(NowMs() + kNoticeMs);
}

const char* Give(Action action, void* controller, const char** item) {
    void* player = game.get_pawn(controller, nullptr);
    if (!Alive(player)) {
        return "no player";
    }
    void* wallet = game.try_get_wallet(player, nullptr);
    if (wallet == nullptr) {
        return "no player wallet";
    }
    const auto ids = ActionItems(action);
    const int64_t amount = ActionAmount(action);
    void* items[std::size(kUpgradeMaterialIds)] = {};
    for (size_t i = 0; i < ids.size(); ++i) {
        *item = ids[i];
        void* id = game.string_new(ids[i]);
        items[i] = id != nullptr ? game.item_by_id(id, nullptr) : nullptr;
        if (!Alive(items[i])) {
            return "item not found";
        }
        const int64_t current = Field<void*>(wallet, kWalletCount) != nullptr ? game.wallet_amount(wallet, items[i], nullptr) : 0;
        if (!AdditionFits(current, amount)) {
            return "count at the largest number it can hold";
        }
    }
    *item = nullptr;
    const bool announce = action == Action::AddBloodOrbs;
    const SosNullableBool hide{static_cast<uint8_t>(!announce), static_cast<uint8_t>(!announce)};
    for (size_t i = 0; i < ids.size(); ++i) {
        game.wallet_add(wallet, items[i], amount, hide, nullptr);
    }
    return nullptr;
}

void RemoveWalletHook() {
    Disable(kWallet);
    if (units[kWallet].failed) {
        units[kWallet].available = false;
        units[kWallet].why = "PlayerController.Update is still patched";
    }
}

void Finish(Action action, const char* failure, const char* item) {
    if (failure == nullptr) {
        NoteEffect(kWallet);
        std::printf("Cheats: %s %s\n", Info(action).label, Info(action).done);
        Notice(action, Info(action).done);
        MarkUsed();
        NoteActivity(SOS_CHEAT_ACTIVITY_ITEM);
    } else {
        std::printf("Cheats: %s not added (%s%s%s)\n", Info(action).label, failure, item ? ": " : "", item ? item : "");
        Notice(action, kUnavailable);
    }
}

// PlayerController.Update, only while an action waits: player 1's controller runs it once.
SOS_CHEAT_SYSV int WalletTick(SosCheatContext* context, SosCheatVector*) {
    void* controller = reinterpret_cast<void*>(context->rdi);
    int state = wallet_state.load();
    if (state != kQueued || !Alive(controller) || game.player_index(controller, nullptr) != 0 ||
        !wallet_state.compare_exchange_strong(state, kRunning)) {
        return 0;
    }
    const Action action = static_cast<Action>(wallet_action.load());
    const char* item = nullptr;
    const char* failure = Give(action, controller, &item);
    {
        const std::lock_guard guard(lock);
        RemoveWalletHook();
    }
    wallet_state.store(kIdle);
    Finish(action, failure, item);
    return 0;
}

void ExpireAction(uint64_t now) {
    int state = wallet_state.load();
    if (state != kQueued || now < wallet_requested.load() + kActionWaitMs || !wallet_state.compare_exchange_strong(state, kIdle)) {
        return;
    }
    const std::lock_guard guard(lock);
    const bool hook_ran = RunsSinceOn(kWallet) != 0;
    RemoveWalletHook();
    Finish(static_cast<Action>(wallet_action.load()),
           hook_ran ? "no player in the game" : "the game did not run the PlayerController.Update hook", nullptr);
}

template <int Site, SosCheatHandler Handler>
SOS_CHEAT_SYSV int Counted(SosCheatContext* context, SosCheatVector* vectors) {
    static_assert(UnitOfSite(Site) != kUnitCount, "every site belongs to a cheat");
    NoteRun(UnitOfSite(Site));
    return Handler(context, vectors);
}

constexpr SosCheatHandler kHandlers[SOS_CHEAT_SITE_COUNT] = {
    Counted<SOS_CHEAT_SITE_GOD_HP, GodHp>,
    Counted<SOS_CHEAT_SITE_GOD_GREY, GodGrey>,
    Counted<SOS_CHEAT_SITE_SPIRIT, Spirit>,
    Counted<SOS_CHEAT_SITE_MAGIC, Magic>,
    Counted<SOS_CHEAT_SITE_DAMAGE, Damage>,
    Counted<SOS_CHEAT_SITE_MOVEMENT, Movement>,
    Counted<SOS_CHEAT_SITE_JUMP, Jump>,
    Counted<SOS_CHEAT_SITE_GATE_MOVE, GateMove>,
    Counted<SOS_CHEAT_SITE_GATE_BLOCKED, GateBlocked>,
    Counted<SOS_CHEAT_SITE_GATE_LOCK, GatePhysicsLock>,
    Counted<SOS_CHEAT_SITE_WALLET_TICK, WalletTick>,
    Counted<SOS_CHEAT_SITE_SUPER_ARMOR_REACT, SuperArmorReact>,
    Counted<SOS_CHEAT_SITE_SUPER_ARMOR_IMPULSE, SuperArmorImpulse>,
    Counted<SOS_CHEAT_SITE_SUPER_ARMOR_TRIGGER_KB, SuperArmorTriggerKnockback>,
    Counted<SOS_CHEAT_SITE_SUPER_ARMOR_LAST_IMPULSE, SuperArmorLastHitImpulse>,
    Counted<SOS_CHEAT_SITE_MAGIC_EVENT, MagicEvent>,
    Counted<SOS_CHEAT_SITE_MAGIC_TICK, MagicTick>,
};

std::string ReadFile(const char* path) {
    std::ifstream in(path ? path : "", std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

} // namespace

namespace {

SosCheatBindings guest_targets{};

SosCheatBindings ResolveBindings(uint8_t* image, const SosCheatBuild* build) {
    const auto at = [&](int function) { return image + build->functions[function].begin; };
    SosCheatBindings b{};
    b.get_game_object = reinterpret_cast<decltype(b.get_game_object)>(at(SOS_CHEAT_FN_GET_GAME_OBJECT));
    b.is_player = reinterpret_cast<decltype(b.is_player)>(at(SOS_CHEAT_FN_IS_PLAYER));
    b.get_pawn = reinterpret_cast<decltype(b.get_pawn)>(at(SOS_CHEAT_FN_GET_PAWN));
    b.player_index = reinterpret_cast<decltype(b.player_index)>(at(SOS_CHEAT_FN_PLAYER_INDEX));
    b.try_get_wallet = reinterpret_cast<decltype(b.try_get_wallet)>(at(SOS_CHEAT_FN_TRY_GET_WALLET));
    b.item_by_id = reinterpret_cast<decltype(b.item_by_id)>(at(SOS_CHEAT_FN_ITEM_BY_ID));
    b.wallet_amount = reinterpret_cast<decltype(b.wallet_amount)>(at(SOS_CHEAT_FN_WALLET_AMOUNT));
    b.wallet_add = reinterpret_cast<decltype(b.wallet_add)>(at(SOS_CHEAT_FN_WALLET_ADD));
    b.slope_aligned = reinterpret_cast<decltype(b.slope_aligned)>(at(SOS_CHEAT_FN_SLOPE_ALIGNED));
    b.string_new = reinterpret_cast<decltype(b.string_new)>(image + build->string_new);
    b.transform_of = reinterpret_cast<decltype(b.transform_of)>(at(SOS_CHEAT_FN_TRANSFORM_OF));
    b.parent_of = reinterpret_cast<decltype(b.parent_of)>(at(SOS_CHEAT_FN_PARENT_OF));
    b.child_count = reinterpret_cast<decltype(b.child_count)>(at(SOS_CHEAT_FN_CHILD_COUNT));
    b.child_at = reinterpret_cast<decltype(b.child_at)>(at(SOS_CHEAT_FN_CHILD_AT));
    b.object_name = reinterpret_cast<decltype(b.object_name)>(at(SOS_CHEAT_FN_OBJECT_NAME));
    b.layer = reinterpret_cast<decltype(b.layer)>(at(SOS_CHEAT_FN_LAYER));
    b.instance_id = reinterpret_cast<decltype(b.instance_id)>(at(SOS_CHEAT_FN_INSTANCE_ID));
    b.hit_collider = reinterpret_cast<decltype(b.hit_collider)>(at(SOS_CHEAT_FN_HIT_COLLIDER));
    b.is_trigger = reinterpret_cast<decltype(b.is_trigger)>(at(SOS_CHEAT_FN_IS_TRIGGER));
    b.enabled = reinterpret_cast<decltype(b.enabled)>(at(SOS_CHEAT_FN_ENABLED));
    b.attached_rigidbody = reinterpret_cast<decltype(b.attached_rigidbody)>(at(SOS_CHEAT_FN_ATTACHED_RIGIDBODY));
    b.body_type = reinterpret_cast<decltype(b.body_type)>(at(SOS_CHEAT_FN_BODY_TYPE));
    b.collider_bounds = reinterpret_cast<decltype(b.collider_bounds)>(at(SOS_CHEAT_FN_COLLIDER_BOUNDS));
    b.ignore_collision = reinterpret_cast<decltype(b.ignore_collision)>(at(SOS_CHEAT_FN_IGNORE_COLLISION));
    b.get_ignore_collision = reinterpret_cast<decltype(b.get_ignore_collision)>(at(SOS_CHEAT_FN_GET_IGNORE_COLLISION));
    b.component_count = reinterpret_cast<decltype(b.component_count)>(at(SOS_CHEAT_FN_COMPONENT_COUNT));
    b.component_at = reinterpret_cast<decltype(b.component_at)>(at(SOS_CHEAT_FN_COMPONENT_AT));
    b.move_position = reinterpret_cast<decltype(b.move_position)>(at(SOS_CHEAT_FN_MOVE_POSITION));
    b.my_position_2d = reinterpret_cast<decltype(b.my_position_2d)>(at(SOS_CHEAT_FN_MY_POSITION_2D));
    return b;
}

void RedirectBindings(SosCheatBindings& b) {
    sos_guest::Redirect<SosCheatBindings, &guest_targets,
                       &SosCheatBindings::get_game_object,
                       &SosCheatBindings::is_player,
                       &SosCheatBindings::get_pawn,
                       &SosCheatBindings::player_index,
                       &SosCheatBindings::try_get_wallet,
                       &SosCheatBindings::item_by_id,
                       &SosCheatBindings::wallet_amount,
                       &SosCheatBindings::wallet_add,
                       &SosCheatBindings::slope_aligned,
                       &SosCheatBindings::string_new,
                       &SosCheatBindings::transform_of,
                       &SosCheatBindings::parent_of,
                       &SosCheatBindings::child_count,
                       &SosCheatBindings::child_at,
                       &SosCheatBindings::object_name,
                       &SosCheatBindings::layer,
                       &SosCheatBindings::instance_id,
                       &SosCheatBindings::hit_collider,
                       &SosCheatBindings::is_trigger,
                       &SosCheatBindings::enabled,
                       &SosCheatBindings::attached_rigidbody,
                       &SosCheatBindings::body_type,
                       &SosCheatBindings::collider_bounds,
                       &SosCheatBindings::ignore_collision,
                       &SosCheatBindings::get_ignore_collision,
                       &SosCheatBindings::component_count,
                       &SosCheatBindings::component_at,
                       &SosCheatBindings::move_position,
                       &SosCheatBindings::my_position_2d>(b);
}

} // namespace

extern "C" {

void runtime_cheats_note_item(void) {
    MarkUsed();
    NoteActivity(SOS_CHEAT_ACTIVITY_ITEM);
}

void runtime_cheats_note_gameplay_mod(void) {
    gameplay_mod.store(true);
    MarkUsed();
}

void runtime_cheats_set_online(int online) {
    const std::lock_guard guard(lock);
    online_locked.store(online != 0, std::memory_order_relaxed);
    if (!online) return;
    if (GateCrossingOpen()) EndCrossing("Online Play");
    for (int id = 0; id < kUnitCount; ++id) {
        units[id].factor.store(kOff);
        units[id].pending = false;
        Disable(UnitId(id));
    }
    saved = Saved{};
    session.Reset();
    wallet_state.store(kIdle);
    for (size_t action = 0; action < kActionCount; ++action) {
        notices[action].store(nullptr);
        notice_until[action].store(0);
    }
}

int runtime_cheats_online_locked(void) { return online_locked.load(std::memory_order_relaxed) ? 1 : 0; }

void runtime_cheats_install_build(uint8_t* image, uint64_t size, const SosCheatBuild* build, uint8_t* stubs,
                                  size_t stubs_size, const SosCheatBindings* bindings, char* message, size_t message_size) {
    const std::lock_guard guard(lock);
    if (online_locked.load(std::memory_order_relaxed)) {
        if (message && message_size) std::snprintf(message, message_size, "skipped for Online Play");
        return;
    }
    int ready = 0;
    std::string unavailable;
    for (int id = 0; id < kUnitCount; ++id) {
        Unit& unit = units[id];
        const UnitSpec& spec = kSpecs[id];
        unit.available = false;
        unit.active.store(false);
        unit.factor.store(kOff);
        unit.failed = false;
        unit.pending = false;
        unit.detour_count = 0;
        const char* why = build ? nullptr : "not a supported game build";
        if (!why && !sos_cheat_functions_verify(image, size, build, spec.functions, size_t(spec.function_count), &why)) {
            why = why ? why : "game function not recognised";
        }
        for (int s = 0; !why && s < spec.site_count; ++s) {
            const int site = spec.sites[s];
            uint8_t* stub = stubs ? stubs + size_t(site) * SOS_CHEAT_STUB_SIZE : nullptr;
            if (!sos_cheat_site_verify(image, size, build, site, &why)) {
                break;
            }
            if (!stubs || stubs_size < size_t(site + 1) * SOS_CHEAT_STUB_SIZE ||
                !sos_cheat_stub_build(stub, SOS_CHEAT_STUB_SIZE, image, &build->sites[site], kHandlers[site]) ||
                !sos_cheat_detour_prepare(&unit.detours[s], image, &build->sites[site], stub)) {
                why = "no room for its stub near the game code";
                break;
            }
            unit.detour_count = s + 1;
        }
        unit.why = why ? why : "";
        unit.available = why == nullptr;
        if (unit.available) {
            ++ready;
        } else {
            unavailable += std::string(unavailable.empty() ? "" : "; ") + spec.name + ": " + unit.why;
        }
    }
    if (build) {
        game = bindings ? *bindings : ResolveBindings(image, build);
        RedirectBindings(game);
    }
    if (units[kSuperArmor].available) {
        std::printf("Cheats: Super Armor ready\n");
    }
    if (units[kGate].available) {
        std::printf("Cheats: Pass Through Gates ready\n");
    }
    any_available.store(ready > 0);
    if (message && message_size) {
        std::snprintf(message, message_size, "%d of %d ready for %s%s%s", ready, int(kUnitCount), build ? build->build : "this build",
                      unavailable.empty() ? "" : "; unavailable: ", unavailable.c_str());
    }
}

void runtime_cheats_install(uint8_t* image, uint64_t size, const char* build_key, uint8_t* stubs, size_t stubs_size,
                            char* message, size_t message_size) {
    runtime_cheats_install_build(image, size, sos_cheat_build(build_key), stubs, stubs_size, nullptr, message, message_size);
}

void runtime_cheats_start_text(const char* settings_text) {
    const std::lock_guard guard(lock);
    if (GateCrossingOpen()) {
        EndCrossing("new session");
    }
    for (Unit& unit : units) {
        unit.pending = false;
    }
    const Saved parsed = ParseSaved(settings_text ? settings_text : "");
    settings_configured.store(!(parsed == Saved{}), std::memory_order_relaxed);
    if (online_locked.load(std::memory_order_relaxed)) {
        saved = Saved{};
        session.Reset();
        std::printf("Cheats: disabled for Online Play\n");
        return;
    }
    saved = parsed;
    session.Reset();
    for (const ToggleInfo& info : kToggles) {
        const bool on = session.Effective(info.toggle, saved);
        if (!SetToggleUnit(UnitOf(info.toggle), on) && on) {
            std::printf("Cheats: %s unavailable: %s\n", info.label, units[UnitOf(info.toggle)].why);
        }
    }
    for (const MultiplierInfo& info : kMultipliers) {
        const int value = session.Effective(info.multiplier, saved);
        if (!SetFactorUnit(UnitOf(info.multiplier), value) && value > kOff) {
            std::printf("Cheats: %s unavailable: %s\n", info.label, units[UnitOf(info.multiplier)].why);
        }
    }
    const std::string active = ActiveSummary();
    std::printf("Cheats: %s\n", active.empty() ? "off" : ("active " + active).c_str());
}

void runtime_cheats_start(const char* settings_file) { runtime_cheats_start_text(ReadFile(settings_file).c_str()); }

int runtime_cheat_saved_toggle(int toggle) {
    const std::lock_guard guard(lock);
    return toggle >= 0 && size_t(toggle) < kToggleCount && saved.toggles[size_t(toggle)] ? 1 : 0;
}

int runtime_cheat_saved_multiplier(int multiplier) {
    const std::lock_guard guard(lock);
    return multiplier >= 0 && size_t(multiplier) < kMultiplierCount ? saved.multipliers[size_t(multiplier)] : kOff;
}

int runtime_cheat_toggle_state(int toggle) {
    return toggle >= 0 && size_t(toggle) < kToggleCount ? StateOf(UnitOf(static_cast<Toggle>(toggle))) : SOS_CHEAT_UNAVAILABLE;
}

int runtime_cheat_multiplier_state(int multiplier) {
    return multiplier >= 0 && size_t(multiplier) < kMultiplierCount ? StateOf(UnitOf(static_cast<Multiplier>(multiplier)))
                                                                     : SOS_CHEAT_UNAVAILABLE;
}

int runtime_cheat_multiplier_value(int multiplier) {
    if (multiplier < 0 || size_t(multiplier) >= kMultiplierCount ||
        online_locked.load(std::memory_order_relaxed)) {
        return kOff;
    }
    const Unit& unit = units[UnitOf(static_cast<Multiplier>(multiplier))];
    return unit.active.load() ? unit.factor.load() : kOff;
}

int runtime_cheat_action_state(int action) {
    if (online_locked.load(std::memory_order_relaxed)) return SOS_CHEAT_OFF;
    if (action < 0 || size_t(action) >= kActionCount || !units[kWallet].available) {
        return SOS_CHEAT_UNAVAILABLE;
    }
    return wallet_state.load() != kIdle ? SOS_CHEAT_PENDING : SOS_CHEAT_OFF;
}

const char* runtime_cheat_action_notice(int action) {
    if (action < 0 || size_t(action) >= kActionCount || NowMs() >= notice_until[action].load()) {
        return nullptr;
    }
    return notices[action].load();
}

void runtime_cheat_toggle(int toggle) {
    if (online_locked.load(std::memory_order_relaxed) || toggle < 0 || size_t(toggle) >= kToggleCount) {
        return;
    }
    const std::lock_guard guard(lock);
    const Toggle which = static_cast<Toggle>(toggle);
    const UnitId id = UnitOf(which);
    const bool on = !(units[id].active.load() || units[id].pending || units[id].failed);
    if (!SetToggleUnit(id, on)) {
        std::printf("Cheats: %s unavailable: %s\n", Info(which).label, units[id].why);
        return;
    }
    session.Set(which, saved, on);
    std::printf("Cheats: %s %s (this session)\n", Info(which).label,
                StateOf(id) == SOS_CHEAT_FAILED ? kFailed : (on ? "On" : "Off"));
}

void runtime_cheat_cycle(int multiplier) {
    if (online_locked.load(std::memory_order_relaxed) || multiplier < 0 || size_t(multiplier) >= kMultiplierCount) {
        return;
    }
    const std::lock_guard guard(lock);
    const Multiplier which = static_cast<Multiplier>(multiplier);
    const UnitId id = UnitOf(which);
    const int current = units[id].active.load() ? units[id].factor.load() : kOff;
    const int next = NextChoice(which, current);
    if (!SetFactorUnit(id, next)) {
        std::printf("Cheats: %s unavailable: %s\n", Info(which).label, units[id].why);
        return;
    }
    session.Set(which, saved, next);
    std::printf("Cheats: %s %s (this session)\n", Info(which).label,
                StateOf(id) == SOS_CHEAT_FAILED ? kFailed : ChoiceLabel(which, next));
}

void runtime_cheat_action(int action) {
    if (online_locked.load(std::memory_order_relaxed) || action < 0 || size_t(action) >= kActionCount) {
        return;
    }
    const Action which = static_cast<Action>(action);
    const uint64_t now = NowMs();
    ExpireAction(now);
    const std::lock_guard guard(lock);
    if (!units[kWallet].available) {
        Notice(which, kUnavailable);
        return;
    }
    if (wallet_state.load() != kIdle) {
        Notice(which, kBusy);
        return;
    }
    wallet_action.store(action);
    wallet_requested.store(now);
    wallet_state.store(kQueued);
    if (!Enable(kWallet)) {
        wallet_state.store(kIdle);
        Finish(which, "the game code could not be patched", nullptr);
    }
}

void runtime_cheats_frame(void) {
    ExpireAction(NowMs());
    if (units[kGate].pending && !GateCrossingOpen()) {
        const std::lock_guard guard(lock);
        Disable(kGate);
        std::printf("Cheats: %s %s\n", kSpecs[kGate].name,
                    StateOf(kGate) == SOS_CHEAT_FAILED ? kFailed : "Off");
    }
}

int runtime_cheats_used(void) { return used.load() ? 1 : 0; }

void runtime_cheats_set_activity_sink(void (*sink)(int kind)) { activity_sink.store(sink, std::memory_order_release); }

int runtime_cheats_gameplay_active(void) {
    if (gameplay_mod.load(std::memory_order_relaxed)) return 1;
    for (int id = 0; id < kUnitCount; ++id) {
        if (id != kWallet && units[id].active.load(std::memory_order_relaxed)) return 1;
    }
    return 0;
}

int runtime_cheats_configured(void) {
    if (settings_configured.load(std::memory_order_relaxed)) return 1;
    for (size_t toggle = 0; toggle < kToggleCount; ++toggle) {
        if (runtime_cheat_saved_toggle(int(toggle))) return 1;
    }
    for (size_t multiplier = 0; multiplier < kMultiplierCount; ++multiplier) {
        if (runtime_cheat_saved_multiplier(int(multiplier)) != kOff) return 1;
    }
    return 0;
}

int runtime_cheats_available(void) { return any_available.load() ? 1 : 0; }

SosCheatActivity runtime_cheat_toggle_activity(int toggle) {
    if (toggle < 0 || size_t(toggle) >= kToggleCount) return {};
    const Activity& a = activity[UnitOf(static_cast<Toggle>(toggle))];
    return {a.runs.load(std::memory_order_relaxed), a.effects.load(std::memory_order_relaxed)};
}

SosCheatActivity runtime_cheat_multiplier_activity(int multiplier) {
    if (multiplier < 0 || size_t(multiplier) >= kMultiplierCount) return {};
    const Activity& a = activity[UnitOf(static_cast<Multiplier>(multiplier))];
    return {a.runs.load(std::memory_order_relaxed), a.effects.load(std::memory_order_relaxed)};
}

} // extern "C"
