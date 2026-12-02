#include "sos_pit_online.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <type_traits>

#include "runtime_online.h"
#include "sos_pit_online_sites.h"

namespace {

std::atomic<SosPitOnlineState> g_state{SOS_PIT_INACTIVE};
std::mutex g_state_mutex;
uint64_t g_menu_owner, g_playing_owner;
const SosPitOnlineBuild* g_build;
uintptr_t g_image;
uint64_t g_restricted_menu;
bool g_restore_left, g_focused_two;

// IL2CPP methods are SysV and take a trailing MethodInfo*, which these non-generic methods ignore.
template <typename Return, typename... Args>
Return Call(int function, Args... args) {
    using Native = Return (SOS_CHEAT_SYSV *)(Args..., const void*);
    return reinterpret_cast<Native>(g_image + g_build->functions[function].begin)(args..., nullptr);
}

uint64_t MenuOwner() {
    std::lock_guard lock(g_state_mutex);
    return g_menu_owner;
}

bool MenuFocused(uint64_t menu) {
    void* subsystem = nullptr;
    std::memcpy(&subsystem, reinterpret_cast<const uint8_t*>(menu) + g_build->menu_subsystem, sizeof(subsystem));
    return subsystem && Call<uint64_t>(PIT_FN_FOCUSED_MENU, subsystem) == menu;
}

// The menu's own selection step: it picks the first available button, selects it and notifies the selector that draws
// the directional indicator, which a bare event-system selection never does.
void SelectAvailable(uint64_t menu) {
    Call<void>(PIT_FN_SELECT_VALID_BUTTON, menu, false);
}

void RestoreSelection(uint64_t menu, bool reselect) {
    if (!menu || menu != g_restricted_menu) return;
    if (void* left = Call<void*>(PIT_FN_LEFT_BUTTON, menu)) {
        Call<void>(PIT_FN_SET_INTERACTABLE, left, g_restore_left);
    }
    const bool moved = g_focused_two;
    g_restricted_menu = 0;
    g_focused_two = false;
    if (moved && reselect && MenuFocused(menu)) SelectAvailable(menu);
}

void UpdateSelection() {
    const uint64_t menu = MenuOwner();
    if (!menu) return;
    const auto policy = runtime_online_challengers();
    if (policy == SOS_ONLINE_CHALLENGERS_NATIVE) {
        RestoreSelection(menu, true);
        return;
    }

    void* left = Call<void*>(PIT_FN_LEFT_BUTTON, menu);
    void* right = Call<void*>(PIT_FN_RIGHT_BUTTON, menu);
    if (!left || !right) return;
    const bool left_enabled = Call<bool>(PIT_FN_GET_INTERACTABLE, left);
    if (g_restricted_menu != menu) {
        g_restricted_menu = menu;
        g_restore_left = left_enabled;
        g_focused_two = false;
    }
    if (left_enabled) Call<void>(PIT_FN_SET_INTERACTABLE, left, false);

    if (g_focused_two || policy != SOS_ONLINE_CHALLENGERS_REMOTE_READY ||
        !Call<bool>(PIT_FN_GET_INTERACTABLE, right) || !MenuFocused(menu)) return;
    SelectAvailable(menu);
    g_focused_two = true;
}

void NoteState(uint64_t& owner, uint64_t object, bool entering, const char* event) {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    if (!object || (entering ? owner == object : owner != object)) return;
    owner = entering ? object : 0;
    const auto state = g_playing_owner ? SOS_PIT_PLAYING : g_menu_owner ? SOS_PIT_SELECTING : SOS_PIT_INACTIVE;
    g_state.store(state);
    std::printf("[ONLINE] native Pit %s selecting=%d playing=%d\n", event,
                state == SOS_PIT_SELECTING, state == SOS_PIT_PLAYING);
}

int SOS_CHEAT_SYSV MenuOpening(SosCheatContext* context, SosCheatVector*) {
    NoteState(g_menu_owner, context->rdi, true, "Select Challengers opened");
    return 0;
}

int SOS_CHEAT_SYSV MenuClosing(SosCheatContext* context, SosCheatVector*) {
    RestoreSelection(context->rdi, false);
    NoteState(g_menu_owner, context->rdi, false, "Select Challengers closed");
    return 0;
}

int SOS_CHEAT_SYSV MenuDisabled(SosCheatContext* context, SosCheatVector*) {
    if (context->rdi == g_restricted_menu) {
        g_restricted_menu = 0;
        g_focused_two = false;
    }
    NoteState(g_menu_owner, context->rdi, false, "Select Challengers disabled");
    return 0;
}

int SOS_CHEAT_SYSV ChallengeStarted(SosCheatContext* context, SosCheatVector*) {
    NoteState(g_playing_owner, context->rdi, true, "challenge started");
    return 0;
}

int SOS_CHEAT_SYSV ChallengeEnded(SosCheatContext* context, SosCheatVector*) {
    NoteState(g_playing_owner, context->rdi, false, "challenge ended");
    return 0;
}

int SOS_CHEAT_SYSV ChallengeDisabled(SosCheatContext* context, SosCheatVector*) {
    NoteState(g_playing_owner, context->rdi, false, "challenge disabled");
    return 0;
}

int SOS_CHEAT_SYSV LeftConfirmed(SosCheatContext* context, SosCheatVector*) {
    return context->rdi == MenuOwner() && runtime_online_challengers() != SOS_ONLINE_CHALLENGERS_NATIVE;
}

int SOS_CHEAT_SYSV RightConfirmed(SosCheatContext* context, SosCheatVector*) {
    return context->rdi == MenuOwner() && runtime_online_challengers() == SOS_ONLINE_CHALLENGERS_REMOTE_PENDING;
}

int SOS_CHEAT_SYSV ModeConfirmed(SosCheatContext* context, SosCheatVector*) {
    const auto policy = runtime_online_challengers();
    if (!MenuOwner() || policy == SOS_ONLINE_CHALLENGERS_NATIVE) return 0;
    return policy != SOS_ONLINE_CHALLENGERS_REMOTE_READY || static_cast<uint32_t>(context->rsi) != 1u;
}

int SOS_CHEAT_SYSV EventTick(SosCheatContext*, SosCheatVector*) {
    UpdateSelection();
    return 0;
}

uint64_t Fnv(const uint8_t* data, size_t size) {
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    for (size_t i = 0; i < size; ++i) hash = (hash ^ data[i]) * UINT64_C(0x100000001b3);
    return hash;
}

bool Verify(const uint8_t* image, uint64_t size, const SosCheatSite& site) {
    if (site.method.end > size || site.rva != site.method.begin ||
        site.length < 5 || site.length > SOS_CHEAT_ATOMIC_BLOCK ||
        site.rva + site.length > site.method.end || site.executed != site.length ||
        site.rip_displacement >= 0) return false;
    if (site.relative_branch) {
        int32_t displacement;
        if (site.length != 5 || site.original[0] != 0xe9) return false;
        std::memcpy(&displacement, site.original + 1, sizeof(displacement));
        const auto target = static_cast<int64_t>(site.rva) + site.length + displacement;
        if (target < 0 || static_cast<uint64_t>(target) >= size) return false;
    }
    return std::memcmp(image + site.rva, site.original, site.length) == 0 &&
           Fnv(image + site.method.begin, site.method.end - site.method.begin) == site.method_hash;
}

} // namespace

int sos_pit_online_install(uint8_t* image, uint64_t size, const char* build_key, uint8_t* stubs, size_t stubs_size,
                           char* message, size_t message_size) {
    const auto report = [=](const char* text, int hooks = 0) {
        if (message && message_size) std::snprintf(message, message_size, "%s", text);
        return hooks;
    };
    if (!runtime_online_play_enabled()) return report("online play is off");
    if (!__builtin_cpu_supports("avx")) return report("AVX is required for the Pit lifecycle hooks");
    const SosPitOnlineBuild* build = nullptr;
    for (const auto* candidate : kPitOnlineBuilds) {
        if (build_key && std::strcmp(build_key, candidate->build) == 0) build = candidate;
    }
    if (!build || size != build->image_size) return report("the Pit build is not supported");
    if (!image || !stubs || stubs_size < SOS_PIT_ONLINE_STUB_BYTES) return report("no room for the Pit hooks");

    for (const auto& function : build->functions) {
        if (function.begin >= function.end || function.end > size ||
            Fnv(image + function.begin, function.end - function.begin) != function.hash) {
            return report("a native Pit call target does not match");
        }
    }
    constexpr std::array<SosCheatHandler, 10> handlers = {
        MenuOpening, MenuClosing, MenuDisabled, ChallengeStarted, ChallengeEnded, ChallengeDisabled,
        LeftConfirmed, RightConfirmed, ModeConfirmed, EventTick,
    };
    static_assert(handlers.size() == std::extent_v<decltype(build->sites)>);
    constexpr size_t capacity = SOS_CHEAT_STUB_SIZE;
    static_assert(SOS_PIT_ONLINE_STUB_BYTES >= capacity * handlers.size());
    std::array<SosCheatDetour, handlers.size()> detours{};
    // Handlers may run as soon as the first detour is live, so their call table must already be published.
    g_build = build;
    g_image = reinterpret_cast<uintptr_t>(image);
    for (size_t i = 0; i < handlers.size(); ++i) {
        const auto& site = build->sites[i];
        if (!Verify(image, size, site)) return report("the Pit lifecycle code does not match");
        uint8_t* stub = stubs + i * capacity;
        const auto build_stub = i >= 6 ? sos_cheat_stub_build_with_return : sos_cheat_stub_build;
        if (!build_stub(stub, capacity, image, &site, handlers[i]) ||
            !sos_cheat_detour_prepare(&detours[i], image, &site, stub)) {
            return report("the Pit lifecycle stubs could not be prepared");
        }
    }
    for (size_t i = 0; i < detours.size(); ++i) {
        if (sos_cheat_detour_write(&detours[i], 1) == SOS_CHEAT_WRITE_DONE) continue;
        bool restored = true;
        while (i > 0) {
            if (sos_cheat_detour_write(&detours[--i], 0) != SOS_CHEAT_WRITE_DONE) restored = false;
        }
        return report(restored ? "the Pit lifecycle hooks could not be installed" : "Pit lifecycle rollback failed",
                      restored ? 0 : -1);
    }
    return report("Pit lifecycle and challenger hooks installed", static_cast<int>(detours.size()));
}

SosPitOnlineState sos_pit_online_state(void) {
    return g_state.load();
}
