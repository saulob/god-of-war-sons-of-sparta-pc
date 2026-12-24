// SPDX-License-Identifier: GPL-2.0-or-later
// The desktop launcher (launcher/launcher.cpp, every page) on Android: sos::LauncherHost over EGL and OpenGL ES 3 on
// LauncherActivity's surface. One finger is the pointer (dcp_touch_pointer.h) and the system keyboard types into the
// focused field. The launcher runs on its own thread; the activity's thread only queues input and hands over surfaces.
#include "launcher_host_android.h"

#include "host.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/native_window.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>

#include "dcp_android_log.h"
#include "dcp_touch_pointer.h"
#include "game_import.h"
#include "game_install.h"
#include "game_process.h"
#include "game_storage.h"
#include "imgui_impl_opengl3.h"
#include "sos_launcher.h"
#include "startup_phase.h"
#include "trg/platform.h"
#include "vulkan_driver.h"

// launcher.cpp maps SDL key events for the Controls page's keyboard rows, which Android does not show.
ImGuiKey ImGui_ImplSDL3_KeyEventToImGuiKey(SDL_Keycode, SDL_Scancode) {
    return ImGuiKey_None;
}

namespace {

constexpr float kPhoneWidthDp = 411.0f; // until the activity reports the density
// The system's font size, bounded to what the launcher's rows hold.
constexpr float kLeastFontScale = 0.85f;
constexpr float kMostFontScale = 1.3f;
constexpr float kKeyboardMargin = 12.0f;
constexpr size_t kMaxQueuedText = 16;

struct Input {
    enum Type { kFinger, kText, kKey, kBack, kFocus, kHideKeyboard };
    explicit Input(Type kind) : type(kind) {}
    Type type;
    DcpTouchPointer::Phase phase = DcpTouchPointer::Phase::kDown;
    bool first = false; // the gesture's first finger: no other can still be down
    int64_t finger = 0;
    float x = 0.0f, y = 0.0f;
    std::string text;
    ImGuiKey key = ImGuiKey_None;
    bool focused = true;
};

struct Shared {
    std::mutex lock;
    std::condition_variable changed;
    ANativeWindow* pending = nullptr; // the activity's surface, taken by the launcher thread
    bool window_changed = false;
    bool window_taken = true;
    bool running = false;
    bool quit = false;
    bool wants_text = false;
    int android_action = 0; // sos::AndroidAction, taken by the activity's poll
    sos::AndroidPick pick;
    std::deque<std::string> links;           // trg::OpenUrl, taken by the activity's poll
    std::deque<std::string> copies;          // ImGui::SetClipboardText, taken by the activity's poll
    std::deque<std::string> driver_commands; // sos::SendDriverCommand, taken by the activity's poll
    sos::DriverAnswer driver_answer;
    bool cancel_pick = false;
    std::string folder_copy; // CopyAndroidFolder's root, taken by the activity's poll
    bool folder_copy_asked = false;
    std::string volumes; // the activity's listing
    uint64_t volumes_serial = 0;
    bool refresh_volumes = false;
    bool busy = false;
    int keyboard_covers = 0;
    float density = 0.0f;
    float font_scale = 1.0f;
    std::deque<Input> input;
};
Shared g;

struct Gl {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLConfig config = nullptr;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface idle = EGL_NO_SURFACE; // 1x1, current while there is no window
    EGLSurface surface = EGL_NO_SURFACE;
    ANativeWindow* window = nullptr;
    int width = 0, height = 0;
    std::vector<GLuint> textures;
    DcpTouchPointer::Finger finger;
    double last_frame = 0.0;
    float density = 0.0f;
    // The edited line's bottom (ImGui's IME data, logical units) and how far the frame is moved up to show it.
    bool caret_shown = false;
    float caret_bottom = 0.0f;
    float pan = 0.0f;
    bool drop_text_focus = false;
    // Logged as the launcher closes, to tell a lost touch from a touch never received.
    uint32_t downs = 0, lifts = 0, cancels = 0, stale = 0, ignored = 0;
};
Gl gl;

int64_t NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

double Seconds() {
    return static_cast<double>(NowNs()) / 1e9;
}

// One ImGui unit is one dp, so the launcher's sizes are Android's own in either orientation. The system keyboard
// overlaps the surface and never changes the scale.
float Scale() {
    if (gl.density > 0.0f) return gl.density;
    if (gl.width <= 0 || gl.height <= 0) return 1.0f;
    return std::max(1.0f, std::min(gl.width, gl.height) / kPhoneWidthDp);
}

void KeepImeData(ImGuiContext*, ImGuiViewport*, ImGuiPlatformImeData* data) {
    gl.caret_shown = data->WantVisible;
    gl.caret_bottom = data->InputPos.y + data->InputLineHeight;
}

// The activity owns the system clipboard; ImGui's own copy still serves a paste inside the launcher.
void (*imgui_set_clipboard)(ImGuiContext*, const char*) = nullptr;
void CopyToSystem(ImGuiContext* context, const char* text) {
    if (imgui_set_clipboard) imgui_set_clipboard(context, text);
    if (!text || !*text) return;
    std::scoped_lock lock(g.lock);
    g.copies.assign(1, text);
}

// Logical units the frame moves up so the edited line sits above the keyboard; 0 without one.
float KeyboardPan(int covers, float scale) {
    if (covers <= 0 || !gl.caret_shown || gl.height <= 0) return 0.0f;
    const float visible = (gl.height - covers) / scale;
    return std::clamp(gl.caret_bottom + kKeyboardMargin - visible, 0.0f, covers / scale);
}

void DropSurface() {
    if (gl.surface != EGL_NO_SURFACE) {
        eglMakeCurrent(gl.display, gl.idle, gl.idle, gl.context);
        eglDestroySurface(gl.display, gl.surface);
        gl.surface = EGL_NO_SURFACE;
    }
    if (gl.window) {
        ANativeWindow_release(gl.window);
        gl.window = nullptr;
    }
    gl.width = gl.height = 0;
}

// Launcher thread: takes the surface the activity last handed over. The activity waits for this before its
// surfaceDestroyed returns, since the window must not be drawn to afterwards.
void TakeWindow() {
    std::unique_lock lock(g.lock);
    if (!g.window_changed) return;
    DropSurface();
    gl.window = g.pending;
    g.pending = nullptr;
    g.window_changed = false;
    g.window_taken = true;
    lock.unlock();
    g.changed.notify_all();
    if (!gl.window) return;
    gl.surface = eglCreateWindowSurface(gl.display, gl.config, gl.window, nullptr);
    if (gl.surface == EGL_NO_SURFACE || !eglMakeCurrent(gl.display, gl.surface, gl.surface, gl.context)) {
        dcp_log("launcher: no EGL window surface (error %#x)", eglGetError());
        DropSurface();
        return;
    }
    eglSwapInterval(gl.display, 1);
    eglQuerySurface(gl.display, gl.surface, EGL_WIDTH, &gl.width);
    eglQuerySurface(gl.display, gl.surface, EGL_HEIGHT, &gl.height);
    dcp_log("launcher: surface %dx%d, scale %.2f", gl.width, gl.height, Scale());
}

bool OpenGl(std::string& failure) {
    gl.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (gl.display == EGL_NO_DISPLAY || !eglInitialize(gl.display, nullptr, nullptr)) {
        failure = "EGL is not available.";
        return false;
    }
    const EGLint config_attributes[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE,
                                        EGL_WINDOW_BIT | EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                                        EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLint count = 0;
    if (!eglChooseConfig(gl.display, config_attributes, &gl.config, 1, &count) || count < 1) {
        failure = "No OpenGL ES 3 configuration for the launcher.";
        return false;
    }
    const EGLint context_attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    gl.context = eglCreateContext(gl.display, gl.config, EGL_NO_CONTEXT, context_attributes);
    const EGLint idle_attributes[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    gl.idle = gl.context != EGL_NO_CONTEXT ? eglCreatePbufferSurface(gl.display, gl.config, idle_attributes)
                                           : EGL_NO_SURFACE;
    if (gl.idle == EGL_NO_SURFACE || !eglMakeCurrent(gl.display, gl.idle, gl.idle, gl.context)) {
        failure = "The launcher could not create its OpenGL ES 3 context.";
        return false;
    }
    return true;
}

void CloseGl() {
    if (gl.display == EGL_NO_DISPLAY) return;
    DropSurface();
    eglMakeCurrent(gl.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (gl.idle != EGL_NO_SURFACE) eglDestroySurface(gl.display, gl.idle);
    if (gl.context != EGL_NO_CONTEXT) eglDestroyContext(gl.display, gl.context);
    eglTerminate(gl.display);
    gl = Gl {};
}

void Feed(const Input& in) {
    ImGuiIO& io = ImGui::GetIO();
    switch (in.type) {
    case Input::kFinger: {
        // A finger whose lift never arrived (the surface or the focus went away first) would block every later touch.
        if (in.first && gl.finger.down) {
            ++gl.stale;
            DcpTouchPointer::Handle(gl.finger, io, DcpTouchPointer::Phase::kCanceled, gl.finger.id, gl.finger.x, gl.finger.y);
        }
        if (in.phase == DcpTouchPointer::Phase::kDown ? gl.finger.down : !DcpTouchPointer::Owns(gl.finger, in.finger)) {
            ++gl.ignored;
            return;
        }
        gl.downs += in.phase == DcpTouchPointer::Phase::kDown;
        gl.lifts += in.phase == DcpTouchPointer::Phase::kUp;
        gl.cancels += in.phase == DcpTouchPointer::Phase::kCanceled;
        // The finger touches the frame as it was drawn, moved up by the pan.
        const float y = io.DisplaySize.y > 0.0f ? in.y + gl.pan / io.DisplaySize.y : in.y;
        DcpTouchPointer::Handle(gl.finger, io, in.phase, in.finger, in.x, y);
        return;
    }
    case Input::kText: io.AddInputCharactersUTF8(in.text.c_str()); return;
    case Input::kKey:
        io.AddKeyEvent(in.key, true);
        io.AddKeyEvent(in.key, false);
        return;
    case Input::kBack:
        io.AddKeyEvent(ImGuiKey_Escape, true);
        io.AddKeyEvent(ImGuiKey_Escape, false);
        return;
    case Input::kFocus:
        if (!in.focused && gl.finger.down) {
            ++gl.cancels;
            DcpTouchPointer::Handle(gl.finger, io, DcpTouchPointer::Phase::kCanceled, gl.finger.id, gl.finger.x, gl.finger.y);
        }
        io.AddFocusEvent(in.focused);
        return;
    case Input::kHideKeyboard: gl.drop_text_focus = true; return;
    }
}

sos::InputKind KindOf(const Input& in) {
    switch (in.type) {
    case Input::kFinger: return in.phase == DcpTouchPointer::Phase::kDown ? sos::InputKind::kTouch : sos::InputKind::kNone;
    case Input::kText: return sos::InputKind::kKeyboard;
    case Input::kKey: return in.key >= ImGuiKey_GamepadStart ? sos::InputKind::kGamepad : sos::InputKind::kKeyboard;
    case Input::kBack:
    case Input::kFocus:
    case Input::kHideKeyboard: break;
    }
    return sos::InputKind::kNone;
}

void Queue(Input in) {
    {
        std::scoped_lock lock(g.lock);
        if (!g.running) return;
        g.input.push_back(std::move(in));
    }
    g.changed.notify_all();
}

// Printable ASCII only, for the activity's Intent and logs.
std::string Bounded(const std::string& text) {
    std::string out = text.substr(0, SOS_LAUNCHER_ANDROID_TEXT_MAX);
    for (char& c : out) {
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7e) c = '?';
    }
    return out;
}

int Take(std::deque<std::string>& queue, char* out, size_t size) {
    std::scoped_lock lock(g.lock);
    if (queue.empty() || !out || queue.front().size() >= size) return 0;
    std::memcpy(out, queue.front().c_str(), queue.front().size() + 1);
    queue.pop_front();
    return 1;
}

std::string Text(const char* text) {
    return text ? std::string(text) : std::string();
}

} // namespace

namespace sos {

void RequestAndroidAction(AndroidAction action) {
    std::scoped_lock lock(g.lock);
    g.android_action = static_cast<int>(action);
    if (action == AndroidAction::kImportPackage || action == AndroidAction::kImportFolder) g.cancel_pick = false;
}

AndroidPick TakeAndroidPick() {
    std::scoped_lock lock(g.lock);
    AndroidPick pick = g.pick;
    if (pick.state != AndroidPick::State::kCopying) g.pick = AndroidPick {};
    return pick;
}

void CancelAndroidPick() {
    std::scoped_lock lock(g.lock);
    g.cancel_pick = true;
}

void CopyAndroidFolder(const std::string& root) {
    std::scoped_lock lock(g.lock);
    g.folder_copy = root;
    g.folder_copy_asked = true;
    if (!root.empty()) g.cancel_pick = false;
}

std::string AndroidVolumes(uint64_t* serial) {
    std::scoped_lock lock(g.lock);
    if (serial) *serial = g.volumes_serial;
    return g.volumes;
}

void RefreshAndroidVolumes() {
    std::scoped_lock lock(g.lock);
    g.refresh_volumes = true;
}

void SetAndroidBusy(bool busy) {
    std::scoped_lock lock(g.lock);
    g.busy = busy;
}

void SendDriverCommand(const std::string& command) {
    std::scoped_lock lock(g.lock);
    if (g.driver_commands.size() < kMaxQueuedText) g.driver_commands.push_back(Bounded(command));
}

DriverAnswer TakeDriverAnswer() {
    std::scoped_lock lock(g.lock);
    DriverAnswer answer = std::move(g.driver_answer);
    g.driver_answer = DriverAnswer {};
    return answer;
}

AndroidDriverFacts AndroidDriverPolicyFacts() {
    dcp_driver_device device {};
    dcp_vulkan_driver_device(&device);
    char next[1024] = "";
    dcp_vulkan_driver_identity(next, sizeof(next));
    AndroidDriverFacts facts;
    facts.api_level = device.api_level;
    facts.kgsl = device.kgsl != 0;
    facts.chip_id = device.chip_id;
    facts.mali = device.mali != 0;
    facts.drm_render_node = device.drm_render_node != 0;
    facts.hooks_ready = device.hooks_ready != 0;
    facts.page_size = static_cast<int>(device.page_size);
    facts.gpu_vendor_id = device.gpu_vendor_id;
    facts.gpu_device_id = device.gpu_device_id;
    facts.gpu_name = device.gpu_name;
    facts.next = next;
    // The launcher's own context is current on this thread and comes from the system's OpenGL ES driver.
    if (const GLubyte* renderer = glGetString(GL_RENDERER)) facts.gl_renderer = reinterpret_cast<const char*>(renderer);
    char release[PROP_VALUE_MAX] = "";
    __system_property_get("ro.build.version.release", release);
    facts.android_release = release;
    return facts;
}

float AndroidDisplayDensity() {
    std::scoped_lock lock(g.lock);
    return g.density;
}

bool LauncherHost::Open(const HostOptions& options) {
    hidden_ = options.hidden;
    std::string failure;
    if (!OpenGl(failure)) {
        dcp_log("launcher: %s", failure.c_str());
        CloseGl();
        return false;
    }
    imgui_ = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    ImGui::GetPlatformIO().Platform_SetImeDataFn = KeepImeData;
    imgui_set_clipboard = ImGui::GetPlatformIO().Platform_SetClipboardTextFn;
    ImGui::GetPlatformIO().Platform_SetClipboardTextFn = CopyToSystem;
    if (!ImGui_ImplOpenGL3_Init("#version 300 es")) {
        dcp_log("launcher: the OpenGL ES 3 renderer did not start");
        Close();
        return false;
    }
    Reach(StartupStage::kRendererReady);
    TakeWindow();
    return true;
}

void LauncherHost::Show() {
    Reach(StartupStage::kShown);
}

void LauncherHost::Reach(StartupStage stage) {
    if (startup_.Reach(stage, NowNs())) sos_startup_phase(StartupStagePhase(stage));
}

void LauncherHost::Close() {
    if (imgui_) {
        dcp_log("launcher: touches down %u, lifted %u, canceled %u, stale released %u, ignored %u", gl.downs, gl.lifts,
                gl.cancels, gl.stale, gl.ignored);
        for (GLuint texture : gl.textures) glDeleteTextures(1, &texture);
        gl.textures.clear();
        ImGui_ImplOpenGL3_Shutdown();
        ImGui::DestroyContext(imgui_);
        imgui_ = nullptr;
    }
    CloseGl();
}

bool LauncherHost::WaitForFrame() {
    for (;;) {
        TakeWindow();
        std::deque<Input> input;
        {
            std::unique_lock lock(g.lock);
            if (g.quit) return false;
            if (gl.surface == EGL_NO_SURFACE && !g.window_changed) {
                g.changed.wait_for(lock, std::chrono::milliseconds(250));
                continue;
            }
            input.swap(g.input);
        }
        for (const Input& in : input) {
            if (const InputKind kind = KindOf(in); kind != InputKind::kNone) input_.Note("input", {}, kind);
            Feed(in);
        }
        if (gl.surface != EGL_NO_SURFACE) break;
    }
    const LoopStep step = loop_.Next(NowNs(), false);
    if (step.kind == StepKind::kSleep && step.wait_ns > 0) {
        const timespec pause {static_cast<time_t>(step.wait_ns / 1000000000), static_cast<long>(step.wait_ns % 1000000000)};
        nanosleep(&pause, nullptr);
    }
    return true;
}

void LauncherHost::BeginFrame() {
    ImGuiIO& io = ImGui::GetIO();
    int covers = 0;
    float font_scale = 1.0f;
    {
        std::scoped_lock lock(g.lock);
        covers = g.keyboard_covers;
        gl.density = g.density;
        font_scale = g.font_scale;
    }
    ImGui::GetStyle().FontScaleMain = std::clamp(font_scale, kLeastFontScale, kMostFontScale);
    const float scale = Scale();
    gl.pan = KeyboardPan(covers, scale);
    io.DisplaySize = ImVec2(gl.width / scale, gl.height / scale);
    io.DisplayFramebufferScale = ImVec2(scale, scale);
    const double now = Seconds();
    io.DeltaTime = gl.last_frame > 0.0 && now > gl.last_frame ? static_cast<float>(now - gl.last_frame) : 1.0f / 60.0f;
    gl.last_frame = now;
    ImGui_ImplOpenGL3_NewFrame();
    ImGui::NewFrame();
    // Hiding the keyboard ends the edit without Escape, which would revert the field: what was typed stays.
    if (gl.drop_text_focus) {
        gl.drop_text_focus = false;
        if (ImGui::GetActiveID() != 0 && io.WantTextInput) ImGui::ClearActiveID();
    }
    DcpTouchPointer::Frame(gl.finger, io);
}

void LauncherHost::EndFrame(const ImVec4& clear, const char*) {
    ImGui::Render();
    {
        std::scoped_lock lock(g.lock);
        g.wants_text = ImGui::GetIO().WantTextInput;
    }
    if (gl.surface == EGL_NO_SURFACE) return;
    glViewport(0, 0, gl.width, gl.height);
    glClearColor(clear.x, clear.y, clear.z, clear.w);
    glClear(GL_COLOR_BUFFER_BIT);
    ImDrawData* draw = ImGui::GetDrawData();
    if (draw) draw->DisplayPos.y += gl.pan;
    ImGui_ImplOpenGL3_RenderDrawData(draw);
    if (!eglSwapBuffers(gl.display, gl.surface)) {
        dcp_log("launcher: present failed (error %#x); waiting for a new surface", eglGetError());
        DropSurface();
        return;
    }
    if (!first_present_) {
        first_present_ = true;
        Reach(StartupStage::kFirstFramePresented);
    }
}

bool LauncherHost::Fullscreen() const {
    return true;
}

void LauncherHost::SetFullscreen(bool) {}

std::optional<WindowState> LauncherHost::State() const {
    return std::nullopt;
}

ImTextureID LauncherHost::CreateTexture(const uint8_t* rgba, int width, int height) {
    if (!rgba || width <= 0 || height <= 0) return ImTextureID {};
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    gl.textures.push_back(texture);
    return static_cast<ImTextureID>(texture);
}

void LauncherHost::DestroyTexture(ImTextureID texture) {
    const GLuint id = static_cast<GLuint>(texture);
    for (auto it = gl.textures.begin(); it != gl.textures.end(); ++it) {
        if (*it == id) {
            glDeleteTextures(1, &id);
            gl.textures.erase(it);
            return;
        }
    }
}

} // namespace sos

// The launcher's one external-link seam; the activity opens the address (ACTION_VIEW) on its own thread.
void trg::OpenUrl(const std::string& url) {
    std::scoped_lock lock(g.lock);
    if (g.links.size() < kMaxQueuedText) g.links.push_back(Bounded(url));
}

extern "C" {

int sos_launcher_android_run(const char* game_dir, const char* base_dir) {
    const std::string game_path = Text(game_dir), base_path = Text(base_dir);
    if (game_path.empty()) return -1;
    // A recreated activity starts its launcher while the last one still closes; both draw through the same globals.
    static std::mutex one_launcher;
    const std::scoped_lock running(one_launcher);
    setenv("SOS_ANDROID_BASE_PATH", (base_path + "/").c_str(), 1);
    setenv(sos::kGameLockVariable, (game_path + "/" DCP_GAME_USER_DIR "/.game-running").c_str(), 1);

    namespace storage = sos::android::storage;
    std::vector<storage::Volume> volumes;
    {
        std::scoped_lock lock(g.lock);
        volumes = storage::ParseVolumes(g.volumes);
    }
    const storage::Location location =
        storage::Refresh(game_path, volumes, [](const std::string& line) { dcp_log("%s", line.c_str()); });
    const sos::GameRoots roots = storage::RootsFor(location);
    if (location.available() && !sos::FinishInterruptedInstalls(roots)) {
        dcp_log("an interrupted game installation could not be put back yet");
    }
    DcpActiveGame active {};
    const bool installed = location.available() && dcp_game_active_info(game_path.c_str(), &active) == 0;
    const std::string user_dir = game_path + "/" DCP_GAME_USER_DIR;
    const std::string logs = game_path + "/../logs";
    // Without a prepared build the paths only name the Game Storage roots the Play page installs into.
    const std::string app0 = installed ? active.app0 : (roots.prepared / "none").string();
    const std::string image_dir = installed ? active.image_dir : (roots.image / "none").string();
    SosLauncherConfig config {};
    config.app0 = app0.c_str();
    config.image_dir = image_dir.c_str();
    config.user_dir = user_dir.c_str();
    config.logs_dir = logs.c_str();
    const std::string running_log = Text(dcp_log_path());
    config.log_file = running_log.empty() ? nullptr : running_log.c_str();
    config.force_show = 1;
    {
        std::scoped_lock lock(g.lock);
        g.running = true;
        g.quit = false;
        g.android_action = 0;
        g.input.clear();
    }
    dcp_log("launcher: opening (%s)", installed ? active.build_label : "no game installed");
    const SosLauncherResult result = sos_launcher_run(&config);
    {
        std::scoped_lock lock(g.lock);
        g.running = false;
        g.input.clear();
    }
    g.changed.notify_all();
    dcp_log("launcher: closed (%s)", sos_launcher_result_name(result));
    return result == SOS_LAUNCHER_PLAY || result == SOS_LAUNCHER_GAME_STARTED ? 1 : result == SOS_LAUNCHER_QUIT ? 0 : -1;
}

int sos_launcher_android_surface(ANativeWindow* window) {
    std::unique_lock lock(g.lock);
    if (g.pending) ANativeWindow_release(g.pending);
    g.pending = window;
    g.window_changed = true;
    g.window_taken = false;
    g.changed.notify_all();
    if (!g.running) return 1;
    return g.changed.wait_for(lock, std::chrono::seconds(2), [] { return g.window_taken || !g.running; }) ? 1 : 0;
}

void sos_launcher_android_touch(int action, int finger, float x, float y) {
    if (action < 0 || action > 4) return;
    Input in {Input::kFinger};
    in.first = action == 4;
    in.phase = in.first ? DcpTouchPointer::Phase::kDown : static_cast<DcpTouchPointer::Phase>(action);
    in.finger = finger;
    in.x = x;
    in.y = y;
    Queue(std::move(in));
}

void sos_launcher_android_text(const char* utf8) {
    if (!utf8 || !*utf8) return;
    Input in {Input::kText};
    in.text = utf8;
    Queue(std::move(in));
}

void sos_launcher_android_key(int key) {
    static constexpr ImGuiKey kKeys[] = {
        ImGuiKey_Backspace,       ImGuiKey_Enter,            ImGuiKey_Delete,          ImGuiKey_LeftArrow,
        ImGuiKey_RightArrow,      ImGuiKey_Tab,              ImGuiKey_GamepadDpadUp,   ImGuiKey_GamepadDpadDown,
        ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight,
        ImGuiKey_GamepadL1,       ImGuiKey_GamepadR1,        ImGuiKey_GamepadFaceLeft, ImGuiKey_GamepadFaceUp,
        ImGuiKey_GamepadStart,    ImGuiKey_GamepadL3,        ImGuiKey_GamepadR3};
    if (key < 0 || key >= static_cast<int>(sizeof(kKeys) / sizeof(*kKeys))) return;
    Input in {Input::kKey};
    in.key = kKeys[key];
    Queue(std::move(in));
}

void sos_launcher_android_back(void) {
    Queue(Input {Input::kBack});
}

void sos_launcher_android_focus(int focused) {
    Input in {Input::kFocus};
    in.focused = focused != 0;
    Queue(std::move(in));
}

void sos_launcher_android_quit(void) {
    {
        std::scoped_lock lock(g.lock);
        g.quit = true;
    }
    g.changed.notify_all();
}

int sos_launcher_android_wants_text(void) {
    std::scoped_lock lock(g.lock);
    return g.running && g.wants_text ? 1 : 0;
}

void sos_launcher_android_hide_keyboard(void) {
    {
        std::scoped_lock lock(g.lock);
        g.wants_text = false;
    }
    Queue(Input {Input::kHideKeyboard});
}

int sos_launcher_android_action(void) {
    std::scoped_lock lock(g.lock);
    const int action = g.running ? g.android_action : 0;
    g.android_action = 0;
    return action;
}

int sos_launcher_android_take_link(char* out, size_t size) {
    return Take(g.links, out, size);
}

int sos_launcher_android_take_copy(char* out, size_t size) {
    return Take(g.copies, out, size);
}

int sos_launcher_android_take_driver_command(char* out, size_t size) {
    return Take(g.driver_commands, out, size);
}

void sos_launcher_android_driver_result(int ok, const char* message, const char* catalog) {
    std::scoped_lock lock(g.lock);
    g.driver_answer.ready = true;
    g.driver_answer.ok = ok != 0;
    g.driver_answer.message = Text(message);
    if (catalog && *catalog) g.driver_answer.catalog = catalog;
}

void sos_launcher_android_pick_package(int fd) {
    std::scoped_lock lock(g.lock);
    if (g.pick.fd >= 0) close(g.pick.fd);
    g.pick = sos::AndroidPick {};
    g.pick.state = sos::AndroidPick::State::kPackage;
    g.pick.fd = fd;
}

void sos_launcher_android_pick_folder(const char* path) {
    std::scoped_lock lock(g.lock);
    if (g.pick.fd >= 0) close(g.pick.fd);
    g.pick = sos::AndroidPick {};
    g.pick.state = sos::AndroidPick::State::kFolder;
    g.pick.path = Text(path);
}

void sos_launcher_android_pick_folder_scanned(const uint8_t* sfo, size_t sfo_size, int64_t payload, int64_t largest) {
    std::scoped_lock lock(g.lock);
    if (g.pick.fd >= 0) close(g.pick.fd);
    g.pick = sos::AndroidPick {};
    g.pick.state = sos::AndroidPick::State::kFolderScanned;
    if (sfo && sfo_size) g.pick.sfo.assign(reinterpret_cast<const char*>(sfo), sfo_size);
    g.pick.payload = static_cast<uint64_t>(std::max<int64_t>(payload, 0));
    g.pick.largest = static_cast<uint64_t>(std::max<int64_t>(largest, 0));
}

void sos_launcher_android_volumes(const char* listing) {
    std::string text = Text(listing);
    std::scoped_lock lock(g.lock);
    if (text == g.volumes && g.volumes_serial) return;
    g.volumes = std::move(text);
    ++g.volumes_serial;
}

int sos_launcher_android_take_storage_request(char* out, size_t size) {
    std::scoped_lock lock(g.lock);
    std::string request;
    if (g.folder_copy_asked) {
        request = g.folder_copy.empty() ? std::string("forget") : "copy\t" + g.folder_copy;
    } else if (g.refresh_volumes) {
        request = "volumes";
    }
    if (request.empty() || !out || request.size() >= size) return 0;
    std::memcpy(out, request.c_str(), request.size() + 1);
    if (g.folder_copy_asked) {
        g.folder_copy_asked = false;
    } else {
        g.refresh_volumes = false;
    }
    return 1;
}

int sos_launcher_android_busy(void) {
    std::scoped_lock lock(g.lock);
    return g.running && g.busy ? 1 : 0;
}

void sos_launcher_android_pick_progress(int64_t done, int64_t total) {
    std::scoped_lock lock(g.lock);
    g.pick.state = sos::AndroidPick::State::kCopying;
    g.pick.done = static_cast<uint64_t>(std::max<int64_t>(done, 0));
    g.pick.total = static_cast<uint64_t>(std::max<int64_t>(total, 0));
}

void sos_launcher_android_pick_ended(int cancelled, const char* detail) {
    std::scoped_lock lock(g.lock);
    if (g.pick.fd >= 0) close(g.pick.fd);
    g.pick = sos::AndroidPick {};
    g.pick.state = cancelled ? sos::AndroidPick::State::kCancelled : sos::AndroidPick::State::kFailed;
    g.pick.detail = Text(detail);
}

int sos_launcher_android_pick_cancel_requested(void) {
    std::scoped_lock lock(g.lock);
    const bool cancel = g.cancel_pick;
    g.cancel_pick = false;
    return cancel ? 1 : 0;
}

void sos_launcher_android_layout(int keyboard_covers, float density, float font_scale) {
    {
        std::scoped_lock lock(g.lock);
        g.keyboard_covers = std::max(0, keyboard_covers);
        g.density = density > 0.0f && density < 16.0f ? density : 0.0f;
        g.font_scale = font_scale > 0.0f && font_scale < 8.0f ? font_scale : 1.0f;
    }
    g.changed.notify_all();
}

} // extern "C"
