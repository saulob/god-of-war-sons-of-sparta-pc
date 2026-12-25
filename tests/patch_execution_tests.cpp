// The patches of the port that change the game's own instructions, executed on the real code of each supported build, natively
// on x86-64 and on the real FEXCore on ARM64 (tools/test_android_fex.ps1): The Pit and Hermes early unlock, Skip Intro and the
// title screen, the controller prompts, Reveal Full Map and True Ultrawide. Each case writes a settings file, reads it with the
// loader's own readers, applies the patches in the loader's order and then runs the game's instructions: what they call, with
// which arguments, where they go next and what they store. The cases change one copy of the image in place, so a translation
// the guest CPU kept from the previous case would be seen.
//   PATCHED|build|feature|checks|PASS or FAIL
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "build_images.h"
#include "controller_prompts.h"
#include "game_profile.h"
#include "guest_machine.h"
#include "guest_start.h"
#include "sos_hermes_unlock.h"
#include "sos_pit_unlock.h"
#include "sos_resolution.h"
#include "sos_reveal_full_map.h"
#include "sos_skip_intro.h"
#include "trg/settings.h"

namespace fs = std::filesystem;
using namespace guest_machine;

#if !defined(__x86_64__)
extern "C" const char __ehdr_start, _end;
#endif

namespace {

int g_checks = 0, g_failures = 0;
std::map<std::string, std::pair<int, int>> g_features;
std::string g_feature, g_case;

void Check(bool ok, const std::string& name) {
    ++g_checks;
    ++g_features[g_feature].first;
    if (ok) return;
    ++g_failures;
    ++g_features[g_feature].second;
    std::printf("  [fail] %s, %s: %s\n", g_case.c_str(), g_feature.c_str(), name.c_str());
}

struct Call {
    uint64_t rdi, rsi, rdx;
};
std::vector<Call> g_calls;
uint64_t g_returns = 0;
bool g_misaligned = false;
int g_title_ready = 0;

uint64_t SOS_GUEST_SYSV_ABI Record(uint64_t rdi, uint64_t rsi, uint64_t rdx) {
    g_calls.push_back({rdi, rsi, rdx});
    g_misaligned |= GUEST_STACK_MISALIGNED();
    return g_returns;
}

constexpr size_t kObjects = 8, kObjectBytes = 0x400, kStackBytes = 0x8000;
struct Memory {
    uint8_t objects[kObjects][kObjectBytes];
    uint8_t stack[kStackBytes];
};

struct Options {
    int prompts = SOS_PROMPTS_PLAYSTATION;
    bool skip = false, hermes = false, pit = false, reveal = false;
    SosRenderTarget target = {1920, 1080, 0, 1920, 1080};
};

void WriteFile(const fs::path& file, const std::string& text) { std::ofstream(file, std::ios::binary) << text; }

fs::path MakeGameFolder(const fs::path& folder) {
    const fs::path media = folder / "Media";
    fs::create_directories(media / "StreamingAssets" / "Scenes");
    char missing[64];
    for (int i = 0; i < 200 && !sos_pit_unlock_content(folder.string().c_str(), missing, sizeof(missing)); ++i) WriteFile(media / missing, "x");
    return folder;
}

class BuildTest {
public:
    BuildTest(const sos::GameBuild& build, std::vector<uint8_t> pristine, const fs::path& folder)
        : build_(build), key_(std::string(build.title_id) + "-" + build.version), pristine_(std::move(pristine)), settings_(folder / (key_ + ".ini")),
          game_(MakeGameFolder(folder / key_).string()) {}

    void Run() {
        const size_t stubs_at = RoundPage(pristine_.size()), code_at = stubs_at + kPage, machine_at = code_at + kPage;
        const size_t memory_at = machine_at + RoundPage(sizeof(Machine)), size = memory_at + RoundPage(sizeof(Memory));
        image_ = MapMemory(size);
        g_feature = "Setup";
        g_case = key_;
        Check(image_ != nullptr, "memory for a copy of the boot image");
        if (!image_) return;
        std::memcpy(image_, pristine_.data(), pristine_.size());
        stubs_ = image_ + stubs_at;
        machine_ = reinterpret_cast<Machine*>(image_ + machine_at);
        memory_ = reinterpret_cast<Memory*>(image_ + memory_at);
        harness_.Write(image_ + code_at, machine_);
        record_ = sos_guest_handler(reinterpret_cast<const void*>(Record), "patch test probe");
        Check(record_ != 0, "the guest CPU can call the probe");
        FindRevealSites();

        const std::string all = "skip_intro = 1\nunlock_hermes_mode = 1\nunlock_the_pit = 1\nreveal_full_map = 1\n";
        const std::string wide = "render_resolution = " + std::string(sos_resolutions[SOS_RESOLUTION_COUNT - 1].key) +
                                 "\naspect_ratio = " + sos_aspect_ratios[SOS_ASPECT_COUNT - 1].key + "\n";
        Case("everything off", "controller_prompts = playstation\n");
        Case("defaults", "");
        Case("Skip Intro", "skip_intro = 1\ncontroller_prompts = playstation\n");
        Case("Hermes Mode", "unlock_hermes_mode = 1\ncontroller_prompts = playstation\n");
        Case("The Pit", "unlock_the_pit = 1\ncontroller_prompts = playstation\n");
        Case("Reveal Full Map", "reveal_full_map = 1\ncontroller_prompts = playstation\n");
        Case("Xbox prompts", "controller_prompts = xbox\n");
        Case("everything off again", "controller_prompts = playstation\n");
        for (const SosResolution& resolution : sos_resolutions)
            for (const SosAspectRatio& aspect : sos_aspect_ratios)
                Case("render target " + std::string(resolution.key) + " " + aspect.key, "controller_prompts = playstation\nrender_resolution = " +
                         std::string(resolution.key) + "\naspect_ratio = " + aspect.key + "\n");
        for (const char* style : {"automatic", "playstation", "xbox"})
            Case(std::string("everything on, ") + style + " prompts", all + wide + "controller_prompts = " + style + "\n");
        Case("everything off at the end", "controller_prompts = playstation\n");
        g_feature = "Setup";
        Check(std::memcmp(image_, pristine_.data(), pristine_.size()) == 0, "every option off leaves the game's own code");
        Refusals();
        UnmapMemory(image_, size);
    }

private:
    // ---- settings and patches, as the loader ----

    void Case(const std::string& name, const std::string& settings) {
        g_case = key_ + " " + name;
        g_feature = "Setup";
        WriteFile(settings_, settings);
        const std::string file = settings_.string();
        Options o;
        o.target = sos_render_target_from_settings(file.c_str(), !build_.resolution_sites.empty(), nullptr, nullptr);
        o.prompts = sos_controller_prompts_from_file(file.c_str());
        o.skip = sos_skip_intro_from_file(file.c_str()) != 0;
        o.hermes = sos_hermes_unlock_from_file(file.c_str()) != 0;
        o.pit = sos_pit_unlock_from_file(file.c_str()) != 0;
        o.reveal = trg::TextFileSettings(file).Get("reveal_full_map", "0") == "1";
        Apply(o, game_.c_str());
        Behaviour(o);
    }

    template <typename Visit>
    void ChangedBlocks(Visit visit) {
        constexpr size_t kBlock = 4096;
        for (size_t at = 0; at < pristine_.size(); at += kBlock) {
            const size_t length = std::min(kBlock, pristine_.size() - at);
            if (std::memcmp(image_ + at, &pristine_[at], length)) visit(at, length);
        }
    }

    void Apply(const Options& o, const char* game) {
        ChangedBlocks([&](size_t at, size_t length) {
            std::memcpy(image_ + at, &pristine_[at], length);
            sos_guest_code_changed(image_ + at, length);
        });
        std::memset(stubs_, 0, kPage);
        const size_t size = pristine_.size();
        const char* key = key_.c_str();
        char message[400] = "";
        const auto applied = [&](bool ok, const char* what) { Check(ok, std::string(what) + " applies: " + message); };
        if (!sos_render_target_is_native(&o.target))
            applied(sos_apply_render_target(image_, size, build_.resolution_sites.data(), build_.resolution_sites.size(), &o.target, message, sizeof(message)) == 1, "the render target");
        if (o.prompts == SOS_PROMPTS_XBOX)
            applied(sos_controller_prompts_apply(image_, size, key, o.prompts, message, sizeof(message)) == o.prompts, "Xbox prompts");
        if (o.skip) applied(sos_skip_intro_apply(image_, size, key, stubs_, SOS_SKIP_INTRO_STUB_BYTES, message, sizeof(message)) == 1, "Skip Intro");
        if (o.hermes) applied(sos_hermes_unlock_apply(image_, size, key, message, sizeof(message)) == 1, "Hermes Mode");
        if (o.pit) applied(sos_pit_unlock_apply(image_, size, key, game, message, sizeof(message)) == 1, "The Pit");
        sos_prompt_hook_arm(o.prompts, key);
        if (o.prompts == SOS_PROMPTS_AUTOMATIC)
            applied(sos_prompt_hook_install(image_, size, key, stubs_ + SOS_SKIP_INTRO_STUB_BYTES, SOS_PROMPT_HOOK_STUB_BYTES, message, sizeof(message)) == 1, "Automatic prompts");
        const char* reveal = sos_reveal_full_map_apply(image_, size, key, o.reveal);
        std::snprintf(message, sizeof(message), "%s", reveal);
        applied(std::string(reveal) == (o.reveal ? "enabled" : "off"), "Reveal Full Map");
        sos_guest_code_changed(stubs_, kPage);
        ChangedBlocks([&](size_t at, size_t length) { sos_guest_code_changed(image_ + at, length); });
        Writable(image_, size);
    }

    void Behaviour(const Options& o) {
        const auto feature = [&](const char* name, auto test) {
            g_feature = name;
            g_misaligned = false;
            test();
            Check(!g_misaligned, "every call finds an aligned stack");
        };
        feature("The Pit", [&] { Pit(o.pit); });
        feature("Hermes Mode", [&] { Hermes(o.hermes); });
        feature("Title screen", [&] { Title(o.skip); });
        feature("Skip Intro", [&] { Startup(o.skip); });
        feature("Controller prompts", [&] { Prompts(o.prompts); });
        feature("Reveal Full Map", [&] { Reveal(o.reveal); });
        feature("True Ultrawide", [&] { RenderTarget(o.target); });
    }

    // ---- running the game's instructions ----

    uint8_t* Object(size_t index) { return memory_->objects[index]; }
    static uint64_t Address(const void* p) { return reinterpret_cast<uintptr_t>(p); }
    template <typename T>
    static void Put(uint8_t* object, size_t offset, T value) {
        std::memcpy(object + offset, &value, sizeof(value));
    }
    template <typename T>
    static T Get(const uint8_t* object, size_t offset) {
        T value;
        std::memcpy(&value, object + offset, sizeof(value));
        return value;
    }

    void Clear() {
        std::memset(memory_, 0, sizeof(*memory_));
        for (uint64_t& value : machine_->in.gpr) value = Address(Object(kObjects - 1));
        machine_->in.gpr[RSP] = Address(memory_->stack + kStackBytes / 2);
        machine_->in.gpr[RBP] = machine_->in.gpr[RSP] + 0x400;
        machine_->in.flags = 0x202;
        for (size_t i = 0; i < sizeof(machine_->in.ymm); ++i) machine_->in.ymm[i / 32][i % 32] = static_cast<uint8_t>(i * 37 + 11);
    }

    uint64_t& In(unsigned reg) { return machine_->in.gpr[reg]; }
    uint64_t Out(unsigned reg) const { return machine_->out.gpr[reg]; }

    struct Stop {
        size_t at;
        Exit exit;
    };

    // Runs the image from `start` until one of `stops`; the methods at `probes` only record their call.
    Exit Execute(size_t start, const std::vector<Stop>& stops, const std::vector<size_t>& probes = {}) {
        std::vector<std::pair<uint8_t*, std::vector<uint8_t>>> saved;
        const auto put = [&](uint8_t* at, const std::vector<uint8_t>& bytes) {
            saved.emplace_back(at, std::vector<uint8_t>(at, at + bytes.size()));
            std::memcpy(at, bytes.data(), bytes.size());
            sos_guest_code_changed(at, bytes.size());
        };
        for (const size_t probe : probes) put(image_ + probe, ProbeBytes());
        for (const Stop& stop : stops) put(image_ + stop.at, JumpBytes(image_ + stop.at, harness_.exits[stop.exit]));
        g_calls.clear();
        std::memset(&machine_->out, 0, sizeof(machine_->out));
        machine_->exit = kNowhere;
        machine_->start = Address(image_ + start);
        const uint64_t none[] = {0};
        (void)sos_guest_call_ints(harness_.enter, none, 1);
        while (!saved.empty()) {
            const auto& [at, bytes] = saved.back();
            std::memcpy(at, bytes.data(), bytes.size());
            sos_guest_code_changed(at, bytes.size());
            saved.pop_back();
        }
        return static_cast<Exit>(machine_->exit);
    }

    // mov rax,probe ; jmp rax
    std::vector<uint8_t> ProbeBytes() const {
        std::vector<uint8_t> bytes = {0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe0};
        std::memcpy(&bytes[2], &record_, sizeof(record_));
        return bytes;
    }

    bool Kept(std::initializer_list<unsigned> registers) const {
        bool same = true;
        for (const unsigned reg : registers) same &= Out(reg) == machine_->in.gpr[reg];
        return same;
    }

    size_t Relative32(size_t at) const { return static_cast<size_t>(static_cast<int64_t>(at) + 4 + Get<int32_t>(image_, at)); }
    size_t Relative8(size_t at) const { return static_cast<size_t>(static_cast<int64_t>(at) + 1 + static_cast<int8_t>(image_[at])); }

    // ---- The Pit and Hermes Mode ----

    void Pit(bool unlocked) {
        const SosPitUnlockSite& site = *sos_pit_unlock_site(key_.c_str());
        const SosPitUnlockPattern& pattern = *sos_pit_unlock_pattern();
        const size_t start = site.gate - static_cast<size_t>(pattern.jump), end = start + static_cast<size_t>(pattern.length);
        const size_t locked = Relative32(end - 4);
        for (unsigned flags = 0; flags < 8; ++flags) {
            const bool pit = flags & 1, hermes = flags & 2, no_event = flags & 4;
            Clear();
            uint8_t *profile = Object(0), *menu = Object(1), *pit_event = Object(2), *hermes_event = Object(3);
            Put<uint8_t>(profile, 0x1e, pit);
            Put<uint8_t>(profile, 0x41, hermes);
            Put<uint64_t>(menu, 0xe0, no_event ? 0 : Address(pit_event));
            Put<uint64_t>(menu, 0xe8, Address(hermes_event));
            In(RDI) = Address(profile);
            In(RBX) = Address(menu);
            const Exit exit = Execute(start, {{end, kContinued}, {locked, kBranched}}, {site.invoke});
            std::vector<uint64_t> expected;
            if ((pit || unlocked) && !no_event) expected.push_back(Address(pit_event));
            if (hermes) expected.push_back(Address(hermes_event));
            const std::string what = std::string("profile with The Pit ") + (pit ? "open" : "locked") + " and Hermes " + (hermes ? "open" : "locked");
            bool same = g_calls.size() == expected.size();
            for (size_t i = 0; same && i < expected.size(); ++i) same = g_calls[i].rdi == expected[i] && (g_calls[i].rsi & 0xffffffff) == 0;
            Check(same, what + ": the title menu raises the events of the buttons it shows");
            Check(exit == (pit && hermes ? kContinued : kBranched), what + ": the cheat code input ends only when the profile has both");
            Check(Get<uint8_t>(profile, 0x1e) == pit && Get<uint8_t>(profile, 0x41) == hermes, what + ": the profile is not written");
            Check(Kept({RBX, RBP, RSP, R12, R13}), what + ": the caller's registers stay");
        }
    }

    void Hermes(bool unlocked) {
        const SosHermesUnlockSite& site = *sos_hermes_unlock_site(key_.c_str());
        for (unsigned flags = 0; flags < 4; ++flags) {
            Clear();
            uint8_t* profile = Object(0);
            Put<uint8_t>(profile, 0x40, flags & 1);
            Put<uint8_t>(profile, 0x41, flags >> 1);
            In(RDI) = Address(profile);
            const Exit exit = Execute(site.gate - 10, {{site.gate + 6, kContinued}, {site.hide, kBranched}});
            Check(exit == (flags || unlocked ? kContinued : kBranched), "the button of a profile with flags " + std::to_string(flags) + (flags || unlocked ? " shows" : " is hidden"));
            Check(Kept({RDI, RBX, RBP, RSP, R12, R13, R14, R15}), "the registers stay");
        }
    }

    // ---- title screen ----

    void Title(bool skip) {
        const SosSkipIntroSite& site = *sos_skip_intro_site(key_.c_str());
        const size_t start = site.title_check - 8, next = site.title_check + 11, stays = Relative32(site.title_check + 7);
        uint8_t *state = Object(0), *menu = Object(1);
        bool sound = true;
        const auto tick = [&] {
            In(R14) = Address(state);
            const Exit exit = Execute(start, {{next, kContinued}, {stays, kBranched}}, {site.base_tick});
            sound &= g_calls.size() == 1 && g_calls[0].rdi == Address(state) && Kept({RBX, RBP, RSP, R12, R13, R14, R15});
            return exit;
        };
        const auto begin = [&] {
            Clear();
            Put<uint64_t>(state, 0x48, Address(menu));
            sos_skip_intro_arm();
        };
        const auto waits = [&](int ticks) {
            bool waited = true;
            for (int i = 0; i < ticks; ++i) waited &= tick() == kBranched && Get<uint8_t>(state, 0x6c) == 0;
            return waited;
        };

        begin();
        Put<uint8_t>(state, 0x6c, 1);
        Check(tick() == kContinued, "the switch the game itself queued goes to PRESS ANY BUTTON");
        begin();
        g_title_ready = 0;
        Check(waits(SOS_SKIP_INTRO_MIN_TICKS - 1), "the title intro runs its first ticks");
        if (skip) {
            Check(tick() == kContinued && Get<uint8_t>(state, 0x6c) == 1, "the intro is skipped through the game's own switch flag");
            Check(g_title_ready == 1, "the title is reported ready once");
            Put<uint8_t>(state, 0x6c, 0);
            Check(waits(4) && g_title_ready == 1, "the skip happens once per launch");
            begin();
            Put<int32_t>(menu, 0x88, 2);
            Check(waits(6), "a closed main menu is waited for");
            Put<int32_t>(menu, 0x88, 1);
            Put<uint8_t>(menu, 0x130, 1);
            Check(waits(2), "the load button's processing is waited for");
            Put<uint8_t>(menu, 0x130, 0);
            Check(tick() == kContinued, "the intro is skipped as soon as the menu is ready");
            begin();
            Put<uint64_t>(state, 0x48, 0);
            Check(waits(5), "a state without a menu is left alone");
        } else {
            Check(waits(8) && g_title_ready == 0, "the title intro keeps its own length");
        }
        Check(sound, "the state's own tick runs once each time and its registers stay");
    }

    // ---- startup ----

    void Startup(bool skip) {
        const SosSkipIntroSite& site = *sos_skip_intro_site(key_.c_str());
        const size_t c = site.coroutine;
        uint8_t *coroutine = Object(0), *splash = Object(1), *save = Object(2), *data = Object(3);
        const auto step = [&](size_t start, size_t own, const char* what) {
            Clear();
            In(R12) = Address(coroutine);
            In(R13) = Address(splash);
            const Exit exit = Execute(c + start, {{c + own, kContinued}, {c + 0x1046, kBranched}});
            Check(exit == (skip ? kBranched : kContinued) && Get<int32_t>(coroutine, 0x10) == -1 && Kept({R12, R13, RBP, RSP}), what);
        };
        step(0x19d, 0x1af, skip ? "the splash screen goes straight to its ending" : "the splash screen starts its presentation");
        step(0x555, 0x80e, skip ? "a resumed splash screen waits in its ending" : "a resumed splash screen returns to its video");

        const size_t check = c + 0x10aa, ready = c + 0x10b5, absent = Relative8Of(pristine_, check + 4);
        for (unsigned stage = 0; stage < 6; ++stage) {
            Clear();
            Put<uint8_t>(save, 0x11, stage >= 2);
            Put<uint64_t>(save, 0x20, stage >= 3 ? Address(data) : 0);
            Put<uint8_t>(data, 0x1c, stage >= 4);
            Put<uint8_t>(splash, 0xa2, stage == 5);
            In(RAX) = stage ? Address(save) : 0;
            In(R13) = Address(splash);
            std::vector<Stop> stops = {{ready, kContinued}};
            if (skip) stops.insert(stops.end(), {{c + 0xa0e, kBranched}, {c + 0x9b2, kReturned}});
            else stops.push_back({absent, kBranched});
            const Exit expected = skip ? (stage < 4 ? kReturned : stage == 4 ? kBranched : kContinued) : stage < 2 ? kBranched : kContinued;
            Check(Execute(check, stops) == expected && Kept({RAX, R12, R13, RBP, RSP}),
                  "the ending with the save system at stage " + std::to_string(stage) + (skip ? " waits for what it needs" : " keeps the game's own check"));
        }

        std::map<uint32_t, int> found;
        const std::pair<size_t, size_t> ranges[] = {{site.init_save_system, 0x400}, {site.load_save_task, 0x3430}, {site.check_file_exist, 0x3610}};
        for (const auto& [from, length] : ranges) {
            for (size_t at = from; at + 12 <= from + length; ++at) {
                const uint8_t* code = &pristine_[at];
                if (code[0] != 0xbf || code[5] != 0x31 || code[6] != 0xf6 || code[7] != 0xe8) continue;
                const size_t delay = static_cast<size_t>(static_cast<int64_t>(at) + 12 + Get<int32_t>(code, 8));
                const uint32_t wait = Get<uint32_t>(code, 1);
                if ((delay != site.task_delay && delay != site.task_delay_other) || (wait != 100 && wait != 500 && wait != 10000)) continue;
                ++found[wait];
                Clear();
                const Exit exit = Execute(at, {{at + 12, kContinued}}, {delay});
                const uint32_t expected = skip && wait != 500 ? 1 : wait;
                Check(exit == kContinued && g_calls.size() == 1 && (g_calls[0].rdi & 0xffffffff) == expected && (g_calls[0].rsi & 0xffffffff) == 0,
                      "the save code's wait of " + std::to_string(wait) + " ms lasts " + std::to_string(expected) + " ms");
            }
        }
        Check(found[10000] == 1 && found[100] == 37 && found[500] == 2, "every wait of the save code was run");
    }

    // ---- controller prompts ----

    void Prompts(int style) {
        constexpr int32_t kXboxSeries = 2, kPs4 = 3, kGamepad = 2;
        uint8_t* overseer = Object(0);
        const auto reset = [&] {
            Clear();
            for (unsigned reg = 0; reg < GprCount; ++reg)
                if (reg != RSP && reg != RBP) In(reg) = Address(overseer);
            Put<int32_t>(overseer, 0x30, kGamepad);
            Put<int32_t>(overseer, 0x34, kPs4);
        };
        size_t count = 0;
        const SosPromptSite* sites = sos_controller_prompts_sites(key_.c_str(), &count);
        for (size_t i = 0; i < count; ++i) {
            const SosPromptSite& site = sites[i];
            reset();
            const std::string name = "site " + std::to_string(i + 1);
            if (site.immediate) {
                In(R9) = Address(overseer + 0x34);
                const Exit exit = Execute(site.offset - 3, {{site.offset + 4, kContinued}});
                Check(exit == kContinued && Get<int32_t>(overseer, 0x34) == (style == SOS_PROMPTS_XBOX ? kXboxSeries : site.original[0]),
                      name + " stores the controller type of the style");
            } else {
                const unsigned reg = site.xbox[2] - 0x58;
                const Exit exit = Execute(site.offset, {{site.offset + site.length, kContinued}});
                bool others = true;
                for (unsigned other = 0; other < GprCount; ++other) others &= other == reg || Out(other) == In(other);
                Check(exit == kContinued && others && Out(reg) == static_cast<uint64_t>(style == SOS_PROMPTS_XBOX ? kXboxSeries : kPs4),
                      name + " reads the controller type of the style");
            }
        }
        Check(count == 14, "every site was run");

        const SosPromptHook& hook = *sos_controller_prompts_hook(key_.c_str());
        int32_t used = kPs4;
        const auto resolve = [&](int pad, int32_t device) {
            reset();
            Put<int32_t>(overseer, 0x30, device);
            Put<int32_t>(overseer, 0x34, used);
            sos_pad_kind_publish(pad);
            const Exit exit = Execute(hook.method, {{hook.method + SOS_PROMPT_HOOK_STOLEN, kContinued}});
            used = Get<int32_t>(overseer, 0x34);
            bool kept = exit == kContinued && Out(RSP) == In(RSP) - 16 && Out(RBP) == In(RSP) - 8;
            for (const unsigned reg : {RDI, RSI, RDX, RCX, RBX, R8, R9, R12, R13, R14, R15}) kept &= Out(reg) == In(reg);
            Check(kept, "the hooked method starts with the game's registers and frame");
            return used;
        };
        const int32_t xbox = style == SOS_PROMPTS_AUTOMATIC ? kXboxSeries : kPs4;
        Check(resolve(SOS_PAD_XBOX, kGamepad) == xbox && resolve(SOS_PAD_XBOX, kGamepad) == xbox, "an Xbox controller picks its icons only with Automatic");
        Check(resolve(SOS_PAD_PLAYSTATION5, kGamepad) == kPs4, "a DualSense gets the game's own icons back");
        Check(resolve(SOS_PAD_XBOX, kGamepad) == xbox && resolve(SOS_PAD_XBOX, 1) == kPs4, "a keyboard keeps the game's own value");
        for (const int pad : {SOS_PAD_PLAYSTATION4, SOS_PAD_OTHER, SOS_PAD_NONE}) Check(resolve(pad, kGamepad) == kPs4, "pad kind " + std::to_string(pad) + " keeps the game's own icons");
    }

    // ---- Reveal Full Map ----

    void FindRevealSites() {
        g_feature = "Reveal Full Map";
        Apply({.reveal = true}, game_.c_str());
        size_t previous = 0;
        ChangedBlocks([&](size_t block, size_t length) {
            for (size_t at = block; at < block + length; ++at) {
                if (image_[at] == pristine_[at] || (reveal_found_ && at < previous + 8)) continue;
                previous = at;
                if (reveal_found_ < 3) reveal_[reveal_found_] = pristine_[at - 1] == 0xe9 ? at - 1 : at;
                ++reveal_found_;
            }
        });
        Check(reveal_found_ == 3, "three places change");
        if (reveal_found_ == 3) valid_tile_ = Relative32(reveal_[2] + 1);
        Apply({}, game_.c_str());
    }

    void Reveal(bool on) {
        if (reveal_found_ != 3) return;
        const auto [cover, altar, marker] = reveal_;
        Clear();
        Put<uint64_t>(Object(0), 0x58, Address(Object(1)));
        In(R14) = Address(Object(0));
        Check(Execute(cover, {{cover + 4, kContinued}}) == kContinued && Out(RDX) == (on ? 0 : Address(Object(1))) && Kept({RDI, RSI, RBX, R12, R13, R14, R15, RSP}),
              on ? "the map draws its tiles without the cover" : "the map draws the cover tile of unexplored places");

        const size_t shown = Relative8(altar + 12), discovered = Relative32Of(pristine_, altar + 1);
        for (const bool visited : {false, true}) {
            Clear();
            In(RDI) = Address(Object(0));
            g_returns = visited;
            const Exit exit = Execute(altar, {{altar + 13, kContinued}, {shown, kBranched}}, {discovered});
            g_returns = 0;
            Check(exit == (on || visited ? kBranched : kContinued) && (on ? g_calls.empty() : g_calls.size() == 1 && g_calls[0].rdi == Address(Object(0))) && Kept({RBX, R12, R13, R14, R15, RBP, RSP}),
                  std::string("an altar that was ") + (visited ? "" : "not ") + "found is " + (on || visited ? "listed" : "left out"));
        }

        Clear();
        for (const unsigned reg : {RDI, RSI, RDX}) In(reg) = Address(Object(reg % 3));
        const Exit exit = Execute(marker, {{valid_tile_, kContinued}, {Relative32Of(pristine_, marker + 1), kBranched}});
        Check(exit == (on ? kContinued : kBranched) && Kept({RDI, RSI, RDX, RSP, RBP, RBX, R12, R13, R14, R15}),
              on ? "a travel marker only needs a tile that exists" : "a travel marker needs its tile discovered");
    }

    // ---- True Ultrawide ----

    void RenderTarget(const SosRenderTarget& target) {
        const uint64_t width = static_cast<uint64_t>(target.width), height = static_cast<uint64_t>(target.height);
        unsigned requests = 0;
        for (const SosResolutionSite& site : build_.resolution_sites) {
            Clear();
            const size_t end = site.offset + site.length;
            if (site.kind == SOS_SITE_WIDTH) {
                Check(Get<uint32_t>(image_, site.offset) == width && Get<uint32_t>(image_, site.offset + 4) == width, "the player settings ask for the width");
            } else if (site.kind == SOS_SITE_HEIGHT_CALC) {
                In(R15) = width;
                Check(Execute(site.offset, {{end, kContinued}}) == kContinued && Out(R12) == height && Out(RSI) == width && Kept({RDI, RBX, RBP, RSP, R13, R14, R15}),
                      "the first screen request has the target's height");
            } else if (site.kind == SOS_SITE_HEIGHT_CHECK) {
                const size_t refused = Relative32Of(pristine_, end - 4);
                const auto accepts = [&](uint64_t w, uint64_t h) {
                    Clear();
                    In(RBX) = w;
                    Put<uint32_t>(reinterpret_cast<uint8_t*>(In(RBP)) - 0x1bc, 0, static_cast<uint32_t>(h));
                    const Exit exit = Execute(site.offset, {{end, kContinued}, {refused, kBranched}});
                    Check(exit != kNowhere && Kept({RBX, RBP, RSP, RDI, R12, R13, R14, R15}), "the screen manager keeps its registers");
                    return exit == kContinued;
                };
                Check(accepts(width, height), "the screen manager accepts the target");
                Check(accepts(1920, 1080), "the screen manager accepts 1920 x 1080");
                Check(accepts(1920, 800) == (sos_target_needs_height_sites(&target) != 0), "another shape is accepted only by a target that needs it");
            } else if (site.kind == SOS_SITE_GRAPHICS_HEAP) {
                Check(Get<uint32_t>(image_, site.offset) == SOS_GRAPHICS_HEAP_MIB && Get<uint32_t>(image_, site.offset + 4) == sos_graphics_heap_mib(&target),
                      "the graphics heap grows with the target in Pro mode only");
            } else {
                ++requests;
                std::memcpy(stubs_ + kPage / 2, ProbeBytes().data(), ProbeBytes().size());
                sos_guest_code_changed(stubs_ + kPage / 2, 16);
                In(RAX) = Address(stubs_ + kPage / 2);
                Check(Execute(site.offset, {{end, kContinued}}) == kContinued && g_calls.size() == 1 && (g_calls[0].rdi & 0xffffffff) == width &&
                          (g_calls[0].rsi & 0xffffffff) == height && (g_calls[0].rdx & 0xffffffff) == 1,
                      "the game's own resolution request " + std::to_string(requests) + " keeps the target");
            }
        }
        Check(requests == SOS_SET_RESOLUTION_SITE_COUNT, "every resolution request was run");
    }

    // ---- refusals ----

    void Refusals() {
        g_case = key_ + " refusals";
        g_feature = "Setup";
        const size_t size = pristine_.size();
        const std::string other = key_.ends_with("1.00") ? "CUSA57767-1.01" : "CUSA57767-1.00";
        char message[400];
        const auto untouched = [&](bool refused, const char* what) { Check(refused && !std::memcmp(image_, pristine_.data(), size), what); };
        for (const std::string& key : {other, std::string("CUSA57767-9.99")}) {
            const char* k = key.c_str();
            untouched(!sos_skip_intro_apply(image_, size, k, stubs_, SOS_SKIP_INTRO_STUB_BYTES, message, sizeof(message)), "Skip Intro refuses another build");
            untouched(!sos_hermes_unlock_apply(image_, size, k, message, sizeof(message)), "Hermes Mode refuses another build");
            untouched(!sos_pit_unlock_apply(image_, size, k, game_.c_str(), message, sizeof(message)), "The Pit refuses another build");
            untouched(sos_controller_prompts_apply(image_, size, k, SOS_PROMPTS_XBOX, message, sizeof(message)) == -1, "Xbox prompts refuse another build");
            untouched(!sos_prompt_hook_install(image_, size, k, stubs_, SOS_PROMPT_HOOK_STUB_BYTES, message, sizeof(message)), "Automatic prompts refuse another build");
            untouched(std::strcmp(sos_reveal_full_map_apply(image_, size, k, 1), "enabled") != 0, "Reveal Full Map refuses another build");
        }
        untouched(!sos_pit_unlock_apply(image_, size, key_.c_str(), (game_ + "-absent").c_str(), message, sizeof(message)), "The Pit refuses a game without its scenes");
        const SosRenderTarget wide = sos_render_target(&sos_resolutions[0], &sos_aspect_ratios[SOS_ASPECT_COUNT - 1]);
        const uint32_t checked = build_.resolution_sites[1].offset;
        image_[checked] ^= 1;
        const bool refused = !sos_apply_render_target(image_, size, build_.resolution_sites.data(), build_.resolution_sites.size(), &wide, message, sizeof(message));
        image_[checked] ^= 1;
        untouched(refused, "an unknown instruction at one site leaves every render target site as it was");
        Behaviour({});
    }

    static size_t Relative32Of(const std::vector<uint8_t>& code, size_t at) { return static_cast<size_t>(static_cast<int64_t>(at) + 4 + Get<int32_t>(&code[at], 0)); }
    static size_t Relative8Of(const std::vector<uint8_t>& code, size_t at) { return static_cast<size_t>(static_cast<int64_t>(at) + 1 + static_cast<int8_t>(code[at])); }

    const sos::GameBuild& build_;
    std::string key_;
    std::vector<uint8_t> pristine_;
    fs::path settings_;
    std::string game_;
    uint8_t* image_ = nullptr;
    uint8_t* stubs_ = nullptr;
    Machine* machine_ = nullptr;
    Memory* memory_ = nullptr;
    Harness harness_;
    uint64_t record_ = 0;
    std::array<size_t, 3> reveal_ = {};
    size_t reveal_found_ = 0, valid_tile_ = 0;
};

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 2 || !fs::is_directory(argv[1])) {
        std::printf("usage: patch_execution_tests <empty folder for settings and game files>\n");
        return 2;
    }
    if (!guest_start("Patch execution")) return 1;
    if (!sos_guest_avx()) {
        std::printf("Patch execution: NOT RUN, no AVX\n");
        return 1;
    }
    sos_skip_intro_set_ready_callback([] { ++g_title_ready; });
    for (const sos::GameBuild& build : sos::SupportedBuilds()) {
        const std::string key = std::string(build.title_id) + "-" + build.version;
        const sos_test::BootImage boot = sos_test::ReportImage(SOS_SOURCE_DIR, key, "the execution of every patch");
        if (!boot.found()) continue;
        g_features.clear();
        g_feature = "Setup";
        g_case = key;
        std::vector<uint8_t> image;
        const bool readable = ReadImage(boot.path, image);
        Check(readable, "boot image readable");
        if (readable) BuildTest(build, std::move(image), argv[1]).Run();
        for (const auto& [feature, count] : g_features)
            std::printf("PATCHED|%s|%s|%d|%s\n", key.c_str(), feature.c_str(), count.first, count.second ? "FAIL" : "PASS");
    }
    std::printf("Patch execution: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures != 0;
}
