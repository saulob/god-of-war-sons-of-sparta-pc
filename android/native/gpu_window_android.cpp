// SPDX-License-Identifier: GPL-2.0-or-later
// The video core's window on Android: the surface of GameActivity, published through game_surface.h. It takes the
// place of gpu/shim/window.cpp; the swapchain, presenter and VideoOut are the desktop ones. Its thread feeds the
// desktop overlay (online menu, cheat menu, dialogs) the SDL events window.cpp would: each local player's buttons as
// gamepad events, the activity's touches and menu keys.
#include <SDL3/SDL_events.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "dcp_adpf.h"
#include "dcp_android_log.h"
#include "dcp_background.h"
#include "dcp_overlay.h"
#include "dcp_pad_buttons.h"
#include "dcp_settings.h"
#include "dcpgpu.h"
#include "game_boot.h"
#include "game_surface.h"
#include "runtime.h"
#include "runtime_pad_android.h"
#include "sdl_window.h"
#include "sos_input_focus.h"

namespace {

constexpr int kPlayers = 4;

struct ButtonMap {
    uint32_t bit;
    SDL_GamepadButton button;
};

// The PS4 touchpad click is the desktop's Back (View) button, as the on-screen Share and an Android gamepad's Select.
constexpr ButtonMap kButtons[] = {
    {BTN_CROSS, SDL_GAMEPAD_BUTTON_SOUTH},          {BTN_CIRCLE, SDL_GAMEPAD_BUTTON_EAST},
    {BTN_SQUARE, SDL_GAMEPAD_BUTTON_WEST},          {BTN_TRIANGLE, SDL_GAMEPAD_BUTTON_NORTH},
    {BTN_UP, SDL_GAMEPAD_BUTTON_DPAD_UP},           {BTN_DOWN, SDL_GAMEPAD_BUTTON_DPAD_DOWN},
    {BTN_LEFT, SDL_GAMEPAD_BUTTON_DPAD_LEFT},       {BTN_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
    {BTN_L1, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},     {BTN_R1, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
    {BTN_L3, SDL_GAMEPAD_BUTTON_LEFT_STICK},        {BTN_R3, SDL_GAMEPAD_BUTTON_RIGHT_STICK},
    {BTN_OPTIONS, SDL_GAMEPAD_BUTTON_START},        {BTN_TOUCHPAD, SDL_GAMEPAD_BUTTON_BACK},
};

std::atomic<std::uint32_t> input_focus{0};

std::mutex ui_mutex;
std::vector<SDL_Event> ui_events; // from the activity's threads, handled on the window thread

void Queue(const SDL_Event& event) {
    std::scoped_lock lock{ui_mutex};
    if (ui_events.size() < 256) ui_events.push_back(event);
}

// The game's text dialog through the Android keyboard: the window thread asks, the activity answers.
std::mutex ime_mutex;
struct TextRequest {
    bool pending = false, shown = false;
    int state = 0; // 0 typing, 1 confirmed, 2 cancelled
    std::string prompt, text;
} ime;

int16_t Axis(uint8_t value) {
    return static_cast<int16_t>(std::clamp((int(value) - 128) * 256, -32768, 32767));
}

void Send(int player, SDL_EventType type, SDL_GamepadButton button) {
    SDL_Event event{};
    event.type = type;
    event.gbutton.which = static_cast<SDL_JoystickID>(player);
    event.gbutton.button = static_cast<Uint8>(button);
    event.gbutton.down = type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
    DcpOverlay::HandleEvent(event);
}

void SendAxis(int player, SDL_GamepadAxis axis, uint8_t value) {
    SDL_Event event{};
    event.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
    event.gaxis.which = static_cast<SDL_JoystickID>(player);
    event.gaxis.axis = static_cast<Uint8>(axis);
    event.gaxis.value = Axis(value);
    DcpOverlay::HandleEvent(event);
}

struct PolledPad {
    uint32_t buttons = 0;
    uint8_t x = 128, y = 128;
};

// Window thread. Each player as one gamepad: what changed since the last poll becomes button and left-stick events, as
// SDL reports every controller on the desktop; the overlay's online-menu chord reads them.
void PollPlayer(int player) {
    static PolledPad polled[kPlayers];
    auto& [last_buttons, last_x, last_y] = polled[player - 1];
    uint32_t buttons = 0;
    uint8_t x = 128, y = 128;
    runtime_pad_android_menu_state(player, &buttons, &x, &y);
    for (const ButtonMap& map : kButtons) {
        const bool down = (buttons & map.bit) != 0;
        if (down != ((last_buttons & map.bit) != 0))
            Send(player, down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP, map.button);
    }
    if (x != last_x) SendAxis(player, SDL_GAMEPAD_AXIS_LEFTX, x);
    if (y != last_y) SendAxis(player, SDL_GAMEPAD_AXIS_LEFTY, y);
    last_buttons = buttons;
    last_x = x;
    last_y = y;
}

} // namespace

namespace Frontend {

WindowSDL::WindowSDL(s32 width_, s32 height_, const char*, GraphicsApi) : width{width_}, height{height_} {
    window_info.type = WindowSystemType::Android;
    PollEvents();
    dcp_log("game surface: renderer window %dx%d", GetWidth(), GetHeight());
}

WindowSDL::~WindowSDL() {
    dcp_game_surface_unbind();
}

WindowSystemInfo WindowSDL::GetWindowInfo() const {
    WindowSystemInfo info = window_info;
    info.render_surface = dcp_game_surface_bind();
    return info;
}

u32 WindowSDL::SurfaceGeneration() const {
    return dcp_game_surface_generation();
}

void WindowSDL::UnbindSurface() const {
    dcp_game_surface_unbind();
}

// The activity destroys its surface whenever the game screen leaves the foreground, also before the first swapchain:
// Vulkan must never be handed a null ANativeWindow.
bool WindowSDL::WaitForSurface() const {
    if (dcp_game_surface_wait(0, nullptr)) return true;
    dcp_log("game surface: none while the game screen is away; the video core waits for it");
    while (!dcp_game_surface_wait(250, nullptr)) {
        if (runtime_is_cancelled()) {
            dcp_log("game surface: the boot stopped while the video core waited for the surface");
            return false;
        }
    }
    dcp_log("game surface: published again; creating the Vulkan surface");
    return true;
}

bool WindowSDL::PollEvents() {
    int w = 0, h = 0;
    dcp_game_surface_size(&w, &h);
    if (w > 0 && h > 0) {
        width.store(w, std::memory_order_relaxed);
        height.store(h, std::memory_order_relaxed);
    }
    DcpPresent::WindowVisibility next;
    next.hidden = dcp_game_surface_hidden() != 0;
    visibility_bits.store(next.Pack(), std::memory_order_relaxed);
    std::vector<SDL_Event> events;
    {
        std::scoped_lock lock{ui_mutex};
        events.swap(ui_events);
    }
    for (const SDL_Event& event : events) DcpOverlay::HandleEvent(event);
    for (int player = 1; player <= kPlayers; ++player) PollPlayer(player);
    // A close request stops the boot after any save, as the game screen's own stop does; the desktop ends the process.
    if (close_requested.load() && dcp_game_boot_request_exit()) dcp_log("game surface: close requested (Exit Game)");
    return true;
}

void WindowSDL::BeginTextInput(const std::string& initial, const std::string& prompt) {
    std::scoped_lock lock{ime_mutex};
    ime = {true, false, 0, prompt, initial};
    dcp_log("game surface: text entry \"%s\" opens the Android keyboard", prompt.c_str());
}

int WindowSDL::PollTextInput(std::string& out) {
    std::scoped_lock lock{ime_mutex};
    out = ime.text;
    if (ime.state != 0) ime.pending = false;
    return ime.state;
}

} // namespace Frontend

extern "C" {

uint32_t dcpgpu_input_focus(void) {
    return input_focus.load(std::memory_order_acquire);
}

int dcpgpu_display_size(int, int *width, int *height) {
    *width = *height = 0;
    dcp_game_surface_size(width, height);
    return *width > 0 && *height > 0;
}

void dcp_game_set_input_focus(int focused) {
    SosInputFocus::Set(input_focus, focused != 0);
}

// The desktop returns Gamescope's touch mode here; Android owns the screen, so what must not outlive the game is the
// input still held on the on-screen controls, the touch surface and the gamepads.
void dcpgpu_touch_release(void) {
    runtime_pad_android_release();
}

void dcp_game_set_background(int background) {
    DcpBackground::must_run.store(dcp_game_background_blocked, std::memory_order_release);
    DcpBackground::background.store(background != 0, std::memory_order_release);
    dcp_adpf_set_background(background);
    dcp_log("game screen: %s", background ? "in the background; offline play waits, online play keeps running"
                                          : "back in the foreground");
}

void dcp_game_set_safe_area(int left, int top, int right, int bottom, int width, int height) {
    static std::mutex mutex;
    static int last[6] = {-1, -1, -1, -1, -1, -1};
    const int now[6] = {left, top, right, bottom, width, height};
    {
        std::scoped_lock lock{mutex};
        if (std::equal(now, now + 6, last)) return;
        std::copy(now, now + 6, last);
    }
    DcpOverlay::SetSafeArea(float(left), float(top), float(right), float(bottom), float(width), float(height));
    dcp_log("game screen: safe area %d,%d,%d,%d of %dx%d", left, top, right, bottom, width, height);
}

void dcp_game_ui_finger(int action, int64_t finger, float x, float y) {
    static constexpr SDL_EventType kTypes[] = {SDL_EVENT_FINGER_DOWN, SDL_EVENT_FINGER_MOTION, SDL_EVENT_FINGER_UP,
                                               SDL_EVENT_FINGER_CANCELED};
    if (action < 0 || action > 3) return;
    SDL_Event event{};
    event.type = kTypes[action];
    event.tfinger.fingerID = static_cast<SDL_FingerID>(finger) + 1;
    event.tfinger.x = std::clamp(x, 0.0f, 1.0f);
    event.tfinger.y = std::clamp(y, 0.0f, 1.0f);
    Queue(event);
}

void dcp_game_ui_key(int key) {
    if (key == DCP_GAME_UI_KEY_EXIT_GAME) {
        if (dcpgpu_request_close()) dcp_log("Exit Game: game menu");
        return;
    }
    SDL_Event event{};
    if (key == DCP_GAME_UI_KEY_CHEATS) {
        event.key.scancode = static_cast<SDL_Scancode>(DcpSettings::Get().menu_key.load());
    } else if (key == DCP_GAME_UI_KEY_OPTIONS) {
        event.key.scancode = static_cast<SDL_Scancode>(DcpSettings::Get().online_menu_key.load());
    } else {
        event.key.scancode = SDL_SCANCODE_ESCAPE;
        event.key.key = SDLK_ESCAPE;
    }
    event.type = SDL_EVENT_KEY_DOWN;
    event.key.down = true;
    Queue(event);
    event.type = SDL_EVENT_KEY_UP;
    event.key.down = false;
    Queue(event);
}

int dcp_game_text_request(char* prompt, size_t prompt_size, char* initial, size_t initial_size) {
    std::scoped_lock lock{ime_mutex};
    if (!ime.pending || ime.shown || ime.state != 0) return 0;
    ime.shown = true;
    std::snprintf(prompt, prompt_size, "%s", ime.prompt.c_str());
    std::snprintf(initial, initial_size, "%s", ime.text.c_str());
    return 1;
}

void dcp_game_text_finish(const char* text, int accepted) {
    std::scoped_lock lock{ime_mutex};
    if (!ime.pending || ime.state != 0) return;
    if (accepted && text) ime.text = text;
    ime.state = accepted ? 1 : 2;
}

} // extern "C"
