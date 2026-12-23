// Cheats, headless: the model (defaults, saved values, session overrides), the rules each hook applies, the F10 menu
// model, the detour engine and the real handlers executed on synthetic code that holds the game's own site
// instructions, the item actions, and the site tables of CUSA57767 1.00 and 1.01 on their real boot images.
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "build_images.h"
#include "guest_start.h"
#include "runtime_cheats.h"
#include "runtime_cheats_abi.h"
#include "sos_cheat_menu.h"
#include "sos_gate_pass.h"
#include "sos_cheat_patch.h"
#include "sos_cheats.h"

namespace fs = std::filesystem;
namespace cheats = sos::cheats;

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const std::string& name) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("  [fail] %s\n", name.c_str());
    }
}

uint64_t Fnv(const uint8_t* data, size_t size) {
    uint64_t hash = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < size; ++i) hash = (hash ^ data[i]) * 0x100000001b3ull;
    return hash;
}

enum class Access { ReadWrite, ReadExecute, ReadWriteExecute };

uint8_t* MapCode(size_t size) {
#ifdef _WIN32
    return static_cast<uint8_t*>(VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
#else
    void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? nullptr : static_cast<uint8_t*>(p);
#endif
}

void UnmapCode(uint8_t* base, size_t size) {
    sos_guest_code_changed(base, size);
#ifdef _WIN32
    (void)size;
    VirtualFree(base, 0, MEM_RELEASE);
#else
    munmap(base, size);
#endif
}

void ProtectCode(uint8_t* base, size_t size, Access access) {
#ifdef _WIN32
    const DWORD mode = access == Access::ReadWrite     ? PAGE_READWRITE
                       : access == Access::ReadExecute ? PAGE_EXECUTE_READ
                                                       : PAGE_EXECUTE_READWRITE;
    DWORD old = 0;
    VirtualProtect(base, size, mode, &old);
#else
    const int mode = access == Access::ReadWrite     ? PROT_READ | PROT_WRITE
                     : access == Access::ReadExecute ? PROT_READ | PROT_EXEC
                                                     : PROT_READ | PROT_WRITE | PROT_EXEC;
    mprotect(base, size, mode);
#endif
    if (access != Access::ReadWrite) sos_guest_code_changed(base, size);
}

// ---- model ------------------------------------------------------------------------------------------------------------

void TestModel() {
    const cheats::Saved none = cheats::ParseSaved("");
    for (const cheats::ToggleInfo& info : cheats::kToggles) {
        Check(!none.toggles[cheats::Index(info.toggle)], std::string(info.label) + " is Off by default");
        Check(std::string_view(info.key).starts_with("cheat_"), std::string(info.label) + " key is a cheat_ key");
    }
    for (const cheats::MultiplierInfo& info : cheats::kMultipliers) {
        Check(none.multipliers[cheats::Index(info.multiplier)] == cheats::kOff, std::string(info.label) + " is Off by default");
        Check(info.choices[0].value == cheats::kOff && std::string(info.choices[0].label) == "Off",
              std::string(info.label) + " lists Off first");
    }
    std::set<std::string> keys;
    for (const auto& t : cheats::kToggles) keys.insert(t.key);
    for (const auto& m : cheats::kMultipliers) keys.insert(m.key);
    Check(keys.size() == cheats::kToggleCount + cheats::kMultiplierCount, "every saved key is distinct");
    for (const auto& a : cheats::kActions) {
        Check(!keys.contains(a.label) && std::string(a.label).find("cheat_") == std::string::npos,
              std::string(a.label) + " is an action, not a saved setting");
    }

    const auto values = [](cheats::Multiplier m) {
        std::vector<int> out;
        for (const cheats::Choice& c : cheats::Info(m).choices) out.push_back(c.value);
        return out;
    };
    Check(values(cheats::Multiplier::Damage) == std::vector<int>{1, 2, 4, 6, 10},
          "Damage Multiplier is Off, 2x, 4x, 6x, 10x");
    Check(values(cheats::Multiplier::MovementSpeed) == std::vector<int>{1, 2}, "Movement Speed is Off, 2x");
    Check(values(cheats::Multiplier::JumpHeight) == std::vector<int>{1, 2, 4, 6}, "Jump Height is Off, 2x, 4x, 6x");

    const cheats::Saved saved = cheats::ParseSaved(
        "# header\ncheat_god_mode = 1\ncheat_infinite_magic=true\ncheat_damage_multiplier=6\ncheat_jump_height=3\n"
        "cheat_movement_speed=2 # comment\ncheat_infinite_spirit=0\r\n");
    Check(saved.toggles[cheats::Index(cheats::Toggle::GodMode)] && saved.toggles[cheats::Index(cheats::Toggle::InfiniteMagic)] &&
              !saved.toggles[cheats::Index(cheats::Toggle::InfiniteSpirit)],
          "saved toggles are read");
    Check(!saved.toggles[cheats::Index(cheats::Toggle::SuperArmor)], "old config without cheat_super_armor defaults to Off");
    Check(saved.multipliers[cheats::Index(cheats::Multiplier::Damage)] == 6, "saved 6x damage is read");
    Check(cheats::ParseSaved("cheat_damage_multiplier=10\n").multipliers[cheats::Index(cheats::Multiplier::Damage)] == 10,
          "saved 10x damage is read");
    Check(cheats::ParseSaved("cheat_damage_multiplier=100\n").multipliers[cheats::Index(cheats::Multiplier::Damage)] == cheats::kOff &&
              cheats::Listed(cheats::Multiplier::Damage, 100) == cheats::kOff,
          "removed 100x damage falls back to Off");
    Check(cheats::ParseSaved("cheat_damage_multiplier=50\n").multipliers[cheats::Index(cheats::Multiplier::Damage)] == cheats::kOff &&
              cheats::ParseSaved("cheat_damage_multiplier=1000\n").multipliers[cheats::Index(cheats::Multiplier::Damage)] == cheats::kOff &&
              cheats::ParseSaved("cheat_damage_multiplier=-10\n").multipliers[cheats::Index(cheats::Multiplier::Damage)] == cheats::kOff,
          "unlisted or invalid damage multipliers fall back to Off");
    Check(saved.multipliers[cheats::Index(cheats::Multiplier::MovementSpeed)] == 2, "saved 2x movement is read with a comment");
    Check(saved.multipliers[cheats::Index(cheats::Multiplier::JumpHeight)] == cheats::kOff, "an unlisted jump factor is Off");
    Check(cheats::ParseSaved("cheat_damage_multiplier=abc\ncheat_god_mode=yes").multipliers[0] == cheats::kOff &&
              !cheats::ParseSaved("cheat_god_mode=yes").toggles[0],
          "malformed values are Off");

    cheats::Session session;
    Check(session.Effective(cheats::Toggle::GodMode, saved), "no override follows the saved On");
    session.Set(cheats::Toggle::GodMode, saved, false);
    Check(!session.Effective(cheats::Toggle::GodMode, saved), "a session override takes priority over the saved value");
    Check(saved.toggles[0], "an override leaves the saved value alone");
    session.Set(cheats::Toggle::GodMode, saved, true);
    Check(!session.Overridden(), "changing back to the saved value follows the launcher again");
    session.Set(cheats::Multiplier::Damage, saved, 10);
    Check(session.Effective(cheats::Multiplier::Damage, saved) == 10 && session.Overridden(), "a 10x multiplier override applies");
    session.Set(cheats::Multiplier::Damage, saved, 100);
    Check(session.Effective(cheats::Multiplier::Damage, saved) == cheats::kOff, "100x session override is rejected to Off");
    session.Set(cheats::Toggle::SuperArmor, saved, true);
    Check(session.Effective(cheats::Toggle::SuperArmor, saved), "Super Armor session override applies");
    session.Reset();
    Check(session.Effective(cheats::Multiplier::Damage, saved) == 6 && !session.Effective(cheats::Toggle::SuperArmor, saved) &&
              !session.Overridden(),
          "a new session clears the overrides");

    Check(cheats::NextChoice(cheats::Multiplier::Damage, 1) == 2 && cheats::NextChoice(cheats::Multiplier::Damage, 2) == 4 &&
              cheats::NextChoice(cheats::Multiplier::Damage, 4) == 6 && cheats::NextChoice(cheats::Multiplier::Damage, 6) == 10 &&
              cheats::NextChoice(cheats::Multiplier::Damage, 10) == 1,
          "Damage Multiplier cycles Off, 2x, 4x, 6x, 10x, Off");
    Check(std::string(cheats::ChoiceLabel(cheats::Multiplier::Damage, 10)) == "10x" &&
              std::string(cheats::ChoiceLabel(cheats::Multiplier::Damage, 100)) == "Off",
          "10x label and 100x fallback to Off");
    Check(std::string(cheats::ChoiceLabel(cheats::Multiplier::JumpHeight, 6)) == "6x", "6x is labelled 6x");
    Check(std::string(cheats::Info(cheats::Toggle::SuperArmor).key) == "cheat_super_armor",
          "Super Armor is saved as cheat_super_armor");
    Check(cheats::ParseSaved("cheat_super_armor=1\n").toggles[cheats::Index(cheats::Toggle::SuperArmor)],
          "a saved Super Armor On is read");
    Check(!cheats::ParseSaved("").toggles[cheats::Index(cheats::Toggle::SuperArmor)],
          "Super Armor is Off when the key is absent");
    Check(std::string(cheats::Info(cheats::Toggle::PassThroughGates).key) == "cheat_pass_through_gates",
          "Pass Through Gates is saved as cheat_pass_through_gates");
    Check(cheats::ParseSaved("cheat_pass_through_gates=1\n").toggles[cheats::Index(cheats::Toggle::PassThroughGates)],
          "a saved Pass Through Gates On is read");
    Check(!cheats::ParseSaved("").toggles[cheats::Index(cheats::Toggle::PassThroughGates)],
          "Pass Through Gates is Off when the key is absent");
}

// ---- rules ------------------------------------------------------------------------------------------------------------

void TestRules() {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    const cheats::Vitals hit{60.0f, 10.0f, -30.0f};
    const cheats::Vitals held = cheats::HeldHealth(true, true, 100.0f, hit);
    Check(held.hp == 100.0f && held.grey == 0.0f && held.amount == 0.0f, "God Mode: the player's damage takes nothing, HP full");
    const cheats::Vitals enemy = cheats::HeldHealth(true, false, 100.0f, hit);
    Check(enemy.hp == 60.0f && enemy.grey == 10.0f && enemy.amount == -30.0f, "God Mode: an enemy is not affected");
    const cheats::Vitals off = cheats::HeldHealth(false, true, 100.0f, hit);
    Check(off.hp == 60.0f && off.amount == -30.0f, "God Mode Off: original behaviour");
    Check(cheats::HeldHealth(true, true, 100.0f, {60.0f, 0.0f, 15.0f}).amount == 15.0f, "God Mode: healing still goes through");
    Check(cheats::HeldHealth(true, true, 100.0f, {60.0f, 0.0f, nan}).amount == 0.0f, "God Mode: a NaN change takes nothing");
    const cheats::Vitals grey = cheats::HeldGreyHealth(true, true, 100.0f, {80.0f, 5.0f, 20.0f});
    Check(grey.hp == 100.0f && grey.grey == 0.0f && grey.amount == 0.0f, "God Mode: grey health cannot shrink the bar");
    Check(cheats::HeldGreyHealth(true, true, 100.0f, {80.0f, 5.0f, -5.0f}).amount == -5.0f, "God Mode: grey recovery goes through");
    Check(cheats::HeldGreyHealth(true, false, 100.0f, {80.0f, 5.0f, 20.0f}).amount == 20.0f, "God Mode: an enemy's grey health");

    const cheats::Meter spent = cheats::HeldSpirit(true, true, 50.0f, {20.0f, -10.0f});
    Check(spent.current == 50.0f && spent.delta == 0.0f, "Spirit: consumption blocked, meter full");
    Check(cheats::HeldSpirit(true, true, 50.0f, {20.0f, 5.0f}).delta == 5.0f, "Spirit: a gain is allowed");
    Check(cheats::HeldSpirit(true, false, 50.0f, {20.0f, -10.0f}).delta == -10.0f, "Spirit: only the player");
    Check(cheats::HeldSpirit(false, true, 50.0f, {20.0f, -10.0f}).current == 20.0f, "Spirit Off: original behaviour");


    Check(cheats::SuperArmorActive(true, true) && !cheats::SuperArmorActive(false, true) &&
              !cheats::SuperArmorActive(true, false) && !cheats::SuperArmorActive(false, false),
          "Super Armor applies only when On and targeting a player");

    Check(!cheats::MultipliesHit(1, true, false, false, 10.0f), "Damage Off: not multiplied");
    for (int factor : {2, 4, 6, 10}) {
        Check(cheats::MultipliesHit(factor, true, false, false, 10.0f) && cheats::MultipliedDamage(factor, 10.0f) == 10.0f * factor,
              "Damage " + std::to_string(factor) + "x: player to enemy is multiplied");
    }
    Check(!cheats::MultipliesHit(10, false, true, false, 10.0f), "Damage 10x: enemy to player is not multiplied");
    Check(!cheats::MultipliesHit(10, true, true, false, 10.0f), "Damage 10x: player to player is not multiplied");
    Check(!cheats::MultipliesHit(10, false, false, false, 10.0f), "Damage 10x: environment damage is not multiplied");
    Check(!cheats::MultipliesHit(2, true, false, false, 0.0f), "Damage: zero is not multiplied");
    Check(!cheats::MultipliesHit(10, true, false, false, -10.0f), "Damage: negative is not multiplied");
    Check(!cheats::MultipliesHit(10, true, false, false, nan), "Damage: NaN is not multiplied");
    Check(!cheats::MultipliesHit(10, true, false, false, inf), "Damage: infinity is not multiplied");
    Check(!cheats::MultipliesHit(10, true, false, false, std::numeric_limits<float>::max() / 5.0f),
          "Damage 10x: overflow is not multiplied");
    Check(!cheats::MultipliesHit(10, true, false, true, 10.0f), "Damage 10x: unmodifiable damage is not multiplied");

    const cheats::Vector2 step{0.5f, -0.25f};
    const cheats::Vector2 fast = cheats::InputMovement(2, true, step);
    Check(fast.x == 1.0f && fast.y == -0.5f, "Movement 2x: the input movement doubles");
    Check(cheats::InputMovement(2, false, step).x == 0.5f, "Movement: only the player");
    Check(cheats::InputMovement(1, true, step).x == 0.5f, "Movement Off: original behaviour");

    for (int factor : {2, 4, 6}) {
        const cheats::Vector2 up = cheats::JumpDirection(factor, true, {0.3f, 1.0f});
        Check(std::fabs(up.y - std::sqrt(float(factor))) < 1e-6f && up.x == 0.3f,
              "Jump " + std::to_string(factor) + "x scales the upward speed by its square root");
        Check(std::fabs(up.y * up.y - float(factor)) < 1e-4f, "Jump " + std::to_string(factor) + "x gives that height factor");
    }
    Check(cheats::JumpDirection(4, true, {0.3f, -1.0f}).y == -1.0f, "Jump: a downward impulse is unchanged");
    Check(cheats::JumpDirection(4, false, {0.3f, 1.0f}).y == 1.0f, "Jump: only the player");
    Check(cheats::JumpDirection(1, true, {0.3f, 1.0f}).y == 1.0f, "Jump Off: original behaviour");

    Check(cheats::ActionAmount(cheats::Action::AddBloodOrbs) == 1000, "Add 1000 Blood Orbs adds 1000");
    Check(cheats::ActionAmount(cheats::Action::AddUpgradeMaterials) == 10, "Add 10 Upgrade Materials adds 10");
    Check(cheats::ActionItems(cheats::Action::AddBloodOrbs).size() == 1 &&
              std::string(cheats::ActionItems(cheats::Action::AddBloodOrbs)[0]) == "loot_orb_red",
          "Blood Orbs are loot_orb_red");
    Check(cheats::ActionItems(cheats::Action::AddUpgradeMaterials).size() == 9, "nine upgrade materials");
    bool boss = false;
    for (const char* id : cheats::ActionItems(cheats::Action::AddUpgradeMaterials)) boss |= cheats::IsBossTrophy(id);
    Check(!boss, "no boss trophy is an upgrade material");
    Check(cheats::IsBossTrophy("loot_boss_cyclops"), "loot_boss_* is a boss trophy");
    Check(cheats::AdditionFits(0, 1000) && !cheats::AdditionFits(std::numeric_limits<int64_t>::max() - 10, 1000),
          "an addition never wraps");
}

// ---- gate names and crossing geometry ---------------------------------------------------------------------------------

void TestGateRules() {
    using namespace sos::gatepass;
    const auto family = [](const char* name) { return Signal(name).family; };
    Check(family("Gate") == Family::Gate && family("AR_CH5_Universal_Gate") == Family::Gate &&
              family("AgogeGate") == Family::Gate && family("GateBlocker_SP1") == Family::Gate &&
              family("GateBlocker_SP1_Open") == Family::Gate,
          "gate names are gates, including the real GateBlocker_SP1 and embedded words");
    Check(family("BacktrackStart_Barrier_1") == Family::Barrier && family("BarrierHitbox") == Family::Barrier,
          "barrier names are barriers");
    Check(family("Blocker_1") == Family::Block && family("ColliderBlocker") == Family::Block,
          "blockers are blocks");
    Check(family("Barrier_Collider") == Family::Barrier, "a barrier wins over a collider word");
    Check(Signal("Gates").plural && Signal("Blocks").plural && Signal("Colliders").plural,
          "plural words mark a container");
    Check(!Signal("Sparta_colliders").collider_only && Signal("Collider_1").collider_only,
          "a collider word only counts on a parent named nothing else");
    Check(Signal("Wall_1").excluded && Signal("Floor").excluded && Signal("Ground").excluded &&
              Signal("HazardVolume").excluded && Signal("Dropthrough").dropthrough,
          "walls, floors, ground, hazards and dropthroughs are excluded");
    Check(Signal("GateCollision").excluded, "a name with collision is excluded");
    Check(family("MovingPlatform") == Family::NoPass && family("Camera") == Family::NoPass,
          "an unrelated object is not a barrier");
    Check(KinematicRejected(Family::Block, 1) && KinematicRejected(Family::Collider, 1),
          "a kinematic block or collider (a moving platform) is rejected");
    Check(!KinematicRejected(Family::Gate, 1) && !KinematicRejected(Family::Block, 0),
          "a gate and a static block are not rejected");

    const Span player{0.0f, 1.0f}, gate{-1.0f, 2.0f};
    Check(Overlaps(player, gate), "a player inside a gate overlaps it");
    Check(Past({3.0f, 4.0f}, gate, 1, 0.01f) && !Past({0.0f, 1.0f}, gate, 1, 0.01f),
          "past to the right and left are told apart");
    Check(Past({-4.0f, -3.0f}, gate, -1, 0.01f), "past to the left");
    Check(Union({0.0f, 1.0f}, {-2.0f, 0.5f}).min == -2.0f && Union({0.0f, 1.0f}, {-2.0f, 0.5f}).max == 1.0f,
          "a span union covers both");
}

// ---- menu -------------------------------------------------------------------------------------------------------------

void TestMenu() {
    std::vector<std::string> labels;
    for (const auto& row : cheats::kMenuRows) labels.emplace_back(row.label);
    const std::vector<std::string> expected = {
        "PLAYER",   "God Mode",     "Infinite Spartan Spirit", "Infinite Magic",       "COMBAT",
        "Super Armor", "Damage Multiplier", "MOVEMENT", "Movement Speed",    "Jump Height",          "Pass Through Gates",
        "ITEMS",    "Add 1000 Blood Orbs", "Add 10 Upgrade Materials"};
    Check(labels == expected, "F10 menu rows in order: Super Armor in COMBAT before Damage Multiplier, Pass Through Gates after Jump Height");
    Check(cheats::kMenuRows[12].kind == cheats::RowKind::Action && cheats::kMenuRows[13].kind == cheats::RowKind::Action,
          "item rows are one-shot actions");
    cheats::MenuList list;
    Check(list.selected == 1, "the selection opens on God Mode, not a heading");
    list.Step(-1);
    Check(list.selected == 1, "up from the first row stays");
    for (int i = 0; i < 3; ++i) list.Step(1);
    Check(list.selected == 5, "down skips the COMBAT heading to Super Armor");
    for (int i = 0; i < 20; ++i) list.Step(1);
    Check(list.selected == 13, "down stops at the last row");
    list.Click(11);
    Check(list.selected == 13, "a heading cannot be selected");
    list.Click(8);
    Check(list.selected == 8, "a click selects the row the keyboard and controller then move");
    list.TakeReveal();
    list.Click(5);
    Check(!list.TakeReveal(), "a click does not scroll the list");
    list.Step(1);
    Check(list.TakeReveal() && !list.TakeReveal(), "a keyboard or controller step scrolls its row into view once");
    Check(cheats::TogglePress(false, false, false) == cheats::ToggleAction::Open, "F10 opens");
    Check(cheats::TogglePress(false, true, false) == cheats::ToggleAction::Close, "F10 closes");
    Check(cheats::TogglePress(true, false, false) == cheats::ToggleAction::None, "a held F10 does nothing");
    Check(cheats::TogglePress(false, false, true) == cheats::ToggleAction::None, "F10 does not open over a loading screen");
    Check(cheats::MenuCloseHint("F10") == "F10, Esc or B Close" && cheats::MenuCloseHint("F8") == "F8, Esc or B Close" &&
              cheats::MenuCloseHint("") == "Esc or B Close",
          "the close hint names the saved Cheats menu key");
    cheats::CloseGate gate;
    gate.Request();
    Check(!gate.Step(true, 0.0) && !gate.Step(true, 0.5), "closing waits while a menu key is held");
    Check(gate.Step(false, 0.6), "the game gets its input back once released");
    cheats::CloseGate stuck;
    stuck.Request();
    stuck.Step(true, 10.0);
    Check(stuck.Step(true, 11.1), "a key never released stops blocking after a second");
}

// The frame counter panel as the overlay places it (dcp_overlay_box.h): one text size in from the top right corner.
cheats::Box FpsPanel(float size, float screen_width, float text_width) {
    const float pad_x = size * 0.6f, pad_y = size * 0.3f;
    const float x1 = screen_width - size, x0 = x1 - text_width - 2 * pad_x;
    return {x0, size, x1, size + size + 2 * pad_y};
}

void TestPlacement() {
    for (const float scale : {1.0f, 1.5f, 2.25f}) {
        const float em = 18.0f * scale, margin = em * 0.8f, width = em * 20.0f, screen_w = 2560.0f * scale / 1.5f;
        const float right = screen_w - margin;
        const cheats::Box fps = FpsPanel(em, screen_w, em * 7.0f);
        const std::string at = " at scale " + std::to_string(scale);
        Check(cheats::MenuTop(margin, false, fps, right - width, right, 1440.0f) == margin, "FPS hidden: the menu keeps the top margin" + at);
        const float top = cheats::MenuTop(margin, true, fps, right - width, right, 1440.0f);
        Check(top > fps.y1, "FPS shown: the menu starts below the counter, never over it" + at);
        Check(top - fps.y1 >= margin * 0.5f - 0.001f && top - fps.y1 <= margin, "a gap of half a margin between counter and menu" + at);
        Check(top == fps.y1 + margin * 0.5f, "the gap follows the font size" + at);
    }
    const cheats::Box left = FpsPanel(18.0f, 600.0f, 100.0f);
    Check(cheats::MenuTop(14.4f, true, left, 1500.0f, 1900.0f, 1080.0f) == 14.4f, "a counter outside the menu's column moves nothing");
    Check(cheats::MenuTop(14.4f, true, {1600.0f, 1000.0f, 1800.0f, 1040.0f}, 1500.0f, 1900.0f, 1080.0f) == 14.4f,
          "a counter at the bottom moves nothing");
    Check(cheats::MenuTop(14.4f, true, {1600.0f, 18.0f, 1800.0f, 50.0f}, 1500.0f, 1900.0f, 720.0f) == 50.0f + 7.2f,
          "the menu follows a counter of another size and resolution");
}

void TestController() {
    namespace m = sos::menu;
    cheats::PadState pads;
    cheats::PadNav nav;
    double now = 0.0;
    const auto poll = [&](double dt = 0.016) {
        now += dt;
        return nav.Poll(pads.Take(), now);
    };
    poll();
    pads.Button(1, m::kPadDown, true);
    Check(poll().move == 1, "D-pad Down moves down at once");
    Check(poll().move == 0, "a held D-pad does not move every frame");
    Check(poll(0.4).move == 1, "a held D-pad repeats after its delay");
    int repeats = 0;
    for (int i = 0; i < 30; ++i) repeats += poll(0.016).move != 0;
    Check(repeats >= 3 && repeats <= 5, "the repeat is steady, about every 0.12 s (" + std::to_string(repeats) + " in 0.48 s)");
    pads.Button(1, m::kPadDown, false);
    poll();
    pads.Button(1, m::kPadUp, true);
    Check(poll().move == -1, "D-pad Up moves up");
    pads.Button(1, m::kPadUp, false);
    poll();
    pads.StickY(1, -30000);
    Check(poll().move == -1, "Left stick Up moves up");
    pads.StickY(1, 0);
    poll();
    pads.StickY(1, 30000);
    Check(poll().move == 1, "Left stick Down moves down");
    pads.StickY(1, 12000);
    Check(poll().move == 0, "a stick inside half way does not move");
    pads.StickY(1, 0);
    poll();
    pads.Button(2, m::kPadActivate, true);
    int activations = 0;
    for (int i = 0; i < 60; ++i) activations += poll().activate;
    Check(activations == 1, "a held A/Cross activates exactly once");
    pads.Button(2, m::kPadActivate, false);
    poll();
    pads.Button(2, m::kPadActivate, true);
    pads.Button(2, m::kPadActivate, false);
    Check(poll().activate, "a tap released between two frames still activates once");
    Check(!poll().activate, "and only once");
    pads.Button(2, m::kPadClose, true);
    Check(poll().close, "B/Circle closes");
    Check(nav.Held() & m::kPadClose, "the close gate sees B still held");
    pads.Remove(2);
    poll();
    Check(nav.Held() == 0 && pads.Held() == 0, "a controller unplugged while B is held releases the close gate");

    cheats::PadState opened;
    opened.Button(3, m::kPadActivate, true);
    cheats::PadNav fresh;
    Check(!fresh.Poll(opened.Take(), 1.0).activate, "a button held when the menu opens does nothing");
    Check(!fresh.Poll(opened.Take(), 1.1).activate, "not even while it stays held");
    opened.Button(3, m::kPadActivate, false);
    fresh.Poll(opened.Take(), 1.2);
    opened.Button(3, m::kPadActivate, true);
    Check(fresh.Poll(opened.Take(), 1.3).activate, "after its release it works");
}

// The controller drives the real runtime through the menu model the overlay uses.
void TestControllerRows() {
    namespace m = sos::menu;
    cheats::MenuList list;
    cheats::CloseGate close;
    cheats::PadState pads;
    cheats::PadNav nav;
    double now = 0.0;
    const auto frame = [&](int frames = 1) {
        for (int i = 0; i < frames; ++i) {
            now += 0.016;
            cheats::ApplyPadStep(nav.Poll(pads.Take(), now), list, close);
        }
    };
    const auto press = [&](uint32_t bit, int held_frames = 1) {
        pads.Button(0, bit, true);
        frame(held_frames);
        pads.Button(0, bit, false);
        frame();
    };
    frame();
    Check(list.selected == 1, "the controller starts on God Mode");
    press(m::kPadActivate, 40);
    Check(runtime_cheat_toggle_state(int(cheats::Toggle::GodMode)) == SOS_CHEAT_ON, "A turns a toggle On exactly once, even held");
    press(m::kPadActivate);
    Check(runtime_cheat_toggle_state(int(cheats::Toggle::GodMode)) == SOS_CHEAT_OFF, "A again turns it Off");
    for (int i = 0; i < 3; ++i) press(m::kPadDown);
    Check(list.selected == 5, "D-pad Down reaches Super Armor past the COMBAT heading");
    press(m::kPadActivate, 30);
    Check(runtime_cheat_toggle_state(int(cheats::Toggle::SuperArmor)) == SOS_CHEAT_ON, "A turns Super Armor On");
    press(m::kPadActivate);
    Check(runtime_cheat_toggle_state(int(cheats::Toggle::SuperArmor)) == SOS_CHEAT_OFF, "A turns Super Armor Off");
    press(m::kPadDown);
    Check(list.selected == 6, "D-pad Down reaches Damage Multiplier");
    const int damage[] = {2, 4, 6, 10, 1};
    for (int value : damage) {
        press(m::kPadActivate, 30);
        Check(runtime_cheat_multiplier_value(int(cheats::Multiplier::Damage)) == value,
              "A moves Damage Multiplier one value to " + std::to_string(value));
    }
    press(m::kPadDown);
    for (int value : {2, 1}) {
        press(m::kPadActivate, 30);
        Check(runtime_cheat_multiplier_value(int(cheats::Multiplier::MovementSpeed)) == value,
              "A moves Movement Speed one value to " + std::to_string(value));
    }
    press(m::kPadDown);
    for (int value : {2, 4, 6, 1}) {
        press(m::kPadActivate, 30);
        Check(runtime_cheat_multiplier_value(int(cheats::Multiplier::JumpHeight)) == value,
              "A moves Jump Height one value to " + std::to_string(value));
    }
    pads.StickY(0, 32000);
    frame();
    pads.StickY(0, 0);
    frame();
    Check(list.selected == 10, "Left stick Down reaches Pass Through Gates after Jump Height");
    press(m::kPadDown);
    Check(list.selected == 12, "D-pad Down reaches Add 1000 Blood Orbs past the ITEMS heading");
    press(m::kPadActivate, 40);
    Check(runtime_cheat_action_state(int(cheats::Action::AddBloodOrbs)) == SOS_CHEAT_PENDING, "A requests the action");
    press(m::kPadActivate);
    Check(std::string(runtime_cheat_action_notice(int(cheats::Action::AddBloodOrbs)) ? runtime_cheat_action_notice(int(cheats::Action::AddBloodOrbs)) : "") == "Busy",
          "a held A requested it once; the second press says Busy");
    pads.Button(0, m::kPadClose, true);
    frame();
    Check(close.requested(), "B requests the close");
    Check(!close.Step(nav.Held() != 0, now), "the menu keeps the input while B is held");
    const int selected = list.selected;
    pads.Button(0, m::kPadDown, true);
    frame(10);
    Check(list.selected == selected, "nothing moves once closing");
    pads.Button(0, m::kPadDown, false);
    pads.Button(0, m::kPadClose, false);
    frame();
    Check(close.Step(nav.Held() != 0, now), "the game gets its input back once every menu button is released");
}
// ---- synthetic code ---------------------------------------------------------------------------------------------------

using VitalsFn = void(SOS_CHEAT_SYSV*)(void*, float);
using DamageFn = float(SOS_CHEAT_SYSV*)(void*, void*, void*);
using VectorFn = SosVector2(SOS_CHEAT_SYSV*)(void*, SosVector2);
using ObjectFn = void(SOS_CHEAT_SYSV*)(void*);
using RegsFn = void(SOS_CHEAT_SYSV*)(void*, void*, float);
using GateMoveFn = void(SOS_CHEAT_SYSV*)(void*, SosVector2);
using GateBlockedFn = void*(SOS_CHEAT_SYSV*)(void*);
using GateLockFn = void(SOS_CHEAT_SYSV*)(void*, void*, uint8_t);
using SuperArmorReactFn = void(SOS_CHEAT_SYSV*)(void*, void*);
using SuperArmorImpulseFn = SosVector2(SOS_CHEAT_SYSV*)(void*, SosVector2, float);
using SuperArmorTriggerKbFn = void(SOS_CHEAT_SYSV*)(void*, SosVector2);
using SuperArmorLastImpulseFn = void(SOS_CHEAT_SYSV*)(void*, SosVector2);

constexpr uint32_t kImageSize = 0x4000;
constexpr uint32_t kGodHp = 0x1000, kGodGrey = 0x1100, kSpiritFn = 0x1200, kMagicFn = 0x1300, kDamageFn = 0x1400,
                   kMovementFn = 0x1500, kIdentity = 0x1580, kStringNew = 0x1590, kJumpFn = 0x1600, kWalletFn = 0x1700,
                   kRegsFn = 0x1800, kGateMoveFn = 0x1900, kGateBlockedFn = 0x1a00, kGateLockFn = 0x1b00,
                   kSuperArmorReactFn = 0x1c00, kSuperArmorImpulseFn = 0x1d00, kSuperArmorTriggerKbFn = 0x1e00,
                   kSuperArmorLastImpulseFn = 0x1f00, kLastImpulseTarget = 0x1f80,
                   kMagicEventFn = 0x2000, kMagicTickFn = 0x2100;

struct Code {
    uint32_t at;
    std::vector<uint8_t> bytes;
};

std::vector<uint8_t> Nops(size_t n) { return std::vector<uint8_t>(n, 0x90); }

std::vector<uint8_t> Join(std::initializer_list<std::vector<uint8_t>> parts) {
    std::vector<uint8_t> out;
    for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
    return out;
}

std::vector<uint8_t> CallBytes(uint32_t at, uint32_t target) {
    const int32_t rel = static_cast<int32_t>(target) - static_cast<int32_t>(at + 5);
    return {0xe8, uint8_t(rel), uint8_t(rel >> 8), uint8_t(rel >> 16), uint8_t(rel >> 24)};
}

const std::vector<Code>& Functions() {
    static const std::vector<Code> code = {
        {kGodHp, Join({{0x53, 0x48, 0x89, 0xfb}, Nops(12), {0xc5, 0xfa, 0x58, 0x53, 0x40, 0xc5, 0xfa, 0x11, 0x53, 0x40, 0x5b, 0xc3}})},
        {kGodGrey, Join({{0x53, 0x48, 0x89, 0xfb}, Nops(12), {0xc5, 0xfa, 0x58, 0x43, 0x44, 0xc5, 0xfa, 0x11, 0x43, 0x44, 0x5b, 0xc3}})},
        {kSpiritFn, Join({{0x53, 0x48, 0x89, 0xfb, 0xc5, 0xf8, 0x28, 0xc8}, Nops(8),
                          {0xc5, 0xf2, 0x58, 0x43, 0x20, 0xc5, 0xfa, 0x11, 0x43, 0x20, 0x5b, 0xc3}})},
        {kMagicFn, Join({{0x53, 0x48, 0x89, 0xfb}, Nops(12), {0xc5, 0xfa, 0x11, 0x43, 0x28, 0x5b, 0xc3}})},
        {kMagicEventFn, Join({{0x41, 0x57, 0x41, 0x56, 0x49, 0x89, 0xff, 0x49, 0x89, 0xf6}, Nops(6),
                              {0xc4, 0xc1, 0x7a, 0x11, 0x47, 0x28, 0x41, 0x5e, 0x41, 0x5f, 0xc3}})},
        {kMagicTickFn, Join({{0x53, 0x41, 0x56, 0x48, 0x89, 0xfb, 0x49, 0x89, 0xf6}, Nops(7),
                             {0xc5, 0xfa, 0x58, 0x43, 0x28, 0xc5, 0xfa, 0x11, 0x43, 0x28, 0x41, 0x5e, 0x5b, 0xc3}})},
        {kDamageFn, Join({{0x53, 0x41, 0x54, 0x41, 0x55, 0x48, 0x89, 0xfb, 0x49, 0x89, 0xf4, 0x49, 0x89, 0xd5},
                          Nops(2),
                          {0xc4, 0xc1, 0x7a, 0x10, 0x45, 0x10},
                          {0x41, 0x5d, 0x41, 0x5c, 0x5b, 0xc3}})},
        {kMovementFn, Join({{0x53, 0x48, 0x89, 0xfb, 0x31, 0xf6}, Nops(10), {0xe8, 0x6b, 0x00, 0x00, 0x00, 0x5b, 0xc3}})},
        {kIdentity, {0xc3}},
        {kJumpFn, Join({{0x53, 0x48, 0x89, 0xfb}, Nops(12), {0x80, 0x3d, 0xe9, 0xe9, 0xff, 0xff, 0x00, 0x5b, 0xc3}})},
        {kWalletFn, {0xc3}},
        {kGateMoveFn, Join({{0x55, 0x48, 0x89, 0xe5}, Nops(12), CallBytes(kGateMoveFn + 0x10, kIdentity), {0x5d, 0xc3}})},
        {kGateBlockedFn, Join({{0x55, 0x48, 0x89, 0xe5}, Nops(12), CallBytes(kGateBlockedFn + 0x10, kIdentity), {0x5d, 0xc3}})},
        {kGateLockFn, Join({{0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x41, 0x89, 0xd7, 0x49, 0x89, 0xf6,
                             0x48, 0x89, 0xfb},
                            Nops(14),
                            {0x48, 0x83, 0xbb, 0x18, 0x01, 0x00, 0x00, 0x00},
                            {0x5b, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3}})},
        {kSuperArmorReactFn, Join({{0x55, 0x48, 0x89, 0xe5, 0x53, 0x48, 0x83, 0xec, 0x78, 0x48, 0x89, 0x7d, 0x90, 0x48, 0x89, 0xf3},
                                   {0x48, 0x83, 0x7b, 0x28, 0x00},
                                   {0x48, 0x83, 0xc4, 0x78, 0x5b, 0x5d, 0xc3}})},
        {kSuperArmorImpulseFn, Join({{0x55, 0x48, 0x89, 0xe5, 0x41, 0x54, 0x48, 0x81, 0xec, 0xa8, 0x00, 0x00, 0x00, 0x49, 0x89, 0xfc,
                                      0xc5, 0xf8, 0x29, 0x85, 0x60, 0xff, 0xff, 0xff, 0xc5, 0xfa, 0x12, 0xc1},
                                     Nops(4),
                                     {0xc5, 0xf8, 0x59, 0x85, 0x60, 0xff, 0xff, 0xff},
                                     {0x48, 0x81, 0xc4, 0xa8, 0x00, 0x00, 0x00, 0x41, 0x5c, 0x5d, 0xc3}})},
        {kSuperArmorTriggerKbFn, Join({{0x53, 0x48, 0x89, 0xfb, 0x48, 0x8b, 0x03, 0x48, 0x8b, 0xb0, 0x40, 0x02, 0x00, 0x00},
                                       Nops(2),
                                       {0xff, 0x90, 0x38, 0x02, 0x00, 0x00},
                                       {0x5b, 0xc3}})},
        {kSuperArmorLastImpulseFn, Join({{0x55, 0x48, 0x89, 0xe5},
                                         Nops(12),
                                         CallBytes(kSuperArmorLastImpulseFn + 0x10, kLastImpulseTarget),
                                         {0x5d, 0xc3}})},
        {kLastImpulseTarget, {0xc6, 0x47, 0x30, 0x01, 0xc3}},
        {kRegsFn, Join({{0x53, 0x55, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x89, 0xfb},
                        {0xb8, 0x11, 0x11, 0x11, 0x11, 0xb9, 0x22, 0x22, 0x22, 0x22, 0xba, 0x33, 0x33, 0x33, 0x33, 0xbd, 0x44, 0x44,
                         0x44, 0x44},
                        {0x41, 0xb8, 0x55, 0x55, 0x55, 0x55, 0x41, 0xb9, 0x66, 0x66, 0x66, 0x66, 0x41, 0xba, 0x77, 0x77, 0x77, 0x77,
                         0x41, 0xbb, 0x88, 0x88, 0x88, 0x88, 0x41, 0xbc, 0x99, 0x99, 0x99, 0x99, 0x41, 0xbd, 0xaa, 0xaa, 0xaa, 0xaa,
                         0x41, 0xbe, 0xbb, 0xbb, 0xbb, 0xbb, 0x41, 0xbf, 0xcc, 0xcc, 0xcc, 0xcc},
                        {0xc5, 0xf9, 0x6e, 0xc8, 0xc5, 0xf9, 0x6e, 0xf9, 0xc5, 0x79, 0x6e, 0xfa},
                        {0xc7, 0x44, 0x24, 0xf0, 0x5a, 0x5a, 0x5a, 0x5a, 0xf9},
                        Nops(10),
                        {0xc5, 0xfa, 0x58, 0x53, 0x40, 0x0f, 0x92, 0x86, 0x80, 0x00, 0x00, 0x00},
                        {0x48, 0x89, 0x06, 0x48, 0x89, 0x4e, 0x08, 0x48, 0x89, 0x56, 0x10, 0x48, 0x89, 0x6e, 0x18, 0x4c, 0x89, 0x46,
                         0x20, 0x4c, 0x89, 0x4e, 0x28, 0x4c, 0x89, 0x56, 0x30, 0x4c, 0x89, 0x5e, 0x38, 0x4c, 0x89, 0x66, 0x40, 0x4c,
                         0x89, 0x6e, 0x48, 0x4c, 0x89, 0x76, 0x50, 0x4c, 0x89, 0x7e, 0x58, 0x48, 0x89, 0x5e, 0x60},
                        {0xc5, 0xf9, 0x7e, 0x4e, 0x68, 0xc5, 0xf9, 0x7e, 0x7e, 0x6c, 0xc5, 0x79, 0x7e, 0x7e, 0x70},
                        {0x8b, 0x44, 0x24, 0xf0, 0x89, 0x46, 0x74, 0xc5, 0xfa, 0x11, 0x56, 0x78},
                        {0x41, 0x5f, 0x41, 0x5e, 0x41, 0x5d, 0x41, 0x5c, 0x5d, 0x5b, 0xc3}})},
    };
    return code;
}

template <typename F> struct GuestFunction;
template <typename Ret, typename... Args> struct GuestFunction<Ret(SOS_CHEAT_SYSV*)(Args...)> {
    uintptr_t at;
    Ret operator()(Args... args) const { return sos_guest::Invoke<Ret, Args...>(at, args...); }
};

struct Synthetic {
    uint8_t* base = nullptr;
    uint8_t* image = nullptr;
    uint8_t* stubs = nullptr;
    std::vector<uint8_t> pristine;
    SosCheatBuild build{};

    Synthetic() {
        base = MapCode(kImageSize + SOS_CHEAT_STUB_BYTES);
        image = base;
        stubs = base + kImageSize;
        for (const Code& c : Functions()) std::memcpy(image + c.at, c.bytes.data(), c.bytes.size());
        pristine.assign(image, image + kImageSize);
        build = MakeBuild(kGodHp + 0x10);
    }

    ~Synthetic() { UnmapCode(base, kImageSize + SOS_CHEAT_STUB_BYTES); }

    SosCheatSite Site(uint32_t rva, uint8_t length, uint8_t executed, int8_t rip, uint8_t rel, uint32_t begin, uint32_t end) {
        SosCheatSite s{};
        s.rva = rva;
        s.length = length;
        s.executed = executed;
        s.rip_displacement = rip;
        s.relative_branch = rel;
        std::memcpy(s.original, image + rva, length);
        s.method = {begin, end};
        s.method_hash = Fnv(image + begin, end - begin);
        return s;
    }

    SosCheatBuild MakeBuild(uint32_t god_hp_site) {
        SosCheatBuild b{};
        b.build = "TEST-SYNTHETIC";
        b.image_size = kImageSize;
        const uint32_t god_fn = god_hp_site & ~0xffu;
        b.sites[SOS_CHEAT_SITE_GOD_HP] = Site(god_hp_site, 5, 5, -1, 0, god_fn, god_fn + 0x100);
        b.sites[SOS_CHEAT_SITE_GOD_GREY] = Site(kGodGrey + 0x10, 5, 5, -1, 0, kGodGrey, kGodGrey + 0x20);
        b.sites[SOS_CHEAT_SITE_SPIRIT] = Site(kSpiritFn + 0x10, 5, 5, -1, 0, kSpiritFn, kSpiritFn + 0x20);
        b.sites[SOS_CHEAT_SITE_MAGIC] = Site(kMagicFn + 0x10, 5, 5, -1, 0, kMagicFn, kMagicFn + 0x20);
        b.sites[SOS_CHEAT_SITE_MAGIC_EVENT] = Site(kMagicEventFn + 0x10, 6, 6, -1, 0, kMagicEventFn, kMagicEventFn + 0x20);
        b.sites[SOS_CHEAT_SITE_MAGIC_TICK] = Site(kMagicTickFn + 0x10, 5, 5, -1, 0, kMagicTickFn, kMagicTickFn + 0x20);
        b.sites[SOS_CHEAT_SITE_DAMAGE] = Site(kDamageFn + 0x10, 6, 6, -1, 0, kDamageFn, kDamageFn + 0x20);
        b.sites[SOS_CHEAT_SITE_MOVEMENT] = Site(kMovementFn + 0x10, 5, 5, -1, 1, kMovementFn, kMovementFn + 0x20);
        b.sites[SOS_CHEAT_SITE_JUMP] = Site(kJumpFn + 0x10, 7, 7, 2, 0, kJumpFn, kJumpFn + 0x20);
        b.sites[SOS_CHEAT_SITE_GATE_MOVE] = Site(kGateMoveFn + 0x10, 5, 5, -1, 1, kGateMoveFn, kGateMoveFn + 0x20);
        b.sites[SOS_CHEAT_SITE_GATE_BLOCKED] =
            Site(kGateBlockedFn + 0x10, 5, 5, -1, 1, kGateBlockedFn, kGateBlockedFn + 0x20);
        b.sites[SOS_CHEAT_SITE_GATE_LOCK] =
            Site(kGateLockFn + 0x20, 8, 8, -1, 0, kGateLockFn, kGateLockFn + 0x40);
        b.sites[SOS_CHEAT_SITE_WALLET_TICK] = Site(kWalletFn, 5, 1, -1, 0, kWalletFn, kWalletFn + 0x10);
        b.sites[SOS_CHEAT_SITE_SUPER_ARMOR_REACT] =
            Site(kSuperArmorReactFn + 0x10, 5, 5, -1, 0, kSuperArmorReactFn, kSuperArmorReactFn + 0x20);
        b.sites[SOS_CHEAT_SITE_SUPER_ARMOR_IMPULSE] =
            Site(kSuperArmorImpulseFn + 0x20, 8, 8, -1, 0, kSuperArmorImpulseFn, kSuperArmorImpulseFn + 0x40);
        b.sites[SOS_CHEAT_SITE_SUPER_ARMOR_TRIGGER_KB] =
            Site(kSuperArmorTriggerKbFn + 0x10, 6, 6, -1, 0, kSuperArmorTriggerKbFn, kSuperArmorTriggerKbFn + 0x20);
        b.sites[SOS_CHEAT_SITE_SUPER_ARMOR_LAST_IMPULSE] =
            Site(kSuperArmorLastImpulseFn + 0x10, 5, 5, -1, 1, kSuperArmorLastImpulseFn, kSuperArmorLastImpulseFn + 0x20);
        for (auto& f : b.functions) f = {kIdentity, kIdentity + 0x10, Fnv(image + kIdentity, 0x10)};
        b.string_new = kStringNew;
        b.string_new_hash = Fnv(image + kStringNew, 32);
        return b;
    }

    void Protect(Access access) { ProtectCode(base, kImageSize + SOS_CHEAT_STUB_BYTES, access); }

    bool Pristine() const { return std::memcmp(image, pristine.data(), kImageSize) == 0; }

    std::set<uint32_t> Changed() const {
        std::set<uint32_t> out;
        for (uint32_t i = 0; i < kImageSize; ++i)
            if (image[i] != pristine[i]) out.insert(i);
        return out;
    }

    template <typename F> auto Fn(uint32_t at) const { return GuestFunction<F>{reinterpret_cast<uintptr_t>(image + at)}; }
};

// ---- fake game objects and functions ----------------------------------------------------------------------------------

struct FakeString {
    alignas(8) uint8_t bytes[0x80] = {};
    explicit FakeString(const char* text = "") {
        const size_t length = std::strlen(text);
        *reinterpret_cast<int32_t*>(bytes + 0x10) = static_cast<int32_t>(length);
        auto* chars = reinterpret_cast<char16_t*>(bytes + 0x14);
        for (size_t i = 0; i < length; ++i) chars[i] = static_cast<unsigned char>(text[i]);
    }
};

struct Obj {
    alignas(16) uint8_t bytes[0x200] = {};
    FakeString name;
    Obj(bool player = false, int id = 0, const char* object_name = "") : name(object_name) {
        void* self = this;
        std::memcpy(bytes + 0x10, &self, 8);
        bytes[0x18] = player ? 1 : 0;
        bytes[0x1a] = 1;
        At<int32_t>(0x1c) = id;
        At<void*>(0x28) = &name;
    }
    template <typename T> T& At(size_t offset) { return *reinterpret_cast<T*>(bytes + offset); }
};

std::map<void*, std::vector<void*>> g_children;
std::map<void*, std::vector<void*>> g_components;
std::map<int, void*> g_colliders;
std::map<std::pair<void*, void*>, bool> g_ignored;
std::map<void*, int32_t> g_body_types;
std::vector<void*> g_moved;

int g_game_calls = 0;
Obj* g_pawn = nullptr;
Obj* g_wallet = nullptr;
std::map<std::string, Obj*> g_items;
std::map<void*, int64_t> g_counts;
std::vector<SosNullableBool> g_hides;
std::vector<std::string> g_strings;

SOS_CHEAT_SYSV void* FakeGameObject(void* component, const void*) {
    ++g_game_calls;
    return component;
}
SOS_CHEAT_SYSV uint8_t FakeIsPlayer(void* object, const void*) {
    ++g_game_calls;
    return static_cast<uint8_t*>(object)[0x18];
}
SOS_CHEAT_SYSV void* FakePawn(void*, const void*) {
    ++g_game_calls;
    return g_pawn;
}
SOS_CHEAT_SYSV int32_t FakePlayerIndex(void* controller, const void*) {
    ++g_game_calls;
    return *reinterpret_cast<int32_t*>(static_cast<uint8_t*>(controller) + 0x1c);
}
SOS_CHEAT_SYSV void* FakeWallet(void* object, const void*) {
    ++g_game_calls;
    return object == g_pawn ? g_wallet : nullptr;
}
SOS_CHEAT_SYSV void* FakeStringNew(const char* text) {
    ++g_game_calls;
    g_strings.emplace_back(text);
    return reinterpret_cast<void*>(g_strings.size());
}
SOS_CHEAT_SYSV void* FakeItemById(void* id, const void*) {
    ++g_game_calls;
    const auto found = g_items.find(g_strings[reinterpret_cast<size_t>(id) - 1]);
    return found == g_items.end() ? nullptr : found->second;
}
SOS_CHEAT_SYSV int64_t FakeAmount(void*, void* item, const void*) {
    ++g_game_calls;
    return g_counts[item];
}
SOS_CHEAT_SYSV void FakeAdd(void*, void* item, int64_t count, SosNullableBool hide, const void*) {
    ++g_game_calls;
    g_counts[item] += count;
    g_hides.push_back(hide);
}
SOS_CHEAT_SYSV SosVector2 FakeSlope(void*, SosVector2 delta, const void*) {
    ++g_game_calls;
    return delta;
}
int g_trigger_kb_calls = 0;
SOS_CHEAT_SYSV void FakeApplyForce(void*, SosVector2, const void*) { ++g_trigger_kb_calls; }

SOS_CHEAT_SYSV void* FakeTransformOf(void* component, const void*) {
    ++g_game_calls;
    return component;
}
SOS_CHEAT_SYSV void* FakeParentOf(void* transform, const void*) {
    ++g_game_calls;
    return transform != nullptr ? *reinterpret_cast<void**>(static_cast<uint8_t*>(transform) + 0x20) : nullptr;
}
SOS_CHEAT_SYSV int32_t FakeChildCount(void* transform, const void*) {
    ++g_game_calls;
    const auto found = g_children.find(transform);
    return found == g_children.end() ? 0 : static_cast<int32_t>(found->second.size());
}
SOS_CHEAT_SYSV void* FakeChildAt(void* transform, int32_t index, const void*) {
    ++g_game_calls;
    const auto found = g_children.find(transform);
    return found != g_children.end() && index >= 0 && size_t(index) < found->second.size()
               ? found->second[size_t(index)]
               : nullptr;
}
SOS_CHEAT_SYSV void* FakeObjectName(void* object, const void*) {
    ++g_game_calls;
    return object != nullptr ? *reinterpret_cast<void**>(static_cast<uint8_t*>(object) + 0x28) : nullptr;
}
SOS_CHEAT_SYSV int32_t FakeLayer(void*, const void*) {
    ++g_game_calls;
    return 0;
}
SOS_CHEAT_SYSV int32_t FakeInstanceId(void* object, const void*) {
    ++g_game_calls;
    return object != nullptr ? *reinterpret_cast<int32_t*>(static_cast<uint8_t*>(object) + 0x1c) : 0;
}
SOS_CHEAT_SYSV void* FakeHitCollider(void* hit, const void*) {
    ++g_game_calls;
    const int id = hit != nullptr ? *reinterpret_cast<int32_t*>(static_cast<uint8_t*>(hit) + 0x20) : 0;
    const auto found = g_colliders.find(id);
    return found == g_colliders.end() ? nullptr : found->second;
}
SOS_CHEAT_SYSV uint8_t FakeIsTrigger(void* collider, const void*) {
    ++g_game_calls;
    return collider != nullptr ? static_cast<uint8_t*>(collider)[0x19] : 0;
}
SOS_CHEAT_SYSV uint8_t FakeEnabled(void* behaviour, const void*) {
    ++g_game_calls;
    return behaviour != nullptr ? static_cast<uint8_t*>(behaviour)[0x1a] : 0;
}
SOS_CHEAT_SYSV void* FakeAttachedRigidbody(void* collider, const void*) {
    ++g_game_calls;
    return collider != nullptr ? *reinterpret_cast<void**>(static_cast<uint8_t*>(collider) + 0x30) : nullptr;
}
SOS_CHEAT_SYSV int32_t FakeBodyType(void* body, const void*) {
    ++g_game_calls;
    const auto found = g_body_types.find(body);
    return found == g_body_types.end() ? -1 : found->second;
}
SOS_CHEAT_SYSV SosBounds FakeColliderBounds(void* collider, const void*) {
    ++g_game_calls;
    SosBounds bounds{};
    if (collider != nullptr) {
        auto* bytes = static_cast<uint8_t*>(collider);
        bounds.center_x = *reinterpret_cast<float*>(bytes + 0x40);
        bounds.center_y = *reinterpret_cast<float*>(bytes + 0x44);
        bounds.extent_x = *reinterpret_cast<float*>(bytes + 0x48);
        bounds.extent_y = *reinterpret_cast<float*>(bytes + 0x4c);
    }
    return bounds;
}
SOS_CHEAT_SYSV void FakeIgnoreCollision(void* collider, void* other, uint8_t ignore, const void*) {
    ++g_game_calls;
    g_ignored[{collider, other}] = ignore != 0;
}
SOS_CHEAT_SYSV uint8_t FakeGetIgnoreCollision(void* collider, void* other, const void*) {
    ++g_game_calls;
    const auto found = g_ignored.find({collider, other});
    return found == g_ignored.end() ? 0 : (found->second ? 1 : 0);
}
SOS_CHEAT_SYSV int32_t FakeComponentCount(void* game_object, const void*) {
    ++g_game_calls;
    const auto found = g_components.find(game_object);
    return found == g_components.end() ? 0 : static_cast<int32_t>(found->second.size());
}
SOS_CHEAT_SYSV void* FakeComponentAt(void* game_object, int32_t index, const void*) {
    ++g_game_calls;
    const auto found = g_components.find(game_object);
    return found != g_components.end() && index >= 0 && size_t(index) < found->second.size()
               ? found->second[size_t(index)]
               : nullptr;
}
SOS_CHEAT_SYSV SosVector2 FakeMyPosition2D(void* movement, const void*) {
    ++g_game_calls;
    auto* bytes = static_cast<uint8_t*>(movement);
    return {*reinterpret_cast<float*>(bytes + 0x50), *reinterpret_cast<float*>(bytes + 0x54)};
}
SOS_CHEAT_SYSV void FakeMovePosition(void* movement, SosVector2 delta, const void*) {
    ++g_game_calls;
    g_moved.push_back(movement);
    auto* bytes = static_cast<uint8_t*>(movement);
    *reinterpret_cast<float*>(bytes + 0x50) += delta.x;
    *reinterpret_cast<float*>(bytes + 0x54) += delta.y;
}

#if defined(__x86_64__) || defined(_M_X64)
#define HOST_VECTOR(fn) fn
#define HOST_BOUNDS(fn) fn
#else
// A Vector2 travels in one xmm register and a Bounds through a hidden pointer, which AAPCS64 does neither of.
template <auto Fn> struct HostVector;
template <typename... Args, SosVector2 (*Fn)(Args...)> struct HostVector<Fn> {
    static double Call(void* self, double delta, const void* method) {
        if constexpr (sizeof...(Args) == 3) return std::bit_cast<double>(Fn(self, std::bit_cast<SosVector2>(delta), method));
        else return std::bit_cast<double>(Fn(self, method));
    }
};
template <void (*Fn)(void*, SosVector2, const void*)> struct HostVector<Fn> {
    static void Call(void* self, double delta, const void* method) { Fn(self, std::bit_cast<SosVector2>(delta), method); }
};
template <SosBounds (*Fn)(void*, const void*)> struct HostBounds {
    static SosBounds* Call(SosBounds* out, void* self, const void* method) { *out = Fn(self, method); return out; }
};
#define HOST_VECTOR(fn) HostVector<fn>::Call
#define HOST_BOUNDS(fn) HostBounds<fn>::Call
#endif

template <typename Slot, typename F> void Bind(Slot& slot, F fn) {
    slot = reinterpret_cast<Slot>(static_cast<uintptr_t>(sos_guest_handler(reinterpret_cast<const void*>(fn), "cheat test")));
}

SosCheatBindings FakeBindings() {
    SosCheatBindings b{};
    Bind(b.get_game_object, FakeGameObject);
    Bind(b.is_player, FakeIsPlayer);
    Bind(b.get_pawn, FakePawn);
    Bind(b.player_index, FakePlayerIndex);
    Bind(b.try_get_wallet, FakeWallet);
    Bind(b.item_by_id, FakeItemById);
    Bind(b.wallet_amount, FakeAmount);
    Bind(b.wallet_add, FakeAdd);
    Bind(b.slope_aligned, HOST_VECTOR(FakeSlope));
    Bind(b.string_new, FakeStringNew);
    Bind(b.transform_of, FakeTransformOf);
    Bind(b.parent_of, FakeParentOf);
    Bind(b.child_count, FakeChildCount);
    Bind(b.child_at, FakeChildAt);
    Bind(b.object_name, FakeObjectName);
    Bind(b.layer, FakeLayer);
    Bind(b.instance_id, FakeInstanceId);
    Bind(b.hit_collider, FakeHitCollider);
    Bind(b.is_trigger, FakeIsTrigger);
    Bind(b.enabled, FakeEnabled);
    Bind(b.attached_rigidbody, FakeAttachedRigidbody);
    Bind(b.body_type, FakeBodyType);
    Bind(b.collider_bounds, HOST_BOUNDS(FakeColliderBounds));
    Bind(b.ignore_collision, FakeIgnoreCollision);
    Bind(b.get_ignore_collision, FakeGetIgnoreCollision);
    Bind(b.component_count, FakeComponentCount);
    Bind(b.component_at, FakeComponentAt);
    Bind(b.move_position, HOST_VECTOR(FakeMovePosition));
    Bind(b.my_position_2d, HOST_VECTOR(FakeMyPosition2D));
    return b;
}

void Install(Synthetic& s, const SosCheatBuild* build, std::string* message = nullptr) {
    s.Protect(Access::ReadWrite);
    char text[600] = "";
    const SosCheatBindings bindings = FakeBindings();
    runtime_cheats_install_build(s.image, kImageSize, build, s.stubs, SOS_CHEAT_STUB_BYTES, &bindings, text, sizeof(text));
    s.Protect(Access::ReadExecute);
    // Read before any stub runs: one that pushes into the red zone also returns on a moved stack.
    static const uint8_t pushes[] = {0x6a, 0x00, 0x9c, 0x50, 0x51, 0x52}, down[] = {0x48, 0x8d, 0x64, 0x24, 0x80};
    uint8_t* const end = s.stubs + SOS_CHEAT_STUB_BYTES;
    for (uint8_t* at = std::search(s.stubs, end, std::begin(pushes), std::end(pushes)); at != end; at = std::search(at + 1, end, std::begin(pushes), std::end(pushes))) {
        Check(at - s.stubs >= 5 && std::memcmp(at - 5, down, 5) == 0, "a cheat stub steps below the red zone before its first push");
    }
    if (message) *message = text;
}

int Toggle(cheats::Toggle t) { return runtime_cheat_toggle_state(int(t)); }
int MultState(cheats::Multiplier m) { return runtime_cheat_multiplier_state(int(m)); }

std::string Notice(cheats::Action action) {
    const char* text = runtime_cheat_action_notice(int(action));
    return text ? text : "";
}

bool ChangedOnlyAt(const Synthetic& s, std::initializer_list<int> sites) {
    std::set<uint32_t> allowed;
    for (int site : sites)
        for (uint32_t i = 0; i < s.build.sites[site].length; ++i) allowed.insert(s.build.sites[site].rva + i);
    const std::set<uint32_t> changed = s.Changed();
    if (changed.empty()) return false;
    for (uint32_t at : changed)
        if (!allowed.contains(at)) return false;
    for (int site : sites)
        if (s.image[s.build.sites[site].rva] != 0xe9) return false;
    return true;
}

// ---- runtime on synthetic code ----------------------------------------------------------------------------------------

void TestMagicRuntime(Synthetic& s) {
    constexpr auto magic = cheats::Toggle::InfiniteMagic;
    using InlineManaFn = void(SOS_CHEAT_SYSV*)(void*, void*, float);
    const auto offset = s.Fn<VitalsFn>(kMagicFn);
    const auto event = s.Fn<InlineManaFn>(kMagicEventFn);
    const auto tick = s.Fn<InlineManaFn>(kMagicTickFn);
    Obj mana_p(true), mana_e, player1(true, 0), player2(true, 1), enemy, childMana, args;
    for (Obj* mana : {&mana_p, &mana_e, &childMana}) {
        mana->At<float>(0x28) = 20.0f;
        mana->At<float>(0x2c) = 40.0f;
    }
    runtime_cheats_start_text("cheat_infinite_magic=1\ncheat_infinite_spirit=1");
    Check(Toggle(magic) == SOS_CHEAT_ON && Toggle(cheats::Toggle::InfiniteSpirit) == SOS_CHEAT_ON,
          "saved Magic starts with all three hooks alongside Spirit");
    args.At<void*>(0x10) = &player1;
    for (int i = 0; i < 3; ++i) {
        offset(&mana_p, 3.0f);
        event(&mana_p, &player1, 3.0f);
        tick(&childMana, &args, -5.0f);
        Check(mana_p.At<float>(0x28) == 20.0f && childMana.At<float>(0x28) == 20.0f,
              "all paths preserve partial mana over repeated costs");
    }
    event(&mana_e, &enemy, 16.0f);
    offset(&mana_e, 12.0f);
    args.At<void*>(0x10) = &enemy;
    tick(&mana_e, &args, -4.0f);
    Check(mana_e.At<float>(0x28) == 8.0f, "all paths leave enemy spending native");
    offset(&mana_p, 24.0f);
    event(&mana_p, &player1, 25.0f);
    args.At<void*>(0x10) = &player2;
    tick(&childMana, &args, 3.0f);
    tick(&childMana, &args, -4.0f);
    Check(mana_p.At<float>(0x28) == 25.0f && childMana.At<float>(0x28) == 23.0f &&
              childMana.At<float>(0x2c) == 40.0f, "restoration remains native and a replacement player root is recognised");
    Obj replacementMana;
    replacementMana.At<float>(0x28) = 15.0f;
    event(&replacementMana, &player2, 4.0f);
    tick(&replacementMana, &args, -5.0f);
    Check(replacementMana.At<float>(0x28) == 15.0f, "a replacement mana instance is protected with no cached owner");
    event(&childMana, nullptr, 18.0f);
    tick(&childMana, nullptr, -3.0f);
    player2.At<void*>(0x10) = nullptr;
    tick(&childMana, &args, -2.0f);
    Check(childMana.At<float>(0x28) == 13.0f, "absent args and unavailable targets leave spending native");
    childMana.At<void*>(0x10) = nullptr;
    event(&childMana, &player1, 12.0f);
    Check(childMana.At<float>(0x28) == 12.0f, "an unavailable mana object is ignored by the cheat");
    runtime_cheat_toggle(int(magic));
    offset(&mana_p, 19.0f);
    event(&replacementMana, &player1, 10.0f);
    args.At<void*>(0x10) = &player1;
    tick(&replacementMana, &args, -5.0f);
    Check(mana_p.At<float>(0x28) == 19.0f && replacementMana.At<float>(0x28) == 5.0f,
          "F10 Off immediately restores native behavior at all three sites");
    runtime_cheat_toggle(int(magic));
    event(&replacementMana, &player1, 1.0f);
    Check(Toggle(magic) == SOS_CHEAT_ON && replacementMana.At<float>(0x28) == 5.0f,
          "F10 On reinstalls the inline event hook");
    runtime_cheat_toggle(int(magic));
    runtime_cheat_toggle(int(cheats::Toggle::InfiniteSpirit));
    Check(s.Pristine(), "Spirit and Magic Off leave no residual patch");
    const auto& third = s.build.sites[SOS_CHEAT_SITE_MAGIC_TICK];
    s.Protect(Access::ReadWriteExecute);
    s.image[third.rva] ^= 1;
    s.Protect(Access::ReadExecute);
    runtime_cheat_toggle(int(magic));
    event(&replacementMana, &player1, 1.0f);
    Check(Toggle(magic) != SOS_CHEAT_ON && replacementMana.At<float>(0x28) == 1.0f &&
              s.image[s.build.sites[SOS_CHEAT_SITE_MAGIC].rva] == 0xc5 &&
              s.image[s.build.sites[SOS_CHEAT_SITE_MAGIC_EVENT].rva] == 0xc4,
          "a foreign third site rolls back both earlier Magic detours");
    s.Protect(Access::ReadWriteExecute);
    s.image[third.rva] = third.original[0];
    s.Protect(Access::ReadExecute);
    Check(s.Pristine(), "Magic rollback restores the other sites byte for byte");
    Install(s, &s.build);
}

void TestSyntheticRuntime(const fs::path& sandbox) {
    Synthetic s;
    std::string message;
    Install(s, &s.build, &message);
    Check(message.find("9 of 9 ready") != std::string::npos && message.find("unavailable") == std::string::npos,
          "every cheat is ready: " + message);
    Check(s.Pristine(), "installing writes nothing to the game code");

    runtime_cheats_start_text("");
    Check(s.Pristine() && Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_OFF && !runtime_cheats_used(),
          "every cheat starts Off: the game code is original byte for byte");

    const auto god_hp = s.Fn<VitalsFn>(kGodHp);
    const auto god_grey = s.Fn<VitalsFn>(kGodGrey);
    Obj player(true), enemy(false);
    const auto vitals = [](Obj& o, float max, float hp, float grey) {
        o.At<float>(0x38) = max;
        o.At<float>(0x40) = hp;
        o.At<float>(0x44) = grey;
    };

    runtime_cheats_start_text("cheat_god_mode=1\n");
    Check(Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_ON && runtime_cheats_used(), "the saved God Mode starts On and marks cheats used");
    Check(ChangedOnlyAt(s, {SOS_CHEAT_SITE_GOD_HP, SOS_CHEAT_SITE_GOD_GREY}), "God Mode writes only its two jumps");
    const auto god_activity = [] { return runtime_cheat_toggle_activity(int(cheats::Toggle::GodMode)); };
    const SosCheatActivity god_start = god_activity();
    vitals(player, 100.0f, 60.0f, 10.0f);
    god_hp(&player, -30.0f);
    Check(player.At<float>(0x40) == 100.0f && player.At<float>(0x44) == 0.0f, "God Mode: the player's damage leaves HP full and grey 0");
    const SosCheatActivity god_hit = god_activity();
    Check(god_hit.runs == god_start.runs + 1 && god_hit.effects == god_start.effects + 1,
          "God Mode diagnostics: the hook run and its effect on the player are counted");
    vitals(player, 100.0f, 60.0f, 0.0f);
    god_hp(&player, 5.0f);
    Check(player.At<float>(0x40) == 105.0f, "God Mode: a heal still reaches the game, which clamps it");
    vitals(enemy, 100.0f, 60.0f, 0.0f);
    const SosCheatActivity god_before_enemy = god_activity();
    god_hp(&enemy, -30.0f);
    Check(enemy.At<float>(0x40) == 30.0f, "God Mode: an enemy takes its damage");
    Check(god_activity().runs == god_before_enemy.runs + 1 && god_activity().effects == god_before_enemy.effects,
          "God Mode diagnostics: a hook run on an enemy is no effect");
    vitals(player, 100.0f, 80.0f, 5.0f);
    god_grey(&player, 20.0f);
    Check(player.At<float>(0x44) == 0.0f && player.At<float>(0x40) == 100.0f, "God Mode: grey health does not reduce the bar");
    vitals(enemy, 100.0f, 80.0f, 5.0f);
    god_grey(&enemy, 20.0f);
    Check(enemy.At<float>(0x44) == 25.0f, "God Mode: an enemy's grey health is unchanged");

    runtime_cheat_toggle(int(cheats::Toggle::GodMode));
    Check(Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_OFF && s.Pristine(), "F10 Off restores the original bytes");
    Check(runtime_cheat_saved_toggle(int(cheats::Toggle::GodMode)) == 1, "the F10 override leaves the saved value On");
    vitals(player, 100.0f, 60.0f, 0.0f);
    const SosCheatActivity god_off = god_activity();
    god_hp(&player, -30.0f);
    Check(player.At<float>(0x40) == 30.0f, "God Mode Off: the game's own damage again");
    Check(god_activity().runs == god_off.runs, "God Mode Off: the removed hook no longer runs");
    runtime_cheats_start_text("cheat_god_mode=1\n");
    Check(Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_ON, "a new session clears the override and follows the saved value");
    runtime_cheats_start_text("");
    Check(s.Pristine() && runtime_cheats_used(), "a session with every cheat Off is original again; used stays set");

    runtime_cheat_toggle(int(cheats::Toggle::InfiniteSpirit));
    Obj spirit_p(true), spirit_e(false);
    spirit_p.At<float>(0x20) = 20.0f;
    spirit_p.At<float>(0x24) = 50.0f;
    s.Fn<VitalsFn>(kSpiritFn)(&spirit_p, -10.0f);
    Check(spirit_p.At<float>(0x20) == 50.0f, "Spirit: consumption blocked, meter at its maximum");
    spirit_p.At<float>(0x20) = 50.0f;
    s.Fn<VitalsFn>(kSpiritFn)(&spirit_p, 5.0f);
    Check(spirit_p.At<float>(0x20) == 55.0f, "Spirit: a gain is allowed (the game clamps it)");
    spirit_e.At<float>(0x20) = 20.0f;
    spirit_e.At<float>(0x24) = 50.0f;
    s.Fn<VitalsFn>(kSpiritFn)(&spirit_e, -10.0f);
    Check(spirit_e.At<float>(0x20) == 10.0f, "Spirit: only the player");
    runtime_cheat_toggle(int(cheats::Toggle::InfiniteSpirit));

    TestMagicRuntime(s);


    // Damage: EventModule_Damage::ApplyModule scales only the private cloned DamageConfig and returns directly to guest code.
    Obj shared_config, source_p(true), source_p2(true), source_e(false), target_p(true), target_e(false), target_e2(false), args;
    const auto strike = [&](Obj* source, Obj* target, float damage, bool unmodifiable = false) {
        shared_config.At<float>(0x10) = damage;
        shared_config.bytes[0x35] = unmodifiable ? 1 : 0;
        Obj clone = shared_config;
        args.At<void*>(0x18) = source;
        return s.Fn<DamageFn>(kDamageFn)(&args, target, &clone);
    };
    Check(strike(&source_p, &target_e, 10.0f) == 10.0f, "Damage Off: original damage");
    const int expected_cycle[] = {2, 4, 6, 10, 1};
    for (int factor : expected_cycle) {
        runtime_cheat_cycle(int(cheats::Multiplier::Damage));
        Check(runtime_cheat_multiplier_value(int(cheats::Multiplier::Damage)) == factor, "Damage cycles to " + std::to_string(factor));
        const float dealt = strike(&source_p, &target_e, 10.0f);
        Check(dealt == 10.0f * float(factor), "Damage " + std::to_string(factor) + "x: player to enemy");
        Check(shared_config.At<float>(0x10) == 10.0f, "Damage " + std::to_string(factor) + "x: shared config is never mutated");
        if (factor == 2 || factor == 10) {
            Check(strike(&source_p2, &target_e2, 10.0f) == 10.0f * float(factor),
                  "Damage " + std::to_string(factor) + "x: co-op player 2 to second enemy");
            Check(strike(&source_e, &target_p, 10.0f) == 10.0f, "Damage " + std::to_string(factor) + "x: enemy to player is not multiplied");
            Check(strike(&source_e, &target_e, 10.0f) == 10.0f, "Damage " + std::to_string(factor) + "x: environment damage is not multiplied");
            Check(strike(&source_p, &target_p, 10.0f) == 10.0f, "Damage " + std::to_string(factor) + "x: self damage is not multiplied");
            Check(strike(&source_p, &target_e, 0.0f) == 0.0f, "Damage " + std::to_string(factor) + "x: zero stays zero");
            Check(strike(&source_p, &target_e, -10.0f) == -10.0f, "Damage " + std::to_string(factor) + "x: negative stays negative");
            Check(std::isnan(strike(&source_p, &target_e, std::numeric_limits<float>::quiet_NaN())), "Damage " + std::to_string(factor) + "x: NaN is left alone");
            Check(std::isinf(strike(&source_p, &target_e, std::numeric_limits<float>::infinity())), "Damage " + std::to_string(factor) + "x: infinity is left alone");
            Check(strike(&source_p, &target_e, 10.0f, true) == 10.0f, "Damage " + std::to_string(factor) + "x: unmodifiable damage is left alone");
            // Destroyed target (m_CachedPtr == 0) is not multiplied.
            Obj dead_target(false);
            dead_target.At<void*>(0x10) = nullptr;
            Check(strike(&source_p, &dead_target, 10.0f) == 10.0f, "Damage " + std::to_string(factor) + "x: destroyed target is left alone");
        }
        if (factor == 10) {
            const float huge = std::numeric_limits<float>::max() / 5.0f;
            Check(strike(&source_p, &target_e, huge) == huge, "Damage 10x: overflow is not multiplied");
            // Regression for crash 212: lethal hit + exception/callback after DamageFn runs on pure guest stack (no host frame).
            bool caught = false;
            try {
                const float lethal = strike(&source_p, &target_e, 25.0f);
                Check(lethal == 250.0f && shared_config.At<float>(0x10) == 25.0f,
                      "Damage 10x: lethal hit leaves shared config untouched");
                throw 42;
            } catch (int code) {
                caught = (code == 42);
            }
            Check(caught && strike(&source_p, &target_e2, 25.0f) == 250.0f,
                  "Damage 10x: exception after hit leaves runtime clean with no cumulative multiplication");
        }
    }
    Check(MultState(cheats::Multiplier::Damage) == SOS_CHEAT_OFF && s.Pristine(), "Damage back to Off restores the code");
    runtime_cheats_start_text("cheat_damage_multiplier=100\n");
    Check(MultState(cheats::Multiplier::Damage) == SOS_CHEAT_OFF && s.Pristine(), "saved 100x starts Off");

    // Super Armor: real trampolines on all four sites, independent of God Mode.
    {
        const auto sa_react = s.Fn<SuperArmorReactFn>(kSuperArmorReactFn);
        const auto sa_impulse = s.Fn<SuperArmorImpulseFn>(kSuperArmorImpulseFn);
        const auto sa_trigger_kb = s.Fn<SuperArmorTriggerKbFn>(kSuperArmorTriggerKbFn);
        const auto sa_last_impulse = s.Fn<SuperArmorLastImpulseFn>(kSuperArmorLastImpulseFn);
        std::vector<void*> move_vtable(0x260 / 8, nullptr);
        Bind(move_vtable[0x238 / 8], HOST_VECTOR(FakeApplyForce));
        Obj p_reactor(true), e_reactor(false), p_move(true), e_move(false), p_obj(true), e_obj(false), hit_p, hit_e;
        p_move.At<void*>(0) = move_vtable.data();
        e_move.At<void*>(0) = move_vtable.data();

        hit_p.bytes[0x43] = 0;
        sa_react(&p_reactor, &hit_p);
        Check(hit_p.bytes[0x43] == 0, "Super Armor Off: hitAffectedBySuperArmor stays 0");
        SosVector2 imp = sa_impulse(&p_move, {1.0f, 0.5f}, 12.0f);
        Check(imp.x == 12.0f && imp.y == 6.0f, "Super Armor Off: hit impulse applies normally");
        g_trigger_kb_calls = 0;
        sa_trigger_kb(&p_move, {5.0f, 2.0f});
        Check(g_trigger_kb_calls == 1, "Super Armor Off: trigger knockback applies");
        p_obj.bytes[0x30] = 0;
        sa_last_impulse(&p_obj, {4.0f, 0.0f});
        Check(p_obj.bytes[0x30] == 1, "Super Armor Off: last-hit impulse applies");

        runtime_cheats_start_text("cheat_super_armor=1\n");
        Check(Toggle(cheats::Toggle::SuperArmor) == SOS_CHEAT_ON && Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_OFF,
              "Super Armor starts On independently of God Mode");
        Check(ChangedOnlyAt(s, {SOS_CHEAT_SITE_SUPER_ARMOR_REACT, SOS_CHEAT_SITE_SUPER_ARMOR_IMPULSE,
                                SOS_CHEAT_SITE_SUPER_ARMOR_TRIGGER_KB, SOS_CHEAT_SITE_SUPER_ARMOR_LAST_IMPULSE}),
              "Super Armor writes only its four jumps");
        hit_p.bytes[0x43] = 0;
        hit_e.bytes[0x43] = 0;
        sa_react(&p_reactor, &hit_p);
        sa_react(&e_reactor, &hit_e);
        Check(hit_p.bytes[0x43] == 1 && hit_e.bytes[0x43] == 0,
              "Super Armor On: marks player hitAffectedBySuperArmor=1, leaves enemy 0");
        imp = sa_impulse(&p_move, {1.0f, 0.5f}, 12.0f);
        Check(imp.x == 0.0f && imp.y == 0.0f, "Super Armor On: zeros player hit impulse");
        imp = sa_impulse(&e_move, {1.0f, 0.5f}, 12.0f);
        Check(imp.x == 12.0f && imp.y == 6.0f, "Super Armor On: enemy hit impulse preserved");
        g_trigger_kb_calls = 0;
        sa_trigger_kb(&p_move, {5.0f, 2.0f});
        Check(g_trigger_kb_calls == 0, "Super Armor On: skips player trigger knockback");
        sa_trigger_kb(&e_move, {5.0f, 2.0f});
        Check(g_trigger_kb_calls == 1, "Super Armor On: enemy trigger knockback preserved");
        p_obj.bytes[0x30] = 0;
        e_obj.bytes[0x30] = 0;
        sa_last_impulse(&p_obj, {4.0f, 0.0f});
        sa_last_impulse(&e_obj, {4.0f, 0.0f});
        Check(p_obj.bytes[0x30] == 0 && e_obj.bytes[0x30] == 1,
              "Super Armor On: skips player last-hit impulse, keeps enemy");
        vitals(player, 100.0f, 30.0f, 0.0f);
        god_hp(&player, -30.0f);
        Check(player.At<float>(0x40) == 0.0f, "Super Armor On + God Mode Off: player takes damage and can reach 0 HP");

        runtime_cheat_toggle(int(cheats::Toggle::GodMode));
        vitals(player, 100.0f, 60.0f, 0.0f);
        god_hp(&player, -30.0f);
        Check(player.At<float>(0x40) == 100.0f, "Super Armor + God Mode: no HP loss");
        hit_p.bytes[0x43] = 0;
        sa_react(&p_reactor, &hit_p);
        imp = sa_impulse(&p_move, {1.0f, 0.5f}, 12.0f);
        Check(hit_p.bytes[0x43] == 1 && imp.x == 0.0f && imp.y == 0.0f, "Super Armor + God Mode: no hit reaction or knockback");

        for (int i = 0; i < 4; ++i) runtime_cheat_toggle(int(cheats::Toggle::SuperArmor));
        runtime_cheat_toggle(int(cheats::Toggle::SuperArmor));
        runtime_cheat_toggle(int(cheats::Toggle::GodMode));
        Check(Toggle(cheats::Toggle::SuperArmor) == SOS_CHEAT_OFF && runtime_cheat_saved_toggle(int(cheats::Toggle::SuperArmor)) == 1 &&
                  s.Pristine(),
              "Super Armor F10 Off restores bytes and keeps saved value");
        runtime_cheats_start_text("");
        Check(Toggle(cheats::Toggle::SuperArmor) == SOS_CHEAT_OFF && s.Pristine(), "Super Armor resets on new session");
    }

    const auto move = s.Fn<VectorFn>(kMovementFn);
    Obj mover_p(true), mover_e(false);
    SosVector2 out = move(&mover_p, {0.5f, -0.25f});
    Check(out.x == 0.5f && out.y == -0.25f, "Movement Off: the original call (relocated rel32 not involved) returns the input");
    const auto move_activity = [] { return runtime_cheat_multiplier_activity(int(cheats::Multiplier::MovementSpeed)); };
    const SosCheatActivity move_start = move_activity();
    runtime_cheat_cycle(int(cheats::Multiplier::MovementSpeed));
    out = move(&mover_p, {0.5f, -0.25f});
    Check(out.x == 1.0f && out.y == -0.5f, "Movement 2x: the player's input movement doubles");
    out = move(&mover_e, {0.5f, -0.25f});
    Check(out.x == 0.5f, "Movement 2x: other characters are unchanged");
    Check(move_activity().runs == move_start.runs + 2 && move_activity().effects == move_start.effects + 1,
          "Movement diagnostics: two hook runs, one effect (the player)");
    runtime_cheat_cycle(int(cheats::Multiplier::MovementSpeed));
    Check(s.Pristine(), "Movement Off restores the code");
    move(&mover_p, {0.5f, -0.25f});
    Check(move_activity().runs == move_start.runs + 2, "Movement Off: the removed hook no longer runs");

    const auto jump = s.Fn<VectorFn>(kJumpFn);
    Obj jumper_ctx(true), jumper_state, other_ctx(false), other_state;
    jumper_state.At<void*>(0x58) = &jumper_ctx;
    other_state.At<void*>(0x58) = &other_ctx;
    for (int factor : {2, 4, 6}) {
        runtime_cheat_cycle(int(cheats::Multiplier::JumpHeight));
        const SosVector2 up = jump(&jumper_state, {0.25f, 2.0f});
        Check(std::fabs(up.y - 2.0f * std::sqrt(float(factor))) < 1e-5f && up.x == 0.25f,
              "Jump " + std::to_string(factor) + "x: the player's impulse is scaled by sqrt(" + std::to_string(factor) + ")");
        Check(jump(&other_state, {0.25f, 2.0f}).y == 2.0f, "Jump " + std::to_string(factor) + "x: another character is unchanged");
        Check(jump(&jumper_state, {0.25f, -2.0f}).y == -2.0f, "Jump " + std::to_string(factor) + "x: a downward impulse is unchanged");
    }
    runtime_cheat_cycle(int(cheats::Multiplier::JumpHeight));
    Check(s.Pristine() && MultState(cheats::Multiplier::JumpHeight) == SOS_CHEAT_OFF, "Jump Off restores the code");

    // Item actions run on the game thread inside PlayerController.Update, never where they are requested.
    Obj pawn(true), wallet, controller1, controller2;
    wallet.At<void*>(0x20) = &wallet;
    controller1.At<int32_t>(0x1c) = 0;
    controller2.At<int32_t>(0x1c) = 1;
    g_pawn = &pawn;
    g_wallet = &wallet;
    std::vector<Obj> items(11);
    g_items.clear();
    g_items[cheats::kBloodOrbId] = &items[0];
    for (size_t i = 0; i < 9; ++i) g_items[cheats::kUpgradeMaterialIds[i]] = &items[1 + i];
    g_items["loot_boss_cyclops"] = &items[10];
    g_counts.clear();
    g_counts[&items[0]] = 500;
    const auto tick = s.Fn<ObjectFn>(kWalletFn);
    g_game_calls = 0;
    runtime_cheat_action(int(cheats::Action::AddBloodOrbs));
    Check(g_game_calls == 0, "requesting an action calls no game function on the requesting thread");
    Check(runtime_cheat_action_state(int(cheats::Action::AddBloodOrbs)) == SOS_CHEAT_PENDING, "a requested action waits for the game");
    Check(ChangedOnlyAt(s, {SOS_CHEAT_SITE_WALLET_TICK}),
          "the wait hooks PlayerController.Update only");
    runtime_cheat_action(int(cheats::Action::AddUpgradeMaterials));
    Check(Notice(cheats::Action::AddUpgradeMaterials) == "Busy",
          "a second action while one waits is Busy");
    tick(&controller2);
    Check(g_counts[&items[0]] == 500, "player 2's controller does not take the action");
    tick(&controller1);
    Check(g_counts[&items[0]] == 1500, "Add 1000 Blood Orbs adds exactly 1000 to the wallet's count");
    Check(!g_hides.empty() && g_hides.back().has_value == 0, "Blood Orbs are announced as a pickup would be");
    Check(Notice(cheats::Action::AddBloodOrbs) == "+1000", "the row shows +1000");
    Check(s.Pristine() && runtime_cheat_action_state(int(cheats::Action::AddBloodOrbs)) == SOS_CHEAT_OFF,
          "the Update hook is removed once the action ran");
    tick(&controller1);
    Check(g_counts[&items[0]] == 1500, "the action runs once per press");

    runtime_cheat_action(int(cheats::Action::AddUpgradeMaterials));
    tick(&controller1);
    bool tens = true;
    for (size_t i = 0; i < 9; ++i) tens &= g_counts[&items[1 + i]] == 10;
    Check(tens, "Add 10 Upgrade Materials adds 10 of each of the nine materials");
    Check(g_counts[&items[10]] == 0, "no boss trophy is added");
    Check(g_hides.back().has_value == 1 && g_hides.back().value == 1, "materials are added without a pickup notice");

    g_items.erase("loot_rare_spear");
    const std::map<void*, int64_t> before = g_counts;
    runtime_cheat_action(int(cheats::Action::AddUpgradeMaterials));
    tick(&controller1);
    Check(g_counts == before, "an unknown material adds nothing at all");
    Check(Notice(cheats::Action::AddUpgradeMaterials) == "Unavailable",
          "the row says Unavailable");
    g_items["loot_rare_spear"] = &items[5];

    g_pawn = nullptr;
    runtime_cheat_action(int(cheats::Action::AddBloodOrbs));
    tick(&controller1);
    Check(g_counts[&items[0]] == 1500 && s.Pristine(), "without a player nothing is added and the hook is removed");
    g_pawn = &pawn;

    g_counts[&items[0]] = std::numeric_limits<int64_t>::max() - 5;
    runtime_cheat_action(int(cheats::Action::AddBloodOrbs));
    tick(&controller1);
    Check(g_counts[&items[0]] == std::numeric_limits<int64_t>::max() - 5, "a count at its largest is never wrapped");

    runtime_cheat_action(int(cheats::Action::AddBloodOrbs));
    std::this_thread::sleep_for(std::chrono::milliseconds(1150));
    runtime_cheats_frame();
    Check(runtime_cheat_action_state(int(cheats::Action::AddBloodOrbs)) == SOS_CHEAT_OFF && s.Pristine(),
          "an action no controller takes in time is given up and its hook removed");
    Check(Notice(cheats::Action::AddBloodOrbs) == "Unavailable",
          "a timed out action says Unavailable");

    // A restore that fails is Failed, never Off; a retry restores once the code is ours again.
    runtime_cheat_toggle(int(cheats::Toggle::GodMode));
    const uint32_t hp_site = s.build.sites[SOS_CHEAT_SITE_GOD_HP].rva;
    uint8_t patched[5];
    std::memcpy(patched, s.image + hp_site, 5);
    s.Protect(Access::ReadWriteExecute);
    std::memset(s.image + hp_site, 0x90, 5);
    runtime_cheat_toggle(int(cheats::Toggle::GodMode));
    Check(Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_FAILED, "a restore over foreign bytes reports Failed, not Off");
    s.Protect(Access::ReadWriteExecute);  // a POSIX cheat write leaves the page read-execute
    std::memcpy(s.image + hp_site, patched, 5);
    s.Protect(Access::ReadExecute);
    runtime_cheat_toggle(int(cheats::Toggle::GodMode));
    Check(Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_OFF && s.Pristine(), "the retry restores the original bytes");

    runtime_cheat_toggle(int(cheats::Toggle::GodMode));
    s.Protect(Access::ReadWriteExecute);
    std::memset(s.image + hp_site, 0x90, 5);
    runtime_cheat_toggle(int(cheats::Toggle::GodMode));
    Check(Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_FAILED, "a second foreign write fails the restore again");
    s.Protect(Access::ReadWriteExecute);
    std::memcpy(s.image + hp_site, s.build.sites[SOS_CHEAT_SITE_GOD_HP].original, 5);
    s.Protect(Access::ReadExecute);
    runtime_cheat_toggle(int(cheats::Toggle::GodMode));
    Check(Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_OFF && s.Pristine(),
          "a partly restored cheat restores its other sites and leaves Failed");
    runtime_cheat_toggle(int(cheats::Toggle::GodMode));
    Check(Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_ON &&
              ChangedOnlyAt(s, {SOS_CHEAT_SITE_GOD_HP, SOS_CHEAT_SITE_GOD_GREY}) &&
              s.image[hp_site] == patched[0],
          "God Mode turns on again with both sites");
    runtime_cheat_toggle(int(cheats::Toggle::GodMode));
    Check(Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_OFF && s.Pristine(), "and off again");

    // F10 never writes the settings file.
    const fs::path file = sandbox / "sons_of_sparta.ini";
    { std::ofstream(file, std::ios::binary) << "cheat_infinite_magic=1\ncheat_jump_height=4\n"; }
    const auto read = [&] {
        std::ifstream in(file, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    };
    const std::string written = read();
    runtime_cheats_start(file.string().c_str());
    Check(Toggle(cheats::Toggle::InfiniteMagic) == SOS_CHEAT_ON && runtime_cheat_multiplier_value(int(cheats::Multiplier::JumpHeight)) == 4,
          "the session starts from the settings file");
    runtime_cheat_toggle(int(cheats::Toggle::InfiniteMagic));
    runtime_cheat_cycle(int(cheats::Multiplier::JumpHeight));
    runtime_cheat_toggle(int(cheats::Toggle::GodMode));
    Check(read() == written, "F10 changes are not written to the settings file");
    Check(runtime_cheat_saved_toggle(int(cheats::Toggle::InfiniteMagic)) == 1 &&
              runtime_cheat_saved_multiplier(int(cheats::Multiplier::JumpHeight)) == 4,
          "F10 changes leave the saved values alone");
    runtime_cheats_start(file.string().c_str());
    Check(Toggle(cheats::Toggle::InfiniteMagic) == SOS_CHEAT_ON && Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_OFF &&
              runtime_cheat_multiplier_value(int(cheats::Multiplier::JumpHeight)) == 4,
          "the next session starts from the saved values, not the overrides");
    runtime_cheats_start_text("");
    Check(s.Pristine(), "every cheat Off: no residual patch");
}

void TestOnlineLockout() {
    Synthetic s;
    Install(s, &s.build);
    runtime_cheats_set_online(0);
    runtime_cheats_start_text("cheat_god_mode=1\ncheat_damage_multiplier=10\n");
    Check(Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_ON, "online lockout starts from an active cheat");
    Check(runtime_cheat_multiplier_value(int(cheats::Multiplier::Damage)) == 10, "online lockout starts from a multiplier");
    runtime_cheat_action(int(cheats::Action::AddBloodOrbs));
    Check(runtime_cheat_action_state(int(cheats::Action::AddBloodOrbs)) == SOS_CHEAT_PENDING,
          "the action is pending before Online Play");
    runtime_cheats_set_online(1);
    Check(runtime_cheats_online_locked() == 1, "Online Play locks cheats");
    Check(Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_OFF, "Online Play turns every toggle Off");
    Check(runtime_cheat_multiplier_value(int(cheats::Multiplier::Damage)) == cheats::kOff,
          "Online Play resets every multiplier");
    Check(runtime_cheat_action_state(int(cheats::Action::AddBloodOrbs)) == SOS_CHEAT_OFF,
          "Online Play drops a pending one-shot action");
    Check(s.Pristine(), "Online Play removes the native cheat hooks");
    runtime_cheats_start_text("cheat_god_mode=1\ncheat_damage_multiplier=10\n");
    Check(Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_OFF && runtime_cheat_saved_toggle(int(cheats::Toggle::GodMode)) == 0,
          "the saved cheats do not re-enable under Online Play");
    Check(runtime_cheat_multiplier_value(int(cheats::Multiplier::Damage)) == cheats::kOff &&
              runtime_cheat_saved_multiplier(int(cheats::Multiplier::Damage)) == cheats::kOff,
          "the saved multipliers do not re-enable under Online Play");
    Check(runtime_cheats_configured() == 1, "the settings still count as configured cheats under Online Play");
    runtime_cheats_start_text("");
    Check(runtime_cheats_configured() == 0, "settings without cheats are not configured cheats");
    runtime_cheat_toggle(int(cheats::Toggle::GodMode));
    runtime_cheat_cycle(int(cheats::Multiplier::Damage));
    runtime_cheat_action(int(cheats::Action::AddBloodOrbs));
    Check(Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_OFF &&
              runtime_cheat_multiplier_value(int(cheats::Multiplier::Damage)) == cheats::kOff &&
              runtime_cheat_action_state(int(cheats::Action::AddBloodOrbs)) == SOS_CHEAT_OFF,
          "menu hotkeys and actions are refused under Online Play");
    runtime_cheats_set_online(0);
    Check(!runtime_cheats_online_locked() && Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_OFF &&
              runtime_cheat_multiplier_value(int(cheats::Multiplier::Damage)) == cheats::kOff,
          "turning Online Play off does not re-enable cheats by itself");
    runtime_cheats_start_text("cheat_god_mode=1\n");
    Check(Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_ON, "cheats are available again after Online Play is turned off");
    runtime_cheats_start_text("");
}

void TestGateRuntime() {
    Synthetic s;
    Install(s, &s.build);
    runtime_cheats_start_text("cheat_pass_through_gates=1\n");
    Check(Toggle(cheats::Toggle::PassThroughGates) == SOS_CHEAT_ON &&
              runtime_cheat_saved_toggle(int(cheats::Toggle::PassThroughGates)) == 1,
          "a saved Pass Through Gates On starts the session On");
    runtime_cheat_toggle(int(cheats::Toggle::PassThroughGates));
    Check(Toggle(cheats::Toggle::PassThroughGates) == SOS_CHEAT_OFF &&
              runtime_cheat_saved_toggle(int(cheats::Toggle::PassThroughGates)) == 1 && s.Pristine(),
          "F10 Off is a session override and restores the original bytes");
    runtime_cheats_start_text("");
    Check(Toggle(cheats::Toggle::PassThroughGates) == SOS_CHEAT_OFF &&
              runtime_cheat_saved_toggle(int(cheats::Toggle::PassThroughGates)) == 0,
          "a session without the key starts Off");

    Obj player(true, 100);
    Obj main(false, 10), falling(false, 11);
    Obj gate_root(false, 20, "Gate_SP1"), gate_child(false, 21, "GateBlocker_SP1"),
        gate_child2(false, 23, "GateBlocker_SP1_Open");
    player.At<void*>(0x90) = &main;
    player.At<void*>(0x178) = &falling;
    player.At<float>(0x2c) = 1.0f;
    player.At<float>(0x50) = -1.0f;
    main.At<float>(0x40) = -1.0f;
    main.At<float>(0x48) = 0.2f;
    falling.At<float>(0x40) = -1.0f;
    falling.At<float>(0x48) = 0.2f;
    gate_child.At<void*>(0x20) = &gate_root;
    gate_child.At<float>(0x40) = 0.0f;
    gate_child.At<float>(0x48) = 0.5f;
    gate_child2.At<void*>(0x20) = &gate_root;
    gate_child2.At<float>(0x40) = 0.0f;
    gate_child2.At<float>(0x48) = 0.5f;
    g_children[&gate_root] = {&gate_child, &gate_child2};
    g_components[&gate_child] = {&gate_child};
    g_components[&gate_child2] = {&gate_child2};
    g_colliders[10] = &main;
    g_colliders[11] = &falling;
    g_colliders[21] = &gate_child;
    g_colliders[23] = &gate_child2;
    g_ignored.clear();
    g_moved.clear();

    runtime_cheat_toggle(int(cheats::Toggle::PassThroughGates));
    Check(Toggle(cheats::Toggle::PassThroughGates) == SOS_CHEAT_ON, "Pass Through Gates On");
    Check(!s.Pristine(), "Pass Through Gates installs its three sites");

    uint8_t hit[0x40] = {};
    *reinterpret_cast<int32_t*>(hit + 0x20) = 21;
    *reinterpret_cast<void**>(hit + 0x30) = &player;
    *reinterpret_cast<float*>(hit + 0x10) = -1.0f; // the gate's normal opposes the rightward stick
    auto blocked = s.Fn<GateBlockedFn>(kGateBlockedFn);
    Check(blocked(hit) == nullptr, "a compatible gate ahead of the player reads as no hit");
    const auto move = s.Fn<GateMoveFn>(kGateMoveFn);
    move(&player, {0.0f, 0.0f});
    Check(g_ignored[{&main, &gate_child}] && g_ignored[{&falling, &gate_child}] &&
              g_ignored[{&main, &gate_child2}] && g_ignored[{&falling, &gate_child2}],
          "the crossing ignores both player colliders against both gate colliders");
    Check(!g_moved.empty() && g_moved.back() == &player, "the gate hook still moves the player through MovePosition");

    player.At<float>(0x50) = -0.5f;
    main.At<float>(0x40) = -0.5f;
    falling.At<float>(0x40) = -0.5f;
    move(&player, {0.0f, 0.0f});
    player.At<float>(0x50) = 0.0f;
    main.At<float>(0x40) = 0.0f;
    falling.At<float>(0x40) = 0.0f;
    move(&player, {0.0f, 0.0f});

    runtime_cheat_toggle(int(cheats::Toggle::PassThroughGates));
    Check(Toggle(cheats::Toggle::PassThroughGates) == SOS_CHEAT_PENDING,
          "Off during a crossing is pending, not Off");
    Check(g_ignored[{&main, &gate_child}] && g_ignored[{&falling, &gate_child}] &&
              g_ignored[{&main, &gate_child2}] && g_ignored[{&falling, &gate_child2}],
          "Off during a crossing keeps the collisions ignored while the player is inside the gate");
    Check(blocked(hit) == nullptr, "a pending crossing still reads its gate as clear to the movement states");
    move(&player, {0.0f, 0.0f});
    Check(Toggle(cheats::Toggle::PassThroughGates) == SOS_CHEAT_PENDING,
          "the pending crossing is not restored inside the gate");
    Check(g_ignored[{&main, &gate_child}] && g_ignored[{&falling, &gate_child}],
          "the pending crossing keeps the collisions ignored inside the gate");

    player.At<float>(0x50) = 1.0f;
    main.At<float>(0x40) = 1.0f;
    falling.At<float>(0x40) = 1.0f;
    move(&player, {0.0f, 0.0f});
    Check(!g_ignored[{&main, &gate_child}] && !g_ignored[{&falling, &gate_child}] &&
              !g_ignored[{&main, &gate_child2}] && !g_ignored[{&falling, &gate_child2}],
          "the collisions return once the player is past the gate");
    runtime_cheats_frame();
    Check(Toggle(cheats::Toggle::PassThroughGates) == SOS_CHEAT_OFF && s.Pristine(),
          "the pending Off completes after the crossing, restoring the original bytes");

    // A pair the game already ignored stays ignored after the cheat restores its own changes.
    g_ignored[{&main, &gate_child}] = true;
    player.At<float>(0x50) = -1.0f;
    main.At<float>(0x40) = -1.0f;
    falling.At<float>(0x40) = -1.0f;
    runtime_cheat_toggle(int(cheats::Toggle::PassThroughGates));
    blocked(hit);
    move(&player, {0.0f, 0.0f});
    Check(g_ignored[{&main, &gate_child}], "a pair the game already ignored is not un-ignored");
    runtime_cheat_toggle(int(cheats::Toggle::PassThroughGates));
    player.At<float>(0x50) = 2.0f;
    main.At<float>(0x40) = 2.0f;
    falling.At<float>(0x40) = 2.0f;
    move(&player, {0.0f, 0.0f});
    Check(g_ignored[{&main, &gate_child}], "the original ignore state is restored, not forced to false");
    runtime_cheats_frame();
    g_ignored.clear();

    // A kinematic block or collider is a moving platform, not a gate.
    runtime_cheat_toggle(int(cheats::Toggle::PassThroughGates));
    Obj block(false, 22, "Blocker"), body(false, 30);
    block.At<void*>(0x30) = &body;
    block.At<float>(0x40) = 0.0f;
    block.At<float>(0x48) = 0.5f;
    g_components[&block] = {&block};
    g_colliders[22] = &block;
    g_body_types[&body] = 1;
    uint8_t block_hit[0x40] = {};
    *reinterpret_cast<int32_t*>(block_hit + 0x20) = 22;
    *reinterpret_cast<void**>(block_hit + 0x30) = &player;
    *reinterpret_cast<float*>(block_hit + 0x10) = -1.0f;
    player.At<float>(0x50) = -1.0f;
    main.At<float>(0x40) = -1.0f;
    falling.At<float>(0x40) = -1.0f;
    blocked(block_hit);
    move(&player, {0.0f, 0.0f});
    Check(g_ignored.empty(), "a kinematic block does not start a crossing");
    block.At<void*>(0x30) = nullptr;
    g_body_types.clear();

    // WorldTransitioning gives the collisions back before the scene is torn down.
    player.At<float>(0x50) = -1.0f;
    main.At<float>(0x40) = -1.0f;
    falling.At<float>(0x40) = -1.0f;
    blocked(hit);
    move(&player, {0.0f, 0.0f});
    Check(g_ignored[{&main, &gate_child}], "a crossing is active before the world transition");
    FakeString transition("WorldTransitioning");
    s.Fn<GateLockFn>(kGateLockFn)(&player, transition.bytes, 1);
    Check(!g_ignored[{&main, &gate_child}] && !g_ignored[{&falling, &gate_child}] &&
              !g_ignored[{&main, &gate_child2}] && !g_ignored[{&falling, &gate_child2}],
          "the world transition restores the collisions");
    runtime_cheat_toggle(int(cheats::Toggle::PassThroughGates));
    runtime_cheats_frame();
    Check(Toggle(cheats::Toggle::PassThroughGates) == SOS_CHEAT_OFF && s.Pristine(),
          "the gate is Off and original after a world transition");

    // A destroyed part ends the crossing and is dropped without touching its stale pointer.
    runtime_cheat_toggle(int(cheats::Toggle::PassThroughGates));
    player.At<float>(0x50) = -1.0f;
    main.At<float>(0x40) = -1.0f;
    falling.At<float>(0x40) = -1.0f;
    blocked(hit);
    move(&player, {0.0f, 0.0f});
    Check(g_ignored[{&main, &gate_child}], "a crossing is active before the part is destroyed");
    g_colliders.erase(23);
    move(&player, {0.0f, 0.0f});
    Check(!g_ignored[{&main, &gate_child}] && !g_ignored[{&falling, &gate_child}],
          "a destroyed part ends the crossing and the live pairs are restored");
    runtime_cheat_toggle(int(cheats::Toggle::PassThroughGates));
    runtime_cheats_frame();
    Check(Toggle(cheats::Toggle::PassThroughGates) == SOS_CHEAT_OFF, "the gate is Off after the destroyed part");

    // A stale or empty LazyPlayerPhysicsContactMap is not a PlayerPhysicsContactMap: it must never be dereferenced.
    runtime_cheat_toggle(int(cheats::Toggle::PassThroughGates));
    g_ignored.clear();
    alignas(8) uint8_t lazy[0x40] = {}, cached[0x40] = {};
    *reinterpret_cast<void**>(lazy + 0x18) = cached;
    *reinterpret_cast<int32_t*>(cached + 0x20) = 4;
    player.At<void*>(0x190) = lazy;
    player.At<float>(0x2c) = 1.0f;
    player.At<float>(0x50) = -1.0f;
    main.At<float>(0x40) = -1.0f;
    falling.At<float>(0x40) = -1.0f;
    const size_t moved_before = g_moved.size();
    move(&player, {0.0f, 0.0f});
    Check(g_moved.size() == moved_before + 1 && g_ignored.find({&main, &gate_child}) == g_ignored.end(),
          "an empty or stale contact map neither starts a crossing nor is dereferenced");
    runtime_cheat_toggle(int(cheats::Toggle::PassThroughGates));
    runtime_cheats_frame();
    player.At<void*>(0x190) = nullptr;
    g_ignored.clear();

    // Movement Speed and Jump Height are independent hooks and can be On across the same crossing.
    g_colliders[23] = &gate_child2;
    runtime_cheat_cycle(int(cheats::Multiplier::MovementSpeed));
    runtime_cheat_cycle(int(cheats::Multiplier::JumpHeight));
    runtime_cheat_toggle(int(cheats::Toggle::PassThroughGates));
    player.At<float>(0x50) = -1.0f;
    main.At<float>(0x40) = -1.0f;
    falling.At<float>(0x40) = -1.0f;
    blocked(hit);
    move(&player, {0.0f, 0.0f});
    Check(g_ignored[{&main, &gate_child2}], "Movement Speed and Jump Height do not take the crossing away");
    player.At<float>(0x50) = 2.0f;
    main.At<float>(0x40) = 2.0f;
    falling.At<float>(0x40) = 2.0f;
    move(&player, {0.0f, 0.0f});
    runtime_cheat_toggle(int(cheats::Toggle::PassThroughGates));
    while (runtime_cheat_multiplier_value(int(cheats::Multiplier::MovementSpeed)) != cheats::kOff) {
        runtime_cheat_cycle(int(cheats::Multiplier::MovementSpeed));
    }
    while (runtime_cheat_multiplier_value(int(cheats::Multiplier::JumpHeight)) != cheats::kOff) {
        runtime_cheat_cycle(int(cheats::Multiplier::JumpHeight));
    }
    runtime_cheats_frame();
    Check(Toggle(cheats::Toggle::PassThroughGates) == SOS_CHEAT_OFF && s.Pristine(),
          "every cheat Off restores the original bytes");
    g_children.clear();
    g_components.clear();
    g_colliders.clear();
    g_ignored.clear();
    g_body_types.clear();
}

void TestControllerOnRuntime() {
    Synthetic s;
    Install(s, &s.build);
    runtime_cheats_start_text("");
    TestControllerRows();
    Obj controller;
    controller.At<int32_t>(0x1c) = 0;
    g_pawn = nullptr;
    s.Fn<ObjectFn>(kWalletFn)(&controller);
    runtime_cheats_start_text("");
    Check(s.Pristine() && runtime_cheat_action_state(int(cheats::Action::AddBloodOrbs)) == SOS_CHEAT_OFF,
          "the controller session leaves no patch and no waiting action");
}

void TestRegisters() {
    Synthetic s;
    const SosCheatBuild regs = s.MakeBuild(kRegsFn + 0x70);
    Install(s, &regs);
    runtime_cheats_start_text("cheat_god_mode=1\n");
    Obj enemy(false);
    enemy.At<float>(0x40) = 7.0f;
    alignas(16) uint8_t out[0x90] = {};
    s.Fn<RegsFn>(kRegsFn)(&enemy, out, 2.0f);
    const auto q = [&](size_t at) { uint64_t v; std::memcpy(&v, out + at, 8); return v; };
    const auto d = [&](size_t at) { uint32_t v; std::memcpy(&v, out + at, 4); return v; };
    bool gprs = q(0) == 0x11111111 && q(8) == 0x22222222 && q(16) == 0x33333333 && q(24) == 0x44444444 && q(32) == 0x55555555 &&
                q(40) == 0x66666666 && q(48) == 0x77777777 && q(56) == 0x88888888 && q(64) == 0x99999999 && q(72) == 0xaaaaaaaa &&
                q(80) == 0xbbbbbbbb && q(88) == 0xcccccccc && q(96) == reinterpret_cast<uint64_t>(&enemy);
    Check(gprs, "the stub keeps every general register across the hook");
    Check(d(104) == 0x11111111 && d(108) == 0x22222222 && d(112) == 0x33333333, "the stub keeps xmm1, xmm7 and xmm15");
    Check(d(116) == 0x5a5a5a5a, "the stub leaves the red zone below rsp untouched");
    Check(out[0x80] == 1, "the stub keeps the flags (CF set before the hook)");
    float sum;
    std::memcpy(&sum, out + 120, 4);
    Check(sum == 9.0f, "the relocated instruction runs after the hook");
    runtime_cheats_start_text("");
    Check(s.Pristine(), "the register test leaves no patch");
}

int g_engine_calls = 0;

SOS_CHEAT_SYSV int PassThrough(SosCheatContext*, SosCheatVector*) {
    ++g_engine_calls;
    return 0;
}

// The engine alone: a stub whose handler leaves the instruction to run, so the relocated call rel32 and rip-relative
// operand execute from the stub, and an atomic install and restore.
void TestEngine() {
    Synthetic s;
    for (int site : {SOS_CHEAT_SITE_MOVEMENT, SOS_CHEAT_SITE_JUMP}) {
        s.Protect(Access::ReadWrite);
        uint8_t* stub = s.stubs + size_t(site) * SOS_CHEAT_STUB_SIZE;
        SosCheatDetour detour{};
        const size_t built = sos_cheat_stub_build(stub, SOS_CHEAT_STUB_SIZE, s.image, &s.build.sites[site], PassThrough);
        Check(built > 0 && built <= SOS_CHEAT_STUB_SIZE, "a stub fits its slot (" + std::to_string(built) + " bytes)");
        Check(sos_cheat_detour_prepare(&detour, s.image, &s.build.sites[site], stub), "the detour reaches its stub");
        Check(!sos_cheat_stub_build(stub, 64, s.image, &s.build.sites[site], PassThrough), "a slot too small is refused");
        sos_cheat_stub_build(stub, SOS_CHEAT_STUB_SIZE, s.image, &s.build.sites[site], PassThrough);
        s.Protect(Access::ReadExecute);
        Check(sos_cheat_detour_state(&detour) == 0, "the site starts original");
        Check(sos_cheat_detour_write(&detour, 0) == SOS_CHEAT_WRITE_MISMATCH, "a restore of an original site writes nothing");
        Check(sos_cheat_detour_write(&detour, 1) == SOS_CHEAT_WRITE_DONE && sos_cheat_detour_state(&detour) == 1, "install");
        Check(sos_cheat_detour_write(&detour, 1) == SOS_CHEAT_WRITE_MISMATCH, "a second install writes nothing");
        g_engine_calls = 0;
        Obj object(false);
        const SosVector2 out = s.Fn<VectorFn>(site == SOS_CHEAT_SITE_MOVEMENT ? kMovementFn : kJumpFn)(&object, {1.5f, 2.5f});
        Check(g_engine_calls == 1 && out.x == 1.5f && out.y == 2.5f,
              site == SOS_CHEAT_SITE_MOVEMENT ? "the relocated call rel32 runs from the stub" : "the relocated rip-relative compare runs from the stub");
        Check(sos_cheat_detour_write(&detour, 0) == SOS_CHEAT_WRITE_DONE && s.Pristine(), "restore is byte for byte");
    }
}

void TestRefusals() {
    {
        Synthetic s;
        s.Protect(Access::ReadWrite);
        s.image[s.build.sites[SOS_CHEAT_SITE_GOD_HP].rva] ^= 0xff;
        s.pristine.assign(s.image, s.image + kImageSize);
        Install(s, &s.build);
        runtime_cheats_start_text("cheat_god_mode=1\n");
        Check(Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_UNAVAILABLE && s.Pristine(), "one changed site byte: Unavailable, nothing written");
        runtime_cheat_toggle(int(cheats::Toggle::GodMode));
        Check(s.Pristine(), "an Unavailable cheat ignores F10");
    }
    {
        Synthetic s;
        s.Protect(Access::ReadWrite);
        s.image[kGodHp + 0x1a] = 0x90;
        s.pristine.assign(s.image, s.image + kImageSize);
        Install(s, &s.build);
        runtime_cheats_start_text("cheat_god_mode=1\n");
        Check(Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_UNAVAILABLE && s.Pristine(),
              "a changed byte of the method outside the site (fingerprint): Unavailable, nothing written");
    }
    {
        Synthetic s;
        SosCheatBuild moved = s.build;
        moved.sites[SOS_CHEAT_SITE_MAGIC].rva += 1;
        Install(s, &moved);
        runtime_cheats_start_text("cheat_infinite_magic=1\n");
        Check(Toggle(cheats::Toggle::InfiniteMagic) == SOS_CHEAT_UNAVAILABLE && s.Pristine(), "a wrong RVA: Unavailable, nothing written");
    }
    {
        Synthetic s;
        SosCheatBuild other = s.build;
        other.image_size = kImageSize + 0x10;
        Install(s, &other);
        runtime_cheats_start_text("cheat_god_mode=1\ncheat_damage_multiplier=2\n");
        Check(Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_UNAVAILABLE &&
                  MultState(cheats::Multiplier::Damage) == SOS_CHEAT_UNAVAILABLE && s.Pristine(),
              "another build's table: every cheat Unavailable, nothing written");
    }
    {
        Synthetic s;
        Install(s, nullptr);
        runtime_cheats_start_text("cheat_god_mode=1\n");
        Check(!runtime_cheats_available() && s.Pristine(), "an unknown build has no cheats and nothing is written");
    }
    {
        Synthetic s;
        SosCheatDetour detour{};
        Check(!sos_cheat_detour_prepare(&detour, s.image, &s.build.sites[SOS_CHEAT_SITE_GOD_HP], reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(s.image) + 0x7fffffff00ull)),
              "a stub out of rel32 reach is refused");
        SosCheatSite crossing = s.build.sites[SOS_CHEAT_SITE_GOD_HP];
        crossing.rva += 0xd;
        const char* why = nullptr;
        SosCheatBuild cross = s.build;
        cross.sites[SOS_CHEAT_SITE_GOD_HP] = crossing;
        Check(!sos_cheat_site_verify(s.image, kImageSize, &cross, SOS_CHEAT_SITE_GOD_HP, &why), "a site crossing a 16-byte block is refused");
    }
    {
        Synthetic s;
        s.Protect(Access::ReadWrite);
        s.image[s.build.sites[SOS_CHEAT_SITE_SUPER_ARMOR_IMPULSE].rva] ^= 0xff;
        s.pristine.assign(s.image, s.image + kImageSize);
        Install(s, &s.build);
        runtime_cheats_start_text("cheat_super_armor=1\ncheat_god_mode=1\n");
        Check(Toggle(cheats::Toggle::SuperArmor) == SOS_CHEAT_UNAVAILABLE && Toggle(cheats::Toggle::GodMode) == SOS_CHEAT_ON,
              "one bad Super Armor site leaves Super Armor Unavailable without affecting God Mode");
        Check(ChangedOnlyAt(s, {SOS_CHEAT_SITE_GOD_HP, SOS_CHEAT_SITE_GOD_GREY}),
              "failed Super Armor writes none of its four sites");
        runtime_cheats_start_text("");
    }
}

// ---- real boot images -------------------------------------------------------------------------------------------------

bool ReadImage(const fs::path& boot, std::vector<uint8_t>& image, uint64_t& size) {
    std::ifstream in(boot, std::ios::binary);
    char magic[8] = {};
    if (!in || !in.read(magic, 8) || std::memcmp(magic, "SOSBOOT1", 8) != 0) return false;
    uint64_t header[5] = {};
    in.read(reinterpret_cast<char*>(header), sizeof(header));
    size = header[0];
    const uint64_t segments = header[2], relocs = header[3], imports = header[4];
    in.seekg(48, std::ios::cur);
    uint64_t modules = 0;
    in.read(reinterpret_cast<char*>(&modules), 8);
    in.seekg(static_cast<std::streamoff>(modules * 56), std::ios::cur);
    uint64_t bindings = 0;
    in.read(reinterpret_cast<char*>(&bindings), 8);
    in.seekg(static_cast<std::streamoff>(bindings * 24 + segments * 24 + imports * 128 + relocs * 32), std::ios::cur);
    image.assign(size, 0);
    return static_cast<bool>(in.read(reinterpret_cast<char*>(image.data()), static_cast<std::streamsize>(size)));
}

void TestContract(const std::string& key, const std::string& other) {
    const SosCheatBuild* build = sos_cheat_build(key.c_str());
    const SosCheatBuild* second = sos_cheat_build(other.c_str());
    Check(build != nullptr && std::string(build->build) == key, key + ": has its own cheat table");
    if (!build || !second) return;
    for (int i = 0; i < SOS_CHEAT_SITE_COUNT; ++i) {
        const SosCheatSite& s = build->sites[i];
        Check(s.rva % 16 + s.length <= 16 && s.length >= 5 && s.executed >= 1 && s.executed <= s.length,
              key + ": site " + std::to_string(i) + " is one instruction inside one aligned 16-byte block");
        Check(s.method.begin <= s.rva && s.rva + s.length <= s.method.end && s.method.end <= build->image_size,
              key + ": site " + std::to_string(i) + " lies in its method inside the image");
        if (i != SOS_CHEAT_SITE_WALLET_TICK) {
            Check(s.rva != second->sites[i].rva, key + ": site " + std::to_string(i) + " is not the other build's offset");
        }
        Check(s.length == second->sites[i].length, key + ": site " + std::to_string(i) + " is the same instruction in both builds");
        for (int j = i + 1; j < SOS_CHEAT_SITE_COUNT; ++j) {
            const SosCheatSite& o = build->sites[j];
            Check(s.rva + s.length <= o.rva || o.rva + o.length <= s.rva,
                  key + ": sites " + std::to_string(i) + " and " + std::to_string(j) + " do not overlap");
        }
    }
    Check(build->image_size != second->image_size, key + ": the image size tells the builds apart");
    Check(sos_cheat_build("CUSA57767-9.99") == nullptr && sos_cheat_build(nullptr) == nullptr, "an unknown build has no table");
    sos_test::ReportContract(key, "cheat site table: one aligned instruction per site, distinct offsets per build");
}

void TestRealImage(const std::string& key, const fs::path& boot) {
    std::vector<uint8_t> image;
    uint64_t size = 0;
    if (!ReadImage(boot, image, size)) {
        Check(false, key + ": boot image readable");
        return;
    }
    const SosCheatBuild* build = sos_cheat_build(key.c_str());
    Check(build && size == build->image_size, key + ": the image is the size the table was made for");
    if (!build) return;
    const char* why = nullptr;
    for (int i = 0; i < SOS_CHEAT_SITE_COUNT; ++i) {
        Check(sos_cheat_site_verify(image.data(), size, build, i, &why), key + ": site " + std::to_string(i) + " verifies on the real code");
        const uint32_t at = build->sites[i].rva;
        image[at] ^= 0x01;
        Check(!sos_cheat_site_verify(image.data(), size, build, i, &why), key + ": site " + std::to_string(i) + " with one byte changed is refused");
        image[at] ^= 0x01;
        SosCheatBuild shifted = *build;
        shifted.sites[i].rva += 1;
        Check(!sos_cheat_site_verify(image.data(), size, &shifted, i, &why), key + ": site " + std::to_string(i) + " at a wrong RVA is refused");
    }
    int all[SOS_CHEAT_FN_COUNT + 1];
    for (int i = 0; i < SOS_CHEAT_FN_COUNT; ++i) all[i] = i;
    all[SOS_CHEAT_FN_COUNT] = -1;
    Check(sos_cheat_functions_verify(image.data(), size, build, all, SOS_CHEAT_FN_COUNT + 1, &why),
          key + ": every game function the handlers call is the analysed code");
    const SosCheatSite& move = build->sites[SOS_CHEAT_SITE_MOVEMENT];
    const uint8_t input_delta[] = {0xc5, 0xfb, 0x10, 0x83, 0xe0, 0x00, 0x00, 0x00, 0x48, 0x89, 0xdf, 0x31, 0xf6};
    int32_t rel = 0;
    std::memcpy(&rel, image.data() + move.rva + 1, 4);
    Check(std::memcmp(image.data() + move.rva - sizeof(input_delta), input_delta, sizeof(input_delta)) == 0 &&
              move.rva + 5 + rel == build->functions[SOS_CHEAT_FN_SLOPE_ALIGNED].begin,
          key + ": Movement Speed hooks only the input delta's slope call (gravity, knockback, root motion are added after it)");
    const SosCheatSite& jump = build->sites[SOS_CHEAT_SITE_JUMP];
    std::memcpy(&rel, image.data() + jump.rva - 4, 4);
    Check(image[jump.rva - 5] == 0xe8 && jump.rva + rel == build->functions[SOS_CHEAT_FN_JUMP_ANGLE].begin,
          key + ": Jump Height follows the jump coroutine's own angle call, which scripted launches do not use");

    const std::string other = key == "CUSA57767-1.00" ? "CUSA57767-1.01" : "CUSA57767-1.00";
    const SosCheatBuild* wrong = sos_cheat_build(other.c_str());
    if (wrong) {
        SosCheatBuild same_size = *wrong;
        same_size.image_size = size;
        bool refused = true;
        for (int i = 0; i < SOS_CHEAT_SITE_COUNT; ++i)
            refused &= !sos_cheat_site_verify(image.data(), size, &same_size, i, &why);
        Check(refused, key + ": the " + other + " sites are refused on this image");
    }

    // The whole chain on a copy of the real image: every site goes in and out byte for byte.
    const size_t stubs_at = (size + 0xfff) & ~size_t(0xfff);
    uint8_t* copy = MapCode(stubs_at + SOS_CHEAT_STUB_BYTES);
    if (!copy) {
        Check(false, key + ": memory for a copy of the image");
        return;
    }
    std::memcpy(copy, image.data(), size);
    char message[600] = "";
    runtime_cheats_install_build(copy, size, build, copy + stubs_at, SOS_CHEAT_STUB_BYTES, nullptr, message, sizeof(message));
    Check(std::string(message).find("9 of 9 ready for " + key) != std::string::npos, key + ": " + message);
    runtime_cheats_start_text("cheat_god_mode=1\ncheat_super_armor=1\ncheat_infinite_spirit=1\ncheat_infinite_magic=1\n"
                              "cheat_damage_multiplier=10\ncheat_movement_speed=2\ncheat_jump_height=6\ncheat_pass_through_gates=1\n");
    std::set<uint32_t> changed;
    for (uint64_t i = 0; i < size; ++i)
        if (copy[i] != image[i]) changed.insert(uint32_t(i));
    std::set<uint32_t> expected;
    for (int i = 0; i < SOS_CHEAT_SITE_COUNT; ++i) {
        if (i == SOS_CHEAT_SITE_WALLET_TICK) continue;
        for (uint32_t b = 0; b < build->sites[i].length; ++b)
            if (copy[build->sites[i].rva + b] != image[build->sites[i].rva + b]) expected.insert(build->sites[i].rva + b);
        Check(copy[build->sites[i].rva] == 0xe9, key + ": site " + std::to_string(i) + " jumps to its stub while On");
    }
    Check(changed == expected && !changed.empty(), key + ": turning every cheat On changes only the site bytes");
    runtime_cheats_start_text("");
    Check(std::memcmp(copy, image.data(), size) == 0, key + ": every cheat Off restores the real image byte for byte");
    UnmapCode(copy, stubs_at + SOS_CHEAT_STUB_BYTES);
}

bool SafeSandbox(const fs::path& sandbox, const fs::path& root) {
    std::error_code error;
    if (sandbox.empty() || !sandbox.is_absolute() || !fs::is_directory(sandbox, error)) return false;
    const fs::path canonical = fs::weakly_canonical(sandbox, error);
    const fs::path repo = fs::weakly_canonical(root, error);
    if (canonical.filename().string().rfind("sos_cheats_", 0) != 0) return false;
    const std::string c = canonical.generic_string(), r = repo.generic_string();
    return c.rfind(r, 0) != 0 && r.rfind(c, 0) != 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (!guest_start("Cheats")) return 1;
    const fs::path root = SOS_SOURCE_DIR;
    const fs::path sandbox = argc > 1 ? fs::path(argv[1]) : fs::path();
    if (!SafeSandbox(sandbox, root)) {
        std::printf("  [fail] the sandbox folder is missing or unsafe: '%s'\n", sandbox.string().c_str());
        return 1;
    }
    TestModel();
    TestRules();
    TestGateRules();
    TestMenu();
    TestPlacement();
    TestController();
    TestSyntheticRuntime(sandbox);
    TestOnlineLockout();
    TestGateRuntime();
    TestControllerOnRuntime();
    TestRegisters();
    TestEngine();
    TestRefusals();
    for (const char* key : {"CUSA57767-1.00", "CUSA57767-1.01"}) {
        const std::string other = std::string(key) == "CUSA57767-1.00" ? "CUSA57767-1.01" : "CUSA57767-1.00";
        TestContract(key, other);
        const sos_test::BootImage boot = sos_test::ReportImage(root, key, "cheat sites, game functions and the patch round trip");
        if (boot.found()) TestRealImage(key, boot.path);
    }
    std::printf("Cheats: %d checks, %d failures (CUSA57767 1.00 and CUSA57767 1.01)\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
