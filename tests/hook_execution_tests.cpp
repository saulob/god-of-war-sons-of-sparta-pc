// Every native hook of the port, executed on the real code of each supported build, natively on x86-64 and on the real FEXCore
// on ARM64 (tools/test_android_fex.ps1). The installers of the loader run on a copy of the boot image; the hooks are then
// found by comparing it with the original, so a new hook is covered without being listed here. Each one runs the original
// instructions and then the hooked ones from the same state: registers, flags, ymm, stack, red zone and memory must match,
// and its handler must have been called with the game's own registers.
//   HOOK|build|feature|image offset|bytes replaced|stub kind|PASS or FAIL
//   PATCH|build|feature|image offset|bytes
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "build_images.h"
#include "controller_prompts.h"
#include "guest_machine.h"
#include "guest_start.h"
#include "image_glyphs.h"
#include "pit_telemetry.h"
#include "prompt_dialog.h"
#include "runtime_cheats.h"
#include "runtime_online.h"
#include "sos_exit_game.h"
#include "sos_guest_call.h"
#include "sos_hermes_unlock.h"
#include "sos_pit_online.h"
#include "sos_pit_stats.h"
#include "sos_reveal_full_map.h"
#include "sos_reveal_map_points.h"
#include "sos_skip_dialogue.h"
#include "sos_skip_intro.h"

namespace fs = std::filesystem;
using namespace guest_machine;

extern "C" {
int runtime_online_play_enabled(void) { return 1; }
SosOnlineChallengers runtime_online_challengers(void) { return SOS_ONLINE_CHALLENGERS_NATIVE; }
void runtime_online_pit_exit(void) {}
void runtime_online_pit_entrance(void) {}
void pit_telemetry_set_build(const char*) {}
void pit_telemetry_run_begin(const PitTelemetrySnapshot*) {}
void pit_telemetry_score(int32_t, PitScoreSource, int64_t) {}
void pit_telemetry_challenge_start(int) {}
void pit_telemetry_challenge_result(int) {}
void pit_telemetry_cash_out(void) {}
void pit_telemetry_set_death_tracking(int) {}
void pit_telemetry_player_death(int, uintptr_t) {}
void pit_telemetry_player_revived(int) {}
void pit_telemetry_run_end(PitTelemetryOutcome, const PitTelemetrySnapshot*) {}
int pit_telemetry_run_open(void) { return 0; }
int dcpgpu_input_focus(void) { return 1; }
int dcpgpu_overlay_captures_input(void) { return 0; }
void runtime_log_printf(const char*, ...) {}
uintptr_t runtime_thread_stack_end(void) { return 0; }
}

#if !defined(__x86_64__)
extern "C" const char __ehdr_start, _end;
#endif

namespace {

int g_checks = 0, g_failures = 0;

bool Check(bool ok, const std::string& name) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("  [fail] %s\n", name.c_str());
    }
    return ok;
}

constexpr size_t kRegion = 0x4000, kRegions = GprCount, kArenaBytes = kRegion * kRegions, kStackBytes = 0x8000;

struct Memory {
    uint8_t arena[kArenaBytes];
    uint8_t stack[kStackBytes];
};

constexpr uint8_t kEngineHead[] = {0x48, 0x8d, 0x64, 0x24, 0x80};
constexpr uint8_t kEntryHead[] = {0x57, 0x56, 0x52, 0x51, 0x41, 0x50, 0x41, 0x51};
constexpr uint8_t kReplaceHead[] = {0x48, 0x83, 0xec, 0x08, 0x48, 0xb8};

// Engine: sos_cheat_patch.c, any instruction. Entry: at a method's first instructions, where only the arguments and the
// saved registers are live. Call: an instruction replaced by a call. Replace: the stub is the whole method.
enum class Kind { Engine, Entry, Call, Replace };
constexpr const char* kKindNames[] = {"engine", "entry", "call", "replace"};

struct Hook {
    std::string feature;
    size_t at = 0, length = 0;
    Kind kind = Kind::Engine;
    uint8_t* stub = nullptr;
    uint8_t* handler = nullptr;  // where the stub holds the address it calls
};

struct HandlerRun {
    unsigned calls = 0, wrong_arguments = 0, misaligned = 0;
} g_run;
const Registers* g_expected = nullptr;
const uint8_t* g_clobber = nullptr;

void ClobberVolatile() {
    const uint64_t none[] = {0};
    (void)sos_guest_call_ints(g_clobber, none, 1);
}

int SOS_CHEAT_SYSV EngineProbe(SosCheatContext* c, SosCheatVector* v) {
    ++g_run.calls;
    if (GUEST_STACK_MISALIGNED()) ++g_run.misaligned;
    const uint64_t got[GprCount] = {c->rax, c->rcx, c->rdx, c->rbx, sos_cheat_guest_rsp(c), c->rbp, c->rsi, c->rdi,
                                    c->r8,  c->r9,  c->r10, c->r11, c->r12,                 c->r13, c->r14, c->r15};
    if (std::memcmp(got, g_expected->gpr, sizeof(got)) || std::memcmp(v, g_expected->ymm, sizeof(g_expected->ymm)) ||
        (c->rflags & kFlags) != (g_expected->flags & kFlags)) ++g_run.wrong_arguments;
    ClobberVolatile();
    return 0;
}

uint64_t SOS_CHEAT_SYSV EntryProbe(uint64_t rdi, uint64_t rsi) {
    ++g_run.calls;
    if (GUEST_STACK_MISALIGNED()) ++g_run.misaligned;
    if (rdi != g_expected->gpr[RDI] || rsi != g_expected->gpr[RSI]) ++g_run.wrong_arguments;
    ClobberVolatile();
    return 0;
}

uint64_t SOS_CHEAT_SYSV CallProbe(uint64_t rdi) {
    ++g_run.calls;
    if (GUEST_STACK_MISALIGNED()) ++g_run.misaligned;
    if (rdi != g_expected->gpr[R14]) ++g_run.wrong_arguments;
    ClobberVolatile();
    return 0;
}

// ---- one build --------------------------------------------------------------------------------------------------------------

constexpr size_t kStubArea = RoundPage(SOS_SKIP_INTRO_STUB_BYTES + SOS_PROMPT_HOOK_STUB_BYTES + SOS_PROMPT_DIALOG_STUB_BYTES +
                                       SOS_PROMPT_MENUS * SOS_PROMPT_MENU_STUB_BYTES + SOS_EXIT_GAME_STUB_BYTES +
                                       SOS_IMAGE_GLYPHS_STUB_BYTES + SOS_CHEAT_STUB_BYTES + SOS_REVEAL_MAP_POINT_STUB_BYTES +
                                       SOS_PIT_ONLINE_STUB_BYTES + SOS_SKIP_DIALOGUE_STUB_BYTES + SOS_PIT_STATS_STUB_BYTES);

class BuildTest {
public:
    BuildTest(std::string key, std::vector<uint8_t> pristine) : key_(std::move(key)), pristine_(std::move(pristine)) {}

    using Counts = std::map<std::string, std::pair<unsigned, unsigned>>;
    const Counts& Found() const { return found_; }  // feature: hooks, patches

    void Run() {
        const size_t stubs_at = RoundPage(pristine_.size());
        const size_t code_at = stubs_at + kStubArea, machine_at = code_at + kPage, memory_at = machine_at + RoundPage(sizeof(Machine));
        size_ = memory_at + RoundPage(sizeof(Memory));
        image_ = MapMemory(size_);
        if (!Check(image_ != nullptr, key_ + ": memory for a copy of the boot image")) return;
        std::memcpy(image_, pristine_.data(), pristine_.size());
        stubs_ = image_ + stubs_at;
        machine_ = reinterpret_cast<Machine*>(image_ + machine_at);
        memory_ = reinterpret_cast<Memory*>(image_ + memory_at);
        harness_.Write(image_ + code_at, machine_);
        g_clobber = harness_.clobber;
        Install();
        Writable(image_, pristine_.size());
        for (const Hook& hook : hooks_) Execute(hook);
        CheatsOff();
        Totals();
        UnmapMemory(image_, size_);
    }

private:
    std::string Name(const Hook& hook) const {
        char text[160];
        std::snprintf(text, sizeof(text), "%s %s hook at image+0x%zx", key_.c_str(), hook.feature.c_str(), hook.at);
        return text;
    }

    // ---- the loader's installers ----

    void Install() {
        uint8_t* stub = stubs_;
        const size_t size = pristine_.size();
        const char* key = key_.c_str();
        char message[600] = "";
        const auto take = [&](size_t bytes) { return std::exchange(stub, stub + bytes); };
        const auto feature = [&](const char* name, const std::function<bool()>& install) {
            const std::vector<uint8_t> before(image_, image_ + size);
            message[0] = 0;
            const uint8_t* const area = stub;
            const bool ok = install();
            Check(ok, key_ + ": " + name + " installs: " + message);
            Attribute(name, before, area, stub);
        };
        feature("Skip Intro", [&] {
            return sos_skip_intro_apply(image_, size, key, take(SOS_SKIP_INTRO_STUB_BYTES), SOS_SKIP_INTRO_STUB_BYTES, message, sizeof(message)) != 0;
        });
        feature("Hermes Mode", [&] { return sos_hermes_unlock_apply(image_, size, key, message, sizeof(message)) != 0; });
        feature("Controller Prompts", [&] {
            return sos_prompt_hook_install(image_, size, key, take(SOS_PROMPT_HOOK_STUB_BYTES), SOS_PROMPT_HOOK_STUB_BYTES, message, sizeof(message)) != 0;
        });
        feature("Settings Dialog Glyphs", [&] {
            return sos_prompt_dialog_install(image_, size, key, take(SOS_PROMPT_DIALOG_STUB_BYTES), SOS_PROMPT_DIALOG_STUB_BYTES, message, sizeof(message)) != 0;
        });
        feature("Menu Prompt Glyphs", [&] {
            bool ok = true;
            for (int menu = 0; menu < SOS_PROMPT_MENUS; ++menu)
                ok &= sos_prompt_menu_install(image_, size, key, menu, take(SOS_PROMPT_MENU_STUB_BYTES), SOS_PROMPT_MENU_STUB_BYTES, message, sizeof(message)) != 0;
            return ok;
        });
        feature("Exit Game", [&] {
            return sos_exit_game_install(image_, size, key, take(SOS_EXIT_GAME_STUB_BYTES), SOS_EXIT_GAME_STUB_BYTES, message, sizeof(message)) != 0;
        });
        feature("Image Glyphs", [&] {
            return sos_image_glyphs_install(image_, size, key, SOS_PROMPTS_AUTOMATIC, take(SOS_IMAGE_GLYPHS_STUB_BYTES), SOS_IMAGE_GLYPHS_STUB_BYTES,
                                            message, sizeof(message)) != 0;
        });
        feature("Cheats", [&] {
            runtime_cheats_set_online(0);
            runtime_cheats_install(image_, size, key, take(SOS_CHEAT_STUB_BYTES), SOS_CHEAT_STUB_BYTES, message, sizeof(message));
            runtime_cheats_start_text("cheat_god_mode=1\ncheat_super_armor=1\ncheat_infinite_spirit=1\ncheat_infinite_magic=1\n"
                                      "cheat_damage_multiplier=10\ncheat_movement_speed=2\ncheat_jump_height=6\ncheat_pass_through_gates=1\n");
            // An item action arms the PlayerController.Update hook until the game runs it.
            runtime_cheat_action(0);
            return std::string(message).find("9 of 9 ready") != std::string::npos && runtime_cheat_action_state(0) == SOS_CHEAT_PENDING;
        });
        uint8_t* const points = take(SOS_REVEAL_MAP_POINT_STUB_BYTES);
        feature("Online Pit", [&] {
            return sos_pit_online_install(image_, size, key, take(SOS_PIT_ONLINE_STUB_BYTES), SOS_PIT_ONLINE_STUB_BYTES, message, sizeof(message)) > 0;
        });
        uint8_t* const dialogue = take(SOS_SKIP_DIALOGUE_STUB_BYTES);
        feature("Leaderboards", [&] {
            return sos_pit_stats_install(image_, size, key, take(SOS_PIT_STATS_STUB_BYTES), SOS_PIT_STATS_STUB_BYTES, message, sizeof(message)) > 0;
        });
        feature("Reveal Full Map", [&] {
            std::snprintf(message, sizeof(message), "%s", sos_reveal_full_map_apply(image_, size, key, 1));
            return std::strcmp(message, "enabled") == 0;
        });
        stub = points;
        feature("Reveal Full Map Points", [&] {
            std::snprintf(message, sizeof(message), "%s",
                          sos_reveal_map_points_install(image_, size, key, take(SOS_REVEAL_MAP_POINT_STUB_BYTES), SOS_REVEAL_MAP_POINT_STUB_BYTES));
            return std::strstr(message, "enabled") != nullptr;
        });
        stub = dialogue;
        feature("Skip Dialogue", [&] {
            const SosSkipDialogueInstall result = sos_skip_dialogue_install(image_, size, key, take(SOS_SKIP_DIALOGUE_STUB_BYTES), SOS_SKIP_DIALOGUE_STUB_BYTES, 1);
            std::snprintf(message, sizeof(message), "%s, %s", result.dialogue_status, result.scene_status);
            return result.dialogue_hooks != 0 && result.scene_hooks != 0;
        });
    }

    // The changes one installer made: a jump or call into its own stubs is a hook, anything else is a patch.
    void Attribute(const char* feature, const std::vector<uint8_t>& before, const uint8_t* stubs, const uint8_t* stubs_end) {
        const size_t size = before.size();
        unsigned found = 0;
        for (size_t at = 0; at < size;) {
            if (!std::memcmp(image_ + at, before.data() + at, std::min<size_t>(4096, size - at))) {
                at += std::min<size_t>(4096, size - at);
                continue;
            }
            while (at < size && image_[at] == before[at]) ++at;
            if (at == size) break;
            // The first byte of a hook over another jump does not change.
            const size_t first = at > 0 && image_[at] != 0xe9 && image_[at] != 0xe8 && (image_[at - 1] == 0xe9 || image_[at - 1] == 0xe8) ? at - 1 : at;
            const uint8_t* const target = image_[first] == 0xe9 || image_[first] == 0xe8 ? JumpTarget(image_ + first) : nullptr;
            if (target >= stubs && target < stubs_end) {
                at = first + AddHook(feature, first, const_cast<uint8_t*>(target));
                ++found_[feature].first;
            } else {
                size_t end = at + 1;
                for (size_t same = 0, i = at + 1; i < size && same < 8; ++i) {
                    if (image_[i] == before[i]) ++same;
                    else same = 0, end = i + 1;
                }
                std::printf("PATCH|%s|%s|0x%zx|%zu\n", key_.c_str(), feature, at, end - at);
                ++patches_;
                ++found_[feature].second;
                at = end;
            }
            ++found;
        }
        Check(found > 0, key_ + ": " + feature + " changes the game's code");
    }

    size_t AddHook(const char* feature, size_t at, uint8_t* stub) {
        Hook hook;
        hook.feature = feature;
        hook.at = at;
        hook.stub = stub;
        const bool call = image_[at] == 0xe8;
        size_t body = 0;
        if (!std::memcmp(stub, kEngineHead, sizeof(kEngineHead))) {
            hook.kind = Kind::Engine;
            for (body = 32; body < SOS_CHEAT_STUB_SIZE && (stub[body] != 0xff || stub[body + 1] != 0x15); ++body) {}
            int32_t slot;
            std::memcpy(&slot, stub + body + 2, 4);
            hook.handler = stub + body + 6 + slot;
        } else {
            hook.kind = call ? Kind::Call : !std::memcmp(stub, kEntryHead, sizeof(kEntryHead)) ? Kind::Entry : Kind::Replace;
            Check(hook.kind != Kind::Replace || !std::memcmp(stub, kReplaceHead, sizeof(kReplaceHead)), Name(hook) + ": a known stub");
            for (body = 0; body < 96 && (stub[body] != 0x48 || stub[body + 1] != 0xb8 || stub[body + 10] != 0xff || stub[body + 11] != 0xd0); ++body) {}
            hook.handler = stub + body + 2;
        }
        hook.length = 5;
        if (hook.kind == Kind::Engine || hook.kind == Kind::Entry) {
            hook.length = 0;
            for (size_t i = body; i < SOS_CHEAT_STUB_SIZE && !hook.length; ++i) {
                if (stub[i] != 0xe9) continue;
                const uint8_t* const target = JumpTarget(stub + i);
                if (target >= image_ + at + 5 && target <= image_ + at + 24) hook.length = static_cast<size_t>(target - (image_ + at));
            }
            if (!Check(hook.length != 0, Name(hook) + ": its stub returns to the game's code")) hook.length = 5;
        }
        for (const Hook& other : hooks_)
            Check(hook.at >= other.at + other.length || other.at >= hook.at + hook.length, Name(hook) + ": no byte shared with " + Name(other));
        hooks_.push_back(hook);
        return hook.length;
    }

    // ---- execution ----

    void ResetMemory() {
        for (size_t i = 0; i + 8 <= kArenaBytes; i += 8) {
            const size_t region = (i / 8 * 7 + 3) % kRegions;
            const uint64_t value = reinterpret_cast<uintptr_t>(memory_->arena + region * kRegion + kRegion / 2 + (i % 64) * 2);
            std::memcpy(memory_->arena + i, &value, 8);
        }
        const uint64_t returns = reinterpret_cast<uintptr_t>(harness_.exits[kReturned]);
        for (size_t i = 0; i < kStackBytes; i += 8) std::memcpy(memory_->stack + i, &returns, 8);
        for (size_t i = 0; i < kStackBytes / 2; i += 8) {
            const uint64_t red = Below(i);
            std::memcpy(memory_->stack + i, &red, 8);
        }
    }

    void ResetRegisters(const Hook& hook, unsigned variant) {
        Registers& in = machine_->in;
        for (unsigned i = 0; i < GprCount; ++i) in.gpr[i] = reinterpret_cast<uintptr_t>(memory_->arena + i * kRegion + kRegion / 2);
        in.gpr[RSP] = reinterpret_cast<uintptr_t>(memory_->stack + kStackBytes / 2) + (hook.kind == Kind::Call ? 0 : 8);
        in.gpr[RAX] += variant * 0x40;
        in.gpr[R10] += variant * 0x40;
        in.gpr[R11] += variant * 0x40;
        if (virtual_call_ >= 0) {
            const uint64_t returns_at_once = reinterpret_cast<uintptr_t>(harness_.returns);
            std::memcpy(reinterpret_cast<uint8_t*>(in.gpr[RAX]) + virtual_call_, &returns_at_once, 8);
        }
        in.flags = variant ? 0x202 | kFlags : 0x202;
        for (size_t i = 0; i < sizeof(in.ymm); ++i) in.ymm[i / 32][i % 32] = static_cast<uint8_t>(i * 37 + 11 + variant * 91);
    }

    struct Result {
        Registers out;
        uint64_t exit;
        Memory memory;
    };

    Result RunFrom(const Hook& hook, unsigned variant) {
        ResetMemory();
        ResetRegisters(hook, variant);
        std::memset(&machine_->out, 0, sizeof(machine_->out));
        machine_->exit = kNowhere;
        machine_->start = reinterpret_cast<uintptr_t>(image_ + hook.at);
        const uint64_t none[] = {0};
        (void)sos_guest_call_ints(harness_.enter, none, 1);
        return {machine_->out, machine_->exit, *memory_};
    }

    void SetBytes(uint8_t* at, const uint8_t* bytes, size_t length) {
        std::memcpy(at, bytes, length);
        sos_guest_code_changed(at, length);
    }

    void SetHandler(const Hook& hook, uint64_t handler) {
        std::memcpy(hook.handler, &handler, 8);
        sos_guest_code_changed(hook.handler, 8);
    }

    static void Same(std::string& wrong, bool ok, const std::string& what) {
        if (!ok) wrong += (wrong.empty() ? "" : ", ") + what;
    }

    void Execute(const Hook& hook) {
        uint8_t* const site = image_ + hook.at;
        const std::vector<uint8_t> hooked(site, site + hook.length), original(&pristine_[hook.at], &pristine_[hook.at] + hook.length);
        std::map<uint8_t*, std::vector<uint8_t>> saved;
        const auto patch = [&](uint8_t* at, const std::vector<uint8_t>& bytes) {
            saved[at].assign(at, at + bytes.size());
            SetBytes(at, bytes.data(), bytes.size());
        };
        const auto leave_at = [&](uint8_t* at, uint64_t exit) { patch(at, JumpBytes(at, harness_.exits[exit])); };
        // Where the site's own instruction goes: its callee returns at once, its branch target ends the run.
        virtual_call_ = -1;
        if (original[0] == 0xff && original[1] == 0x90) std::memcpy(&virtual_call_, &original[2], 4);
        const bool calls = original[0] == 0xe8 || virtual_call_ >= 0;
        int32_t distance = 0;
        if (original[0] == 0xe8 || original[0] == 0xe9) std::memcpy(&distance, &original[1], 4);
        const bool branches = original[0] == 0x0f && (original[1] & 0xf0) == 0x80;
        if (branches) std::memcpy(&distance, &original[2], 4);
        if (hook.kind != Kind::Replace) leave_at(site + hook.length, kContinued);
        if (original[0] == 0xe8) patch(site + 5 + distance, {0xc3});
        else if (original[0] == 0xe9) leave_at(site + 5 + distance, kBranched);
        else if (branches) leave_at(site + 6 + distance, kBranched);

        uint64_t real_handler;
        std::memcpy(&real_handler, hook.handler, 8);
        std::string wrong;
#if !defined(__x86_64__)
        Same(wrong, real_handler < reinterpret_cast<uintptr_t>(&__ehdr_start) || real_handler >= reinterpret_cast<uintptr_t>(&_end),
             "its stub calls host code without a veneer");
#endif
        static const uint64_t engine_probe = sos_guest_handler(reinterpret_cast<const void*>(EngineProbe), "hook test engine probe");
        static const uint64_t entry_probe = sos_guest_handler(reinterpret_cast<const void*>(EntryProbe), "hook test entry probe");
        static const uint64_t call_probe = sos_guest_handler(reinterpret_cast<const void*>(CallProbe), "hook test call probe");
        g_expected = &machine_->in;

        std::vector<Result> before;
        if (hook.kind != Kind::Replace) {
            SetBytes(site, original.data(), original.size());
            for (unsigned variant = 0; variant < 2; ++variant) before.push_back(RunFrom(hook, variant));
            SetBytes(site, hooked.data(), hooked.size());
            Same(wrong, before[0].exit != kNowhere && before[1].exit != kNowhere, "the original code does not finish");
        }
        SetHandler(hook, hook.kind == Kind::Engine ? engine_probe : hook.kind == Kind::Call ? call_probe : entry_probe);
        for (unsigned variant = 0; variant < 2; ++variant) {
            g_run = {};
            const Result after = RunFrom(hook, variant);
            Same(wrong, g_run.calls == 1, "its handler ran " + std::to_string(g_run.calls) + " times");
            Same(wrong, hook.kind == Kind::Replace || g_run.wrong_arguments == 0, "its handler got other registers");
            Same(wrong, g_run.misaligned == 0, "its handler got a misaligned stack");
            if (hook.kind == Kind::Replace) {
                Same(wrong, after.exit == kReturned && after.out.gpr[RSP] == machine_->in.gpr[RSP] + 8, "it does not return to the caller");
            } else {
                Compare(hook, before, after, variant, calls, wrong);
            }
        }
        SetHandler(hook, real_handler);
        // The real handlers of the launcher's hooks do nothing until they are armed, so they must leave the code's effect alone.
        if (hook.kind != Kind::Engine && hook.kind != Kind::Replace && wrong.empty()) {
            const Result after = RunFrom(hook, 0);
            Compare(hook, before, after, 0, calls, wrong);
        }
        for (const auto& [at, bytes] : saved) SetBytes(at, bytes.data(), bytes.size());
        std::printf("HOOK|%s|%s|0x%zx|%zu|%s|%s\n", key_.c_str(), hook.feature.c_str(), hook.at, hook.length,
                    kKindNames[static_cast<size_t>(hook.kind)], wrong.empty() ? "PASS" : "FAIL");
        Check(wrong.empty(), Name(hook) + ": " + wrong);
        ++executed_[hook.feature];
    }

    void Compare(const Hook& hook, const std::vector<Result>& before, const Result& after, unsigned variant, bool calls, std::string& wrong) const {
        static constexpr const char* kNames[] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
        const Result& expected = before[variant];
        const bool all = hook.kind == Kind::Engine;
        Same(wrong, after.exit == expected.exit, "it leaves by another path");
        for (unsigned i = 0; i < GprCount; ++i) {
            const bool scratch = i == RAX || i == R10 || i == R11;
            // At a method's entry these hold nothing, unless the replaced instructions themselves write them.
            if (!all && hook.kind == Kind::Entry && scratch && before[0].out.gpr[i] != before[1].out.gpr[i]) continue;
            if (hook.kind == Kind::Call && i >= R8 && i <= R11) continue;
            Same(wrong, after.out.gpr[i] == expected.out.gpr[i], std::string(kNames[i]) + " differs");
        }
        const bool flags_written = ((before[0].out.flags ^ before[1].out.flags) & kFlags) == 0;
        if (all || flags_written) Same(wrong, ((after.out.flags ^ expected.out.flags) & kFlags) == 0, "the flags differ");
        if (all) Same(wrong, !std::memcmp(after.out.ymm, expected.out.ymm, sizeof(expected.out.ymm)), "ymm differs");
        Same(wrong, !std::memcmp(after.memory.arena, expected.memory.arena, kArenaBytes), "the game's memory differs");
        Same(wrong, SameStack(after, before, variant, all && !calls ? 128 : 0), all ? "the stack or the red zone differs" : "the stack differs");
    }

    // The caller's frame and `red_zone` bytes under it, and below them what the original code stored (not a `push rax` that
    // only aligns the stack: it differs between the two original runs).
    bool SameStack(const Result& after, const std::vector<Result>& before, unsigned variant, size_t red_zone) const {
        const Result &expected = before[variant], &other = before[1 - variant];
        const uintptr_t base = reinterpret_cast<uintptr_t>(memory_->stack);
        const size_t entered = machine_->in.gpr[RSP] - base, left = expected.out.gpr[RSP] - base;
        if (left < 256 || left > kStackBytes) return false;
        const uint8_t *a = after.memory.stack, *e = expected.memory.stack;
        if (std::memcmp(a + entered - red_zone, e + entered - red_zone, kStackBytes - entered + red_zone)) return false;
        for (size_t i = left; i < entered; i += 8) {
            const uint64_t untouched = Below(i);
            if (std::memcmp(e + i, &untouched, 8) && !std::memcmp(e + i, other.memory.stack + i, 8) && std::memcmp(a + i, e + i, 8)) return false;
        }
        return true;
    }

    static constexpr uint64_t Below(size_t offset) { return 0x5ed2000000000000 + offset; }

    void CheatsOff() {
        runtime_cheats_start_text("");
        // The item action the game never ran expires and takes its hook away.
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        runtime_cheats_frame();
        Check(runtime_cheat_action_state(0) == SOS_CHEAT_OFF, key_ + ": an expired item action leaves its hook");
        for (const Hook& hook : hooks_)
            if (hook.feature == "Cheats")
                Check(!std::memcmp(image_ + hook.at, &pristine_[hook.at], hook.length), Name(hook) + ": turning the cheats Off restores the game's bytes");
            else
                Check(image_[hook.at] == 0xe9 || image_[hook.at] == 0xe8, Name(hook) + ": it stays when the cheats are turned Off");
    }

    void Totals() const {
        std::printf("%s: %zu hooks executed, %u patches found\n", key_.c_str(), hooks_.size(), patches_);
        for (const auto& [feature, count] : executed_) std::printf("  %s: %u hooks\n", feature.c_str(), count);
    }

    std::string key_;
    std::vector<uint8_t> pristine_;
    uint8_t* image_ = nullptr;
    uint8_t* stubs_ = nullptr;
    Harness harness_;
    int32_t virtual_call_ = -1;  // where the site's `call [rax + disp32]` finds its callee
    size_t size_ = 0;
    Machine* machine_ = nullptr;
    Memory* memory_ = nullptr;
    std::vector<Hook> hooks_;
    std::map<std::string, unsigned> executed_;
    unsigned patches_ = 0;
    Counts found_;
};

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (!guest_start("Hook execution")) return 1;
    if (!sos_guest_avx()) {
        std::printf("Hook execution: NOT RUN, no AVX\n");
        return 1;
    }
    std::map<std::string, BuildTest::Counts> found;
    for (const auto& build : sos_game_builds) {
        const std::string key = std::string(build.title_id) + "-" + build.version;
        const sos_test::BootImage boot = sos_test::ReportImage(SOS_SOURCE_DIR, key, "the execution of every native hook");
        if (!boot.found()) continue;
        std::vector<uint8_t> image;
        if (Check(ReadImage(boot.path, image), key + ": boot image readable")) {
            BuildTest test(key, std::move(image));
            test.Run();
            found[key] = test.Found();
        }
    }
    for (const auto& [key, counts] : found)
        for (const auto& [feature, count] : counts) {
            const auto& other = found.begin()->second;
            const auto same = other.find(feature);
            Check(same != other.end() && same->second == count, key + ": " + feature + " has the hooks and patches of " + found.begin()->first);
        }
    std::printf("Hook execution: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures != 0;
}
