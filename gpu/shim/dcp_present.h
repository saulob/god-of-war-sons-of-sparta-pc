// SPDX-License-Identifier: GPL-2.0-or-later
// Swapchain and flip pacing choices that need no Vulkan device (tests/present_tests.cpp).
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <span>
#include <string>
#include <utility>

namespace DcpPresent {

#ifdef _WIN32
inline constexpr bool kWindows = true;
#else
inline constexpr bool kWindows = false;
#endif

/// Values of VkPresentModeKHR.
enum class Mode : int { Immediate = 0, Mailbox = 1, Fifo = 2 };

/// VSync on is Fifo (no tearing, waits for the display); off is Mailbox when the surface has it, else Immediate
/// (tearing allowed), else Fifo.
inline Mode ChooseMode(bool vsync, bool has_mailbox, bool has_immediate) {
    if (vsync) {
        return Mode::Fifo;
    }
    if (has_mailbox) {
        return Mode::Mailbox;
    }
    return has_immediate ? Mode::Immediate : Mode::Fifo;
}

/// The same choice from the present modes the surface reports (VkPresentModeKHR values); Fifo is always available.
inline Mode ChooseFromSurface(bool vsync, std::span<const int> supported) {
    const auto has = [&](Mode mode) { return std::find(supported.begin(), supported.end(), int(mode)) != supported.end(); };
    return ChooseMode(vsync, has(Mode::Mailbox), has(Mode::Immediate));
}

/// Gamescope (Steam Deck Gaming Mode) sets GAMESCOPE_WAYLAND_DISPLAY for the processes it runs.
inline bool IsGamescope(const char* gamescope_wayland_display, bool windows) {
    return !windows && gamescope_wayland_display && *gamescope_wayland_display;
}

/// This process runs under Gamescope: the only switch for the low-latency swapchain and flip pacing.
inline bool GamescopeSession() {
    static const bool session = IsGamescope(std::getenv("GAMESCOPE_WAYLAND_DISPLAY"), kWindows);
    return session;
}

/// A Gamescope session, Proton's included, shows only this game and may never report it focused: the window starts
/// focused there, and only a focus change it does report counts.
inline bool SessionStartsFocused(const char* gamescope_wayland_display, const char* current_desktop) {
    return IsGamescope(gamescope_wayland_display, false) || (current_desktop && std::strstr(current_desktop, "gamescope"));
}

inline bool SessionStartsFocused() {
    static const bool session =
        SessionStartsFocused(std::getenv("GAMESCOPE_WAYLAND_DISPLAY"), std::getenv("XDG_CURRENT_DESKTOP"));
    return session;
}

/// One image beyond the surface minimum to work on. Gamescope queues frames in its compositor and already reports a
/// 3-image minimum, so there the extra image only adds a frame of latency; never a single image.
inline std::uint32_t ImageCount(std::uint32_t surface_min, std::uint32_t surface_max, bool gamescope) {
    std::uint32_t count = gamescope ? std::max(surface_min, 2u) : surface_min + 1;
    if (surface_max > 0) {
        count = std::min(count, surface_max);
    }
    return count;
}

/// A minimized window has a 0x0 surface on Windows while SDL keeps its last pixel size; width UINT32_MAX follows the
/// swapchain.
inline bool SurfaceHasArea(std::uint32_t current_width, std::uint32_t current_height, std::uint32_t max_width,
                           std::uint32_t max_height) {
    return max_width > 0 && max_height > 0 &&
           (current_width == UINT32_MAX || (current_width > 0 && current_height > 0));
}

/// The swapchain extent. A surface that fixes its size (X11, Win32, Gamescope) gives it as currentExtent; a Wayland
/// surface reports UINT32_MAX and takes the window's size in pixels (SDL_GetWindowSizeInPixels: logical size x
/// fractional scale), clamped to the surface limits; never the logical size.
struct Extent {
    std::uint32_t width;
    std::uint32_t height;
};
inline Extent SwapchainExtent(std::uint32_t current_width, std::uint32_t current_height, std::uint32_t min_width,
                              std::uint32_t min_height, std::uint32_t max_width, std::uint32_t max_height,
                              std::uint32_t pixel_width, std::uint32_t pixel_height) {
    if (current_width != UINT32_MAX) {
        return {current_width, current_height};
    }
    return {std::max(min_width, std::min(max_width, pixel_width)), std::max(min_height, std::min(max_height, pixel_height))};
}

inline constexpr int kSurfaceLostResult = -1000000000; ///< VK_ERROR_SURFACE_LOST_KHR

/// What vkGetPhysicalDeviceSurfaceCapabilitiesKHR says about the surface. Another error is left to the creation, which
/// reports the real result.
enum class SurfaceState { HasArea, NoArea, Lost };

inline SurfaceState ClassifySurface(int result, std::uint32_t current_width, std::uint32_t current_height,
                                    std::uint32_t max_width, std::uint32_t max_height) {
    if (result == kSurfaceLostResult) {
        return SurfaceState::Lost;
    }
    if (result != 0) {
        return SurfaceState::HasArea;
    }
    return SurfaceHasArea(current_width, current_height, max_width, max_height) ? SurfaceState::HasArea
                                                                                : SurfaceState::NoArea;
}

/// A lost window surface is replaced by a new one on the same window. A surface that keeps getting lost before any frame
/// reaches the screen is a broken window system: after kMaxInARow replacements without a successful present the swapchain
/// gives up with a diagnosis instead of looping.
class SurfaceRecovery {
public:
    static constexpr unsigned kMaxInARow = 3;

    /// The surface was lost: true when one more replacement may be tried.
    bool Lost() {
        if (in_a_row >= kMaxInARow) {
            return false;
        }
        ++in_a_row;
        ++replaced;
        return true;
    }

    /// A frame reached the screen on the current surface.
    void Presented() {
        in_a_row = 0;
    }

    unsigned InARow() const {
        return in_a_row;
    }

    unsigned Replaced() const {
        return replaced;
    }

private:
    unsigned in_a_row = 0;
    unsigned replaced = 0;
};

/// Work for the swap thread; the caller locks. Only a queued flip is backlog: a redraw shows an old frame and must never
/// hold back a new one. A real flip always runs before a redraw: a flip queued behind a redraw drops it.
template <typename Work>
class SwapQueue {
public:
    void PushFlip(Work work) {
        if (queued_flips == 0) {
            entries.clear(); // only a redraw can be queued without a flip, and the new frame replaces it
        }
        entries.push_back({std::move(work), true});
        ++queued_flips;
    }

    /// Refused while anything is queued or running.
    bool PushRedraw(Work work) {
        if (busy || !entries.empty()) {
            return false;
        }
        entries.push_back({std::move(work), false});
        return true;
    }

    Work Take() {
        Entry entry = std::move(entries.front());
        entries.pop_front();
        queued_flips -= entry.flip ? 1 : 0;
        busy = true;
        return std::move(entry.work);
    }

    void Finished() {
        busy = false;
    }

    bool Empty() const {
        return entries.empty();
    }

    std::size_t Size() const {
        return entries.size();
    }

    bool FlipQueued() const {
        return queued_flips != 0;
    }

private:
    struct Entry {
        Work work;
        bool flip;
    };

    std::deque<Entry> entries;
    std::size_t queued_flips = 0;
    bool busy = false;
};

/// A swapchain acquire or present result as the frame sees it. OutOfDate also covers a lost surface.
enum class SwapResult { Success, Suboptimal, OutOfDate, Failure };

struct SwapStep {
    bool usable;   ///< acquire: the image can be drawn and presented; present: the image was queued for display
    bool recreate; ///< the swapchain is to be recreated before the next acquire
};

/// Suboptimal is a Vulkan success code: the image was acquired or presented and the frame goes on. It asks for one
/// recreation; a replacement that is suboptimal again is kept until a clean frame, or a compositor that always reports
/// it (Gamescope) would get a new swapchain every frame. Suboptimal recreations are also kept kOptionalSpacing presents
/// apart, so a surface alternating clean and suboptimal frames cannot recreate every other frame (a device wait each
/// time). A required recreation (out of date, lost surface, resize, VSync, HDR, restore) is never held back.
class SwapchainHealth {
public:
    static constexpr std::uint32_t kOptionalSpacing = 240;

    SwapStep Acquire(SwapResult result) {
        clean_acquire = result == SwapResult::Success;
        switch (result) {
        case SwapResult::Success:
            return {true, recreate};
        case SwapResult::Suboptimal:
            RequestForSuboptimal();
            return {true, recreate};
        case SwapResult::OutOfDate:
            RequestRequired();
            return {false, true};
        case SwapResult::Failure:
            break;
        }
        return {false, recreate};
    }

    SwapStep Present(SwapResult result) {
        presents_since_optional = std::min(presents_since_optional + 1, kOptionalSpacing);
        switch (result) {
        case SwapResult::Success:
            if (clean_acquire) {
                replaced_suboptimal = false;
            }
            return {true, recreate};
        case SwapResult::Suboptimal:
            RequestForSuboptimal();
            return {true, recreate};
        case SwapResult::OutOfDate:
            RequestRequired();
            return {false, true};
        case SwapResult::Failure:
            break;
        }
        return {false, recreate};
    }

    void Recreated() {
        const bool optional = recreate && suboptimal_only;
        replaced_suboptimal = optional;
        presents_since_optional = optional ? 0 : kOptionalSpacing;
        recreate = false;
        suboptimal_only = false;
        clean_acquire = false;
    }

    bool NeedsRecreation() const {
        return recreate;
    }

    /// The pending recreation was asked for by a suboptimal result alone.
    bool OnlySuboptimal() const {
        return recreate && suboptimal_only;
    }

    void RequestRecreation() {
        RequestRequired();
    }

private:
    void RequestForSuboptimal() {
        if (!replaced_suboptimal && !recreate && presents_since_optional >= kOptionalSpacing) {
            recreate = true;
            suboptimal_only = true;
        }
    }

    void RequestRequired() {
        recreate = true;
        suboptimal_only = false;
    }

    bool recreate = false;
    bool suboptimal_only = false;     ///< only a suboptimal result asked for the pending recreation
    bool replaced_suboptimal = false; ///< this swapchain replaced a suboptimal one and stays even if suboptimal
    bool clean_acquire = false;
    std::uint32_t presents_since_optional = kOptionalSpacing;
};

/// What the window thread learns from SDL. Focus is not part of it: an unfocused window still has a surface.
/// Maximized also ends a minimize: a window maximized before it was minimized may come back with only MAXIMIZED (and
/// SHOWN) on some SDL3 backends, never RESTORED.
enum class WindowEvent { Minimized, Restored, Hidden, Shown, Maximized };

struct WindowVisibility {
    bool minimized = false;
    bool hidden = false;

    void Apply(WindowEvent event) {
        switch (event) {
        case WindowEvent::Minimized:
            minimized = true;
            break;
        case WindowEvent::Restored:
        case WindowEvent::Maximized:
            minimized = false;
            break;
        case WindowEvent::Hidden:
            hidden = true;
            break;
        case WindowEvent::Shown:
            hidden = false;
            break;
        }
    }

    bool Visible() const {
        return !minimized && !hidden;
    }

    /// The window's own state wins over the event stream, whatever events a backend sent or left out: the window
    /// thread re-reads SDL_GetWindowFlags after every window event.
    void Sync(bool minimized_now, bool hidden_now) {
        minimized = minimized_now;
        hidden = hidden_now;
    }

    std::uint8_t Pack() const {
        return std::uint8_t((minimized ? 1 : 0) | (hidden ? 2 : 0));
    }

    static WindowVisibility Unpack(std::uint8_t bits) {
        return {(bits & 1) != 0, (bits & 2) != 0};
    }
};

enum class Lifecycle : int { Presentable, Minimized, Hidden, WindowSizeZero, SurfaceSizeZero, Restoring };

inline const char* LifecycleName(Lifecycle lifecycle) {
    switch (lifecycle) {
    case Lifecycle::Presentable:
        return "presentable";
    case Lifecycle::Minimized:
        return "minimized";
    case Lifecycle::Hidden:
        return "hidden";
    case Lifecycle::WindowSizeZero:
        return "window size zero";
    case Lifecycle::SurfaceSizeZero:
        return "surface size zero";
    case Lifecycle::Restoring:
        return "restoring";
    }
    return "unknown";
}

/// Whether the presenter may acquire, record and queue a present. Swap thread only. While suspended the frame goes back
/// to the free queue and the guest's flips and vblanks go on; the first presentable frame after it asks for one
/// recreation (the old swapchain may be stale after a minimize), and the first successful present ends the restore.
class PresentGate {
public:
    struct Inputs {
        WindowVisibility visibility; ///< ignored (default) under Gamescope, which has no minimize of its own
        std::uint32_t window_width;
        std::uint32_t window_height;
        bool surface_zero; ///< only consulted while suspended or a recreation is pending
    };

    struct Step {
        bool present;    ///< acquire and present may go on
        bool recreate;   ///< presentation just became possible again: one recreation before the next acquire
        bool transition; ///< the lifecycle changed: log it
        Lifecycle lifecycle;
    };

    bool Suspended() const {
        return suspended;
    }

    Step Update(const Inputs& in) {
        const Lifecycle reason = ReasonFor(in);
        if (reason != Lifecycle::Presentable) {
            return Suspend(reason);
        }
        if (suspended) {
            suspended = false;
            restoring = true;
            current = Lifecycle::Restoring;
            return {true, true, true, current};
        }
        return {true, false, false, current};
    }

    /// A recreation found no usable surface.
    Step SurfaceUnavailable() {
        return Suspend(Lifecycle::SurfaceSizeZero);
    }

    /// A frame was presented: true once, when that ends a restore.
    bool Presented() {
        if (!restoring) {
            return false;
        }
        restoring = false;
        current = Lifecycle::Presentable;
        return true;
    }

    Lifecycle Current() const {
        return current;
    }

private:
    static Lifecycle ReasonFor(const Inputs& in) {
        if (in.visibility.minimized) {
            return Lifecycle::Minimized;
        }
        if (in.visibility.hidden) {
            return Lifecycle::Hidden;
        }
        if (in.window_width == 0 || in.window_height == 0) {
            return Lifecycle::WindowSizeZero;
        }
        return in.surface_zero ? Lifecycle::SurfaceSizeZero : Lifecycle::Presentable;
    }

    Step Suspend(Lifecycle reason) {
        const bool changed = !suspended || current != reason;
        suspended = true;
        restoring = false;
        current = reason;
        return {false, false, changed, reason};
    }

    bool suspended = false;
    bool restoring = false;
    Lifecycle current = Lifecycle::Presentable;
};

/// Lifecycle lines: every transition up to kMaxLines, then one note that further ones are not logged (a user who
/// minimizes and restores a hundred times must not flood the log).
class LifecycleLog {
public:
    static constexpr unsigned kMaxLines = 32;
    enum class Action { None, Log, LastNote };

    Action Observe(bool transition) {
        if (!transition || lines > kMaxLines) {
            return Action::None;
        }
        return ++lines > kMaxLines ? Action::LastNote : Action::Log;
    }

private:
    unsigned lines = 0;
};

struct Size {
    std::uint32_t width;
    std::uint32_t height;
    bool operator==(const Size&) const = default;
};

/// What one swapchain was created with.
struct ChainState {
    Size extent{};
    Mode mode = Mode::Fifo;
    bool vsync = true;
    bool hdr = false;
    std::uint32_t surface = 0; ///< counts the surfaces made so far
};

enum class RecreateReason : unsigned { Surface, VSync, Hdr, Size, Suboptimal, OutOfDate, Count };

inline RecreateReason WhyRecreated(const ChainState& before, const ChainState& now, bool suboptimal) {
    if (now.surface != before.surface) {
        return RecreateReason::Surface;
    }
    if (now.vsync != before.vsync || now.mode != before.mode) {
        return RecreateReason::VSync;
    }
    if (now.hdr != before.hdr) {
        return RecreateReason::Hdr;
    }
    if (now.extent != before.extent) {
        return RecreateReason::Size;
    }
    return suboptimal ? RecreateReason::Suboptimal : RecreateReason::OutOfDate;
}

inline const char* RecreateReasonName(RecreateReason reason) {
    switch (reason) {
    case RecreateReason::Surface:
        return "new surface";
    case RecreateReason::VSync:
        return "VSync changed";
    case RecreateReason::Hdr:
        return "HDR changed";
    case RecreateReason::Size:
        return "size changed";
    case RecreateReason::Suboptimal:
        return "suboptimal";
    default:
        return "out of date or window restored";
    }
}

inline const char* ModeName(Mode mode) {
    switch (mode) {
    case Mode::Immediate:
        return "Immediate";
    case Mode::Mailbox:
        return "Mailbox";
    default:
        return "Fifo";
    }
}

/// One line per recreation, bounded for each reason: dragging the window's edge leaves the other reasons their lines.
class RecreationLog {
public:
    static constexpr unsigned kLinesPerReason = 8;

    bool Line(const ChainState& before, const ChainState& now, bool suboptimal, char* line, std::size_t size) {
        const RecreateReason reason = WhyRecreated(before, now, suboptimal);
        unsigned& written = lines[static_cast<unsigned>(reason)];
        if (written > kLinesPerReason) {
            return false;
        }
        if (written++ == kLinesPerReason) {
            std::snprintf(line, size, "Swapchain: further recreations are not logged (%s)", RecreateReasonName(reason));
            return true;
        }
        std::snprintf(line, size, "Swapchain: recreated (%s), %ux%u, VSync %s, %s", RecreateReasonName(reason),
                      now.extent.width, now.extent.height, now.vsync ? "on" : "off", ModeName(now.mode));
        return true;
    }

private:
    unsigned lines[static_cast<unsigned>(RecreateReason::Count)] = {};
};

struct Region {
    std::int32_t x;
    std::int32_t y;
    std::uint32_t width;
    std::uint32_t height;
    bool operator==(const Region&) const = default;
};

/// The game frame is sized from the swapchain extent, never from the window: the surface decides (Gamescope forces its
/// own), and the frame keeps the VideoOut image's aspect ratio inside it.
inline Size GameFrameSize(Size surface, float image_ratio) {
    const float ratio = static_cast<float>(surface.width) / static_cast<float>(surface.height);
    Size frame = surface;
    if (ratio > image_ratio) {
        frame.width = static_cast<std::uint32_t>(surface.height * image_ratio);
    } else {
        frame.height = static_cast<std::uint32_t>(surface.width / image_ratio);
    }
    return frame;
}

/// Where a frame lands inside the swapchain image, letterboxed and centred.
inline Region FitRegion(Size frame, Size surface) {
    const float frame_aspect = static_cast<float>(frame.width) / static_cast<float>(frame.height);
    const float surface_aspect = static_cast<float>(surface.width) / static_cast<float>(surface.height);
    Size dst = surface;
    if (frame_aspect > surface_aspect) {
        dst.height = static_cast<std::uint32_t>(static_cast<std::int32_t>(surface.width / frame_aspect));
    } else {
        dst.width = static_cast<std::uint32_t>(static_cast<std::int32_t>(surface.height * frame_aspect));
    }
    return {static_cast<std::int32_t>(surface.width - dst.width) / 2,
            static_cast<std::int32_t>(surface.height - dst.height) / 2, dst.width, dst.height};
}

/// Where the frame lands in the swapchain image: all of it when stretched, else letterboxed.
inline Region DestinationRegion(Size frame, Size surface, bool stretch) {
    return stretch ? Region{0, 0, surface.width, surface.height} : FitRegion(frame, surface);
}

struct PresentGeometry {
    Size source;
    Size frame;
    Size swapchain;
    Size window;
    Region destination;
    bool stretch;
    bool operator==(const PresentGeometry&) const = default;
};

/// Present 1, 10, 100 and 1000, then only a changed geometry (a few times at most).
class GeometryReporter {
public:
    bool Observe(std::uint64_t present, const PresentGeometry& geometry) {
        const bool milestone = present == 1 || present == 10 || present == 100 || present == 1000;
        const bool changed = seen && !(geometry == last);
        seen = true;
        last = geometry;
        return milestone || (changed && changes++ < kMaxChanges);
    }

private:
    static constexpr unsigned kMaxChanges = 8;
    bool seen = false;
    unsigned changes = 0;
    PresentGeometry last{};
};

/// A Vulkan result is reported when it is the first one or differs from the previous one, at most `max_lines` times.
class ResultReporter {
public:
    bool Observe(int result) {
        const bool report = !seen || result != last;
        seen = true;
        last = result;
        return report && lines++ < max_lines;
    }

private:
    static constexpr unsigned max_lines = 8;
    bool seen = false;
    int last = 0;
    unsigned lines = 0;
};

/// One report when presenting stalls, another every 10 s while it lasts, and one when it resumes.
class StallReporter {
public:
    enum class Action { None, Report, Resumed };
    static constexpr std::int64_t kRepeatMs = 10000;

    Action Update(bool stalled, std::int64_t now_ms) {
        if (!stalled) {
            const bool was_stalled = active;
            active = false;
            return was_stalled ? Action::Resumed : Action::None;
        }
        if (!active) {
            active = true;
            since_ms = last_report_ms = now_ms;
            return Action::Report;
        }
        if (now_ms - last_report_ms >= kRepeatMs) {
            last_report_ms = now_ms;
            return Action::Report;
        }
        return Action::None;
    }

    std::int64_t SinceMs() const {
        return since_ms;
    }

private:
    bool active = false;
    std::int64_t since_ms = 0;
    std::int64_t last_report_ms = 0;
};

inline constexpr int kNoResult = INT32_MIN;

inline const char* ResultName(int result) {
    switch (result) {
    case kNoResult:
        return "none yet";
    case 0:
        return "VK_SUCCESS";
    case 1000001003:
        return "VK_SUBOPTIMAL_KHR";
    case -1000001004:
        return "VK_ERROR_OUT_OF_DATE_KHR";
    case -1000000000:
        return "VK_ERROR_SURFACE_LOST_KHR";
    case -4:
        return "VK_ERROR_DEVICE_LOST";
    case -13:
        return "VK_ERROR_UNKNOWN";
    default:
        return "unexpected result";
    }
}

inline std::uint64_t Pack(Size size) {
    return std::uint64_t(size.width) | std::uint64_t(size.height) << 32;
}

inline Size Unpack(std::uint64_t packed) {
    return {static_cast<std::uint32_t>(packed), static_cast<std::uint32_t>(packed >> 32)};
}

/// What the presenter has done so far, read by the stall watchdog and the title checkpoint.
struct Progress {
    std::atomic<std::uint64_t> videoout_images{0}; ///< guest images prepared for display
    std::atomic<std::uint64_t> blitted{0};         ///< presentation frames recorded into a swapchain image
    std::atomic<std::uint64_t> presented{0};       ///< vkQueuePresentKHR calls that returned success or suboptimal
    std::atomic<int> last_acquire{kNoResult};
    std::atomic<int> last_present{kNoResult};
    std::atomic<std::uint64_t> swapchain_size{0}; ///< upright (display) orientation, as the touch area needs it
    std::atomic<std::uint64_t> source_size{0};
    std::atomic<std::uint64_t> destination_size{0};
    std::atomic<bool> window_active{true};
};

inline Progress g_progress;

/// Linux session facts that change presentation; values that look like paths are not shown.
template <typename GetEnv>
std::string DescribeSession(bool gamescope, GetEnv get_env) {
    static constexpr const char* names[] = {
        "GAMESCOPE_WAYLAND_DISPLAY", "XDG_CURRENT_DESKTOP", "XDG_SESSION_TYPE", "SteamDeck", "SteamGamepadUI",
        "ENABLE_GAMESCOPE_WSI", "DISABLE_GAMESCOPE_WSI", "GAMESCOPE_WSI_MIN_IMAGE_COUNT",
        "GAMESCOPE_WSI_ENSURE_MIN_IMAGE_COUNT", "GAMESCOPE_WSI_FRAME_LIMITER_AWARE", "GAMESCOPE_LIMITER_FILE",
        "MESA_VK_WSI_PRESENT_MODE", "vk_x11_override_min_image_count", "vk_xwayland_wait_ready", "MANGOHUD",
        "LD_PRELOAD", "VK_INSTANCE_LAYERS", "VK_LOADER_LAYERS_ENABLE", "VK_LOADER_LAYERS_DISABLE", "OBS_VKCAPTURE",
    };
    std::string text = gamescope ? "Gamescope yes (flip pacing on)" : "Gamescope no";
    for (const char* name : names) {
        const char* value = get_env(name);
        if (!value) {
            continue;
        }
        const bool hidden = std::strpbrk(value, "/\\") || std::strlen(value) > 40;
        text += std::string(", ") + name + "=" + (hidden ? "(set)" : value);
    }
    return text;
}

/// Vulkan VkSurfaceTransformFlagBitsKHR values for plain quarter-turn rotations.
inline constexpr std::uint32_t kTransformIdentity = 0x1;
inline constexpr std::uint32_t kTransformRotate90 = 0x2;
inline constexpr std::uint32_t kTransformRotate180 = 0x4;
inline constexpr std::uint32_t kTransformRotate270 = 0x8;

inline constexpr bool IsPlainRotation(std::uint32_t transform) noexcept {
    return transform == kTransformIdentity || transform == kTransformRotate90 ||
           transform == kTransformRotate180 || transform == kTransformRotate270;
}

inline constexpr bool TransformSwapsAxes(std::uint32_t transform) noexcept {
    return transform == kTransformRotate90 || transform == kTransformRotate270;
}

/// On Android, match currentTransform so SurfaceFlinger does not report VK_SUBOPTIMAL_KHR every
/// frame; on desktop, prefer identity when supported.
inline constexpr std::uint32_t ChoosePreTransform(std::uint32_t current, std::uint32_t supported,
                                                  bool prefer_current_rotation) noexcept {
    if (prefer_current_rotation && IsPlainRotation(current) && (supported & current) != 0) {
        return current;
    }
    return (supported & kTransformIdentity) != 0 ? kTransformIdentity : current;
}

/// Swapchain image extent for a display-oriented surface extent and chosen preTransform.
inline constexpr Size SwapchainImageSize(Size display_extent, std::uint32_t pre_transform) noexcept {
    return TransformSwapsAxes(pre_transform) ? Size{display_extent.height, display_extent.width}
                                             : display_extent;
}

/// Maps a display-oriented destination rectangle into a swapchain image pre-rotated by `pre_transform`.
inline constexpr Region OrientRegion(Region r, Size display_extent,
                                     std::uint32_t pre_transform) noexcept {
    switch (pre_transform) {
    case kTransformRotate90:
        return {static_cast<std::int32_t>(display_extent.height) - r.y -
                    static_cast<std::int32_t>(r.height),
                r.x, r.height, r.width};
    case kTransformRotate180:
        return {static_cast<std::int32_t>(display_extent.width) - r.x -
                    static_cast<std::int32_t>(r.width),
                static_cast<std::int32_t>(display_extent.height) - r.y -
                    static_cast<std::int32_t>(r.height),
                r.width, r.height};
    case kTransformRotate270:
        return {r.y,
                static_cast<std::int32_t>(display_extent.width) - r.x -
                    static_cast<std::int32_t>(r.width),
                r.height, r.width};
    default:
        return r;
    }
}

struct PointF {
    float x, y;
};

/// The point of a display-oriented picture in a swapchain image pre-rotated by `pre_transform` (as OrientRegion).
inline constexpr PointF OrientPoint(PointF p, Size display_extent, std::uint32_t pre_transform) noexcept {
    const float w = static_cast<float>(display_extent.width), h = static_cast<float>(display_extent.height);
    switch (pre_transform) {
    case kTransformRotate90:
        return {h - p.y, p.x};
    case kTransformRotate180:
        return {w - p.x, h - p.y};
    case kTransformRotate270:
        return {p.y, w - p.x};
    default:
        return p;
    }
}

/// Rotation mode index passed to the pre-rotated present shader (0=id, 1=90, 2=180, 3=270).
inline constexpr std::uint32_t PreRotateMode(std::uint32_t pre_transform) noexcept {
    switch (pre_transform) {
    case kTransformRotate90:
        return 1u;
    case kTransformRotate180:
        return 2u;
    case kTransformRotate270:
        return 3u;
    default:
        return 0u;
    }
}

/// On Android, VK_SUBOPTIMAL_KHR only requires recreation when the surface size or orientation changed.
inline constexpr bool SuboptimalNeedsRecreate(std::uint32_t current_w, std::uint32_t current_h,
                                              std::uint32_t current_transform,
                                              Size display_extent,
                                              std::uint32_t active_transform) noexcept {
    const bool extent_changed =
        current_w != UINT32_MAX &&
        (current_w != display_extent.width || current_h != display_extent.height);
    const bool transform_changed =
        IsPlainRotation(current_transform) && current_transform != active_transform;
    return extent_changed || transform_changed;
}

// An overlay that moves or takes input while the guest hands over no flip is drawn again, at most about 60 times a second.
inline constexpr std::chrono::milliseconds kLiveOverlayPeriod{16};
constexpr bool RedrawsLiveOverlay(bool port_open, bool overlay_live, std::chrono::steady_clock::duration since_last) {
    return port_open && overlay_live && since_last >= kLiveOverlayPeriod;
}

} // namespace DcpPresent
