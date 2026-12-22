// The launcher's window: SDL3, an SDL renderer and Dear ImGui. It exists only until Play or Quit, before the loader
// creates the game window and its Vulkan presenter, so only one SDL window and one ImGui context are alive at a time.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <imgui.h>

#include "launcher_frame_loop.h"
#include "launcher_escape.h"
#include "launcher_input.h"
#include "launcher_renderer.h"
#include "launcher_startup.h"
#include "placement.h"

union SDL_Event;
struct SDL_Renderer;
struct SDL_Texture;
struct SDL_Window;

namespace sos {

#ifdef __ANDROID__
// The Android host (android/native/launcher_host_android.cpp): the screens and pickers the activity shows for the
// launcher, polled by the activity.
enum class AndroidAction { kNone = 0, kImportPackage = 1, kImportFolder = 2, kRecovery = 3 };
void RequestAndroidAction(AndroidAction action);

// The picker's answer. kPackage hands over the document's descriptor, which the taker then owns. A folder is first
// listed (kFolderScanned: its param.sfo, size and largest file); CopyAndroidFolder then copies it into the chosen Game
// Storage (kCopying, done of total bytes) and it is installed from that copy (kFolder).
struct AndroidPick {
    enum class State { kNone, kCopying, kPackage, kFolder, kFolderScanned, kCancelled, kFailed };
    State state = State::kNone;
    int fd = -1;
    std::string path;
    std::string detail;
    std::string sfo;
    uint64_t done = 0, total = 0;
    uint64_t payload = 0, largest = 0;
};
AndroidPick TakeAndroidPick();
void CancelAndroidPick();
// Copies the scanned folder into <root>/install-source; an empty root forgets it (the confirmation was cancelled).
void CopyAndroidFolder(const std::string& root);

// The volumes the activity lists (game_storage.h ParseVolumes text) and a number that changes with every listing, as
// storage is mounted or removed. RefreshAndroidVolumes asks for a new listing.
std::string AndroidVolumes(uint64_t* serial = nullptr);
void RefreshAndroidVolumes();
// Keeps the screen on while a game storage operation runs.
void SetAndroidBusy(bool busy);
float AndroidDisplayDensity();

// The GPU Driver section: commands to the activity, which lists the drivers and applies every change.
void SendDriverCommand(const std::string& command);
struct DriverAnswer {
    bool ready = false;
    bool ok = true;
    std::string message;
    std::string catalog;
};
DriverAnswer TakeDriverAnswer();

struct AndroidDriverFacts {
    int api_level = 0;
    bool kgsl = false;
    uint32_t chip_id = 0;
    bool mali = false;
    bool drm_render_node = false;
    bool hooks_ready = false;
    int page_size = 0;
    uint32_t gpu_vendor_id = 0;
    uint32_t gpu_device_id = 0;
    std::string gpu_name; // the GPU the game process kept at its last start; empty before one
    std::string gl_renderer, android_release;
    std::string next; // what the next game start loads (dcp_vulkan_driver_identity)
};
AndroidDriverFacts AndroidDriverPolicyFacts();
#endif

struct HostOptions {
    std::string title;
    int width = 1280;  // logical, scaled by the display's content scale
    int height = 720;
    int min_width = 900;
    int min_height = 560;
    std::optional<WindowPlacement> restore;  // used when it lies on a display
    bool hidden = false;                     // page screenshots without showing the window
};

class LauncherHost {
public:
    LauncherHost() = default;
    ~LauncherHost() { Close(); }
    LauncherHost(const LauncherHost&) = delete;
    LauncherHost& operator=(const LauncherHost&) = delete;

    // False when no window or renderer could be created; nothing is left open then.
    bool Open(const HostOptions& options);
    // Shows the window, once, after its first frame was presented. Does nothing when it was opened hidden.
    void Show();
    // Records a launcher startup stage outside the host (the pages are built by the caller).
    void Reach(StartupStage stage);
    void Close();

    // Handles the window's events (F11 switches the launcher's own fullscreen) and returns when the next frame is due,
    // at most 60 a second; a minimized window only wakes at a low rate and a hidden one is not limited. False once the
    // window was closed.
    bool WaitForFrame();

    // Between these two the caller draws the launcher with ImGui. A capture path saves the frame as a PNG.
    void BeginFrame();
    void EndFrame(const ImVec4& clear, const char* capture_path = nullptr);

    bool Fullscreen() const;
    void SetFullscreen(bool fullscreen);
    std::optional<WindowState> State() const;

    // A picture for ImGui to draw (RGBA8, width * height * 4 bytes). The host owns it until Close; 0 when it could not be made.
    ImTextureID CreateTexture(const uint8_t* rgba, int width, int height);
    void DestroyTexture(ImTextureID texture);

    // The saved placement the window was opened with, when it lay on a display.
    const std::optional<WindowPlacement>& Restored() const { return restored_; }

    // The kind of the last input event (mouse, touchscreen, keyboard, gamepad): the source of a PLAY.
    InputKind LastInput() const { return input_.last(); }

private:
    struct LoopEnv;

    bool PumpEvents();
    void HandleEvent(const SDL_Event& event);
    void WaitForEvent(int64_t timeout_ns);
    bool Minimized() const;
    bool Focused() const;
    void ConfigureVsync();
    void NoteFrameDrawn(int64_t now_ns, const FrameTimes& times);
    void LogPlacement(const char* stage, SavedPlacement saved);

    std::optional<WindowPlacement> restored_;
    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    ImGuiContext* imgui_ = nullptr;
    std::vector<SDL_Texture*> textures_;
    bool video_ = false;
    bool gamepad_ = false;
    bool hidden_ = false;
    bool quit_ = false;
    LoopPacer loop_;
    PerformanceMonitor monitor_;
    StartupTimeline startup_;
    ShowGate show_gate_;
    std::vector<DisplayFacts> display_facts_;
    SavedPlacement saved_placement_ = SavedPlacement::kNone;
    bool first_present_ = false;
    int64_t frame_begin_ns_ = 0;
    InputTelemetry input_;
    void NoteInput(const char* event, const std::string& detail = {}, InputKind kind = InputKind::kNone);
};

} // namespace sos
