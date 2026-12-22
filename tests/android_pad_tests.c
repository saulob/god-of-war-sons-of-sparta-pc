/* SPDX-License-Identifier: GPL-2.0-or-later
 * The Android pad adapter through the guest's own imports (scePadInit, scePadOpen, scePadReadState) with the calls the
 * JNI bridge makes; with PAD_DRIVER, the pad behind tests/skip_dialogue_tests.c. */
#include "../android/native/runtime_pad_android.c"
#undef printf

#include <SDL3/SDL.h>
#include <stdarg.h>

#include "pad_driver.h"

#ifndef PAD_DRIVER
static unsigned checks, failures;
#define CHECK(test, what) do { ++checks; if (!(test)) { ++failures; printf("  FAIL %s\n", what); } } while (0)
#endif

static unsigned logged_in = 1;
int runtime_user_player(int32_t user) { return user >= 1 && user <= 4 && (logged_in >> (user - 1) & 1) ? user : 0; }
void runtime_user_login(int player) {
    if (player >= 1 && player <= 4) logged_in |= 1u << (player - 1);
}
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(table[i].name, name)) return (uintptr_t)table[i].function;
    return 0;
}
int dcpgpu_controller_rumble(void) { return 1; }
static uint32_t (*list_input)(void);
void dcpgpu_choice_set_input(uint32_t (*buttons)(void)) { list_input = buttons; }
static int pad_kind = -1;
void sos_pad_kind_publish(int kind) { pad_kind = kind; }

/* What src/sos_keys.c takes from SDL (gpu_sdl_android.cpp on the device). */
int SDL_strcasecmp(const char *a, const char *b) {
    for (; *a && *b; ++a, ++b)
        if ((*a | 0x20) != (*b | 0x20)) break;
    return (*a | 0x20) - (*b | 0x20);
}
size_t SDL_strlcpy(char *out, const char *text, size_t size) { return (size_t)snprintf(out, size, "%s", text); }
const char *SDL_GetScancodeName(SDL_Scancode code) { (void)code; return ""; }
SDL_Scancode SDL_GetScancodeFromName(const char *name) { (void)name; return SDL_SCANCODE_UNKNOWN; }
SDL_GamepadButton SDL_GetGamepadButtonFromString(const char *name) { (void)name; return SDL_GAMEPAD_BUTTON_INVALID; }
const char *SDL_GetGamepadStringForButton(SDL_GamepadButton button) { (void)button; return ""; }
void SDL_free(void *memory) { free(memory); }
static const char *settings_text = "";
void *SDL_LoadFile(const char *path, size_t *size) {
    (void)path;
    *size = strlen(settings_text);
    char *copy = malloc(*size + 1);
    if (copy) memcpy(copy, settings_text, *size + 1);
    return copy;
}
static void save_button(const char *line) {
    settings_text = line;
    runtime_pad_set_settings("sons_of_sparta.ini");
}

typedef ABI int32_t (*PadInit)(void);
typedef ABI int32_t (*PadOpen)(int32_t, int32_t, int32_t, const void *);
typedef ABI int32_t (*PadReadState)(int32_t, PadData *);
typedef ABI int32_t (*PadRead)(int32_t, PadData *, int32_t);
typedef ABI int32_t (*PadInfo)(int32_t, ControllerInfo *);
typedef ABI int32_t (*PadVibration)(int32_t, const uint8_t *);
static PadReadState read_state;
static PadRead read_buffered;
static int32_t handle;

static int open_first_pad(void) {
    const PadInit init = (PadInit)runtime_pad_resolve("scePadInit");
    const PadOpen open_pad = (PadOpen)runtime_pad_resolve("scePadOpen");
    read_state = (PadReadState)runtime_pad_resolve("scePadReadState");
    read_buffered = (PadRead)runtime_pad_resolve("scePadRead");
    if (!init || !open_pad || !read_state || !read_buffered || init() != 0) return 0;
    handle = open_pad(1, 0, 0, NULL);
    return handle == 1;
}

#define GAMEPAD 10
static void connect(int on) {
    const int32_t id = GAMEPAD, number = 1;
    const uint64_t identity = 100;
    runtime_pad_android_devices(&id, &identity, &number, on ? 1 : 0);
}
static void press(uint32_t buttons) { runtime_pad_android_virtual(buttons, 0, -1, -1, -1, -1, 0, 0); }

#ifdef PAD_DRIVER
static uint32_t on_screen_held;
void pad_driver_start(void (*observer)(int down, int blocked, uint64_t source)) {
    runtime_pad_android_virtual_enabled(1);
    connect(1);
    if (!open_first_pad()) abort();
    save_button("gamepad_skip_dialogue = north\n");
    runtime_pad_set_skip_dialogue_observer(observer);
}
const char *pad_driver_name(void) { return "android/native/runtime_pad_android.c"; }
int pad_driver_has(PadDriverOrigin origin) { return origin != PAD_DRIVER_KEYBOARD; }
void pad_driver_hold(PadDriverOrigin origin, PadDriverButton button, int down) {
    static const int keys[] = {DCP_AKEY_BUTTON_Y, DCP_AKEY_BUTTON_A, DCP_AKEY_BUTTON_X};
    static const uint32_t bits[] = {BTN_TRIANGLE, BTN_CROSS, BTN_SQUARE};
    if (origin == PAD_DRIVER_GAMEPAD) runtime_pad_android_key(GAMEPAD, keys[button], down);
    if (origin != PAD_DRIVER_SCREEN) return;
    on_screen_held = down ? on_screen_held | bits[button] : on_screen_held & ~bits[button];
    press(on_screen_held);
}
void pad_driver_gamepad(int connected) { connect(connected); }
void pad_driver_bind(int west) { save_button(west ? "gamepad_skip_dialogue = west\n" : "gamepad_skip_dialogue = north\n"); }
uint32_t pad_driver_read(void) {
    PadData d;
    return read_state(handle, &d) == 0 ? d.buttons : 0;
}
#else
int runtime_log_printf(const char *format, ...) {
    va_list args;
    va_start(args, format);
    const int n = vprintf(format, args);
    va_end(args);
    return n;
}
static uint32_t focus = 1;
static int capture;
uint32_t dcpgpu_input_focus(void) { return focus; }
int dcpgpu_overlay_captures_input(void) { return capture; }

static PadData guest_read(void) {
    PadData d;
    memset(&d, 0xcd, sizeof(d));
    CHECK(read_state(handle, &d) == 0, "scePadReadState succeeds on the opened handle");
    return d;
}
static void settle(void) {
    for (int i = 0; i < DCP_VIRTUAL_PAD_TAP_READS; ++i) guest_read();
}
static void release(void) {
    runtime_pad_android_release();
    settle();
}

static struct { int down, blocked; uint64_t source; unsigned calls; } seen;
static void observe(int down, int blocked, uint64_t source) {
    seen.down = down;
    seen.blocked = blocked;
    seen.source = source;
    ++seen.calls;
}

static void test_on_screen(void) {
    runtime_pad_android_virtual_enabled(1);
    press(BTN_CROSS);
    CHECK(open_first_pad(), "user 1 opens pad handle 1");
    const PadOpen open_pad = (PadOpen)runtime_pad_resolve("scePadOpen");
    CHECK(open_pad(1, 0, 0, NULL) == ERR_ALREADY_OPENED && open_pad(2, 0, 0, NULL) == ERR_USER_NOT_LOGIN,
          "a second open and a user who is not logged in are refused");
    PadData d = guest_read();
    CHECK(d.connected == 1 && d.buttons == BTN_CROSS && d.left_x == 128 && d.right_y == 128 && d.timestamp,
          "the on-screen controller is player 1 and a press made before scePadInit reaches the game");
    settle();
    press(0);
    CHECK(guest_read().buttons == 0, "releasing an on-screen button reaches the game");
    static const uint32_t bits[] = {BTN_CROSS, BTN_CIRCLE, BTN_SQUARE, BTN_TRIANGLE, BTN_L1, BTN_R1, BTN_L2, BTN_R2, BTN_L3,
                                    BTN_R3, BTN_OPTIONS, BTN_UP, BTN_DOWN, BTN_LEFT, BTN_RIGHT};
    for (size_t i = 0; i < sizeof(bits) / sizeof(*bits); ++i) {
        press(bits[i]);
        press(0);
        CHECK(guest_read().buttons == bits[i], "a tap between two reads reaches the game as its own button");
        settle();
        CHECK(guest_read().buttons == 0, "a tap ends after the reads it owed");
    }
    runtime_pad_android_virtual(BTN_SQUARE, 0, 0, 255, -1, -1, 0, 0);
    d = guest_read();
    CHECK(d.buttons == BTN_SQUARE && d.left_x == 0 && d.left_y == 255 && d.right_x == 128, "movement and attack together");
    PadData buffered;
    CHECK(read_buffered(handle, &buffered, 1) == 1 && buffered.left_x == 0 && buffered.buttons == BTN_SQUARE,
          "scePadRead returns the same state");
    release();
    runtime_pad_android_virtual(0, 2, -1, -1, -1, -1, 0, 0);
    d = guest_read();
    CHECK((d.buttons & BTN_TOUCHPAD) && d.touch_count == 1 && d.touches[0].x == 1440, "the touchpad button clicks its side");
    release();
    press(BTN_DOWN);
    CHECK(list_input && (list_input() & BTN_DOWN), "the save list reads the on-screen controls");
    release();
}

static void test_gamepad(void) {
    connect(1);
    CHECK(pad_kind == SOS_PAD_OTHER && runtime_pad_android_device(1) == GAMEPAD, "a gamepad takes player 1");
    static const struct { int key; uint32_t bit; } keys[] = {
        {DCP_AKEY_BUTTON_A, BTN_CROSS}, {DCP_AKEY_BUTTON_B, BTN_CIRCLE}, {DCP_AKEY_BUTTON_X, BTN_SQUARE},
        {DCP_AKEY_BUTTON_Y, BTN_TRIANGLE}, {DCP_AKEY_BUTTON_L1, BTN_L1}, {DCP_AKEY_BUTTON_R1, BTN_R1},
        {DCP_AKEY_BUTTON_L2, BTN_L2}, {DCP_AKEY_BUTTON_R2, BTN_R2}, {DCP_AKEY_BUTTON_THUMBL, BTN_L3},
        {DCP_AKEY_BUTTON_THUMBR, BTN_R3}, {DCP_AKEY_BUTTON_START, BTN_OPTIONS}, {DCP_AKEY_BUTTON_SELECT, BTN_TOUCHPAD},
        {DCP_AKEY_DPAD_UP, BTN_UP}, {DCP_AKEY_DPAD_DOWN, BTN_DOWN}, {DCP_AKEY_DPAD_LEFT, BTN_LEFT},
        {DCP_AKEY_DPAD_RIGHT, BTN_RIGHT},
    };
    for (size_t i = 0; i < sizeof(keys) / sizeof(*keys); ++i) {
        CHECK(runtime_pad_android_key(GAMEPAD, keys[i].key, 1) && guest_read().buttons == keys[i].bit,
              "a gamepad key reaches the game as its own button");
        runtime_pad_android_key(GAMEPAD, keys[i].key, 0);
        CHECK(guest_read().buttons == 0, "a released gamepad key reaches the game");
    }
    runtime_pad_android_axes(GAMEPAD, 0, 0, 1.0f, 0, 0, 0.9f, 0, -1.0f);
    runtime_pad_android_virtual(BTN_CROSS, 0, 255, -1, -1, -1, 0, 0);
    const PadData d = guest_read();
    CHECK(d.buttons == (BTN_CROSS | BTN_R2 | BTN_UP) && d.left_x == 255 && d.right_x == 255 && d.r2 > 200,
          "gamepad axes, hat and on-screen controls add up");
    release();
    const PadVibration vibrate = (PadVibration)runtime_pad_resolve("scePadSetVibration");
    const uint8_t motors[2] = {200, 50};
    CHECK(vibrate && vibrate(handle, motors) == 0 && (runtime_pad_android_rumble(1) & 0xffff) == (200 << 8 | 50),
          "the game's vibration reaches player 1's gamepad");
    runtime_pad_android_key(GAMEPAD, DCP_AKEY_BUTTON_X, 1);
    connect(0);
    CHECK(guest_read().buttons == 0 && pad_kind == SOS_PAD_NONE && guest_read().connected == 1,
          "a removed gamepad holds nothing and leaves player 1 connected");
    const int32_t ids[] = {10, 11}, numbers[] = {1, 2};
    const uint64_t identities[] = {100, 200};
    runtime_pad_android_devices(ids, identities, numbers, 2);
    const int32_t second = ((PadOpen)runtime_pad_resolve("scePadOpen"))(2, 0, 0, NULL);
    PadData two;
    runtime_pad_android_key(11, DCP_AKEY_BUTTON_X, 1);
    CHECK(second == 2 && read_state(second, &two) == 0 && two.buttons == BTN_SQUARE && guest_read().buttons == 0,
          "player 2's gamepad drives player 2 only");
    /* As on the desktop, every local gamepad reaches the port's menus as its own player. */
    uint32_t menu[4] = {0};
    uint8_t mx = 0, my = 0;
    for (int player = 1; player <= 4; ++player) runtime_pad_android_menu_state(player, &menu[player - 1], &mx, &my);
    CHECK(menu[1] == BTN_SQUARE && menu[0] == 0 && menu[2] == 0 && menu[3] == 0 && mx == 128 && my == 128,
          "the menus read player 2's Square as player 2's alone");
    runtime_pad_android_axes(11, 1.0f, 0, 0, 0, 0, 0, 0, 0);
    runtime_pad_android_menu_state(2, &menu[1], &mx, &my);
    CHECK(mx == 255 && my == 128, "player 2's stick reaches the menus");
    runtime_pad_android_axes(11, 0, 0, 0, 0, 0, 0, 0, 0);
    runtime_pad_android_key(11, DCP_AKEY_BUTTON_X, 0);
    runtime_pad_android_menu_state(0, &menu[0], &mx, &my);
    runtime_pad_android_menu_state(9, &menu[1], &mx, &my);
    CHECK(menu[0] == 0 && menu[1] == 0, "a player outside 1-4 reads player 1");
    runtime_pad_android_devices(ids, identities, numbers, 1);
    const RuntimePadState remote = {.buttons = BTN_CROSS, .left_x = 0, .left_y = 128, .right_x = 128, .right_y = 128};
    runtime_pad_set_remote(2, &remote, 1);
    runtime_pad_android_menu_state(2, &menu[1], &mx, &my);
    CHECK(read_state(second, &two) == 0 && two.buttons == BTN_CROSS && menu[1] == 0 && mx == 128,
          "a Remote Play guest drives player 2 in the game but never the host's menus");
    runtime_pad_set_remote(2, NULL, 0);
    runtime_pad_android_devices(NULL, NULL, NULL, 0);
    release();
}

static void test_skip_sources(void) {
    save_button("gamepad_skip_dialogue = north\n");
    runtime_pad_set_skip_dialogue_observer(observe);
    guest_read();
    CHECK(seen.calls && !seen.down && !seen.blocked, "idle controls hold no Skip Dialogue button");
    press(BTN_TRIANGLE);
    CHECK(guest_read().buttons == BTN_TRIANGLE && seen.down == RUNTIME_SKIP_FROM_SCREEN && !seen.blocked,
          "the on-screen Triangle is the Skip Dialogue button without any gamepad, and still reaches the game");
    settle();
    press(0);
    guest_read();
    CHECK(!seen.down, "releasing the on-screen Triangle releases it");
    press(BTN_TRIANGLE);
    press(0);
    guest_read();
    CHECK(seen.down == RUNTIME_SKIP_FROM_SCREEN, "a tap shorter than a frame is a press");
    settle();
    guest_read();
    press(BTN_CROSS);
    guest_read();
    CHECK(!seen.down, "another on-screen button is not the Skip Dialogue button");
    release();

    connect(1);
    guest_read();
    const uint64_t source = seen.source;
    press(BTN_TRIANGLE);
    runtime_pad_android_key(GAMEPAD, DCP_AKEY_BUTTON_Y, 1);
    guest_read();
    CHECK(seen.down == (RUNTIME_SKIP_FROM_SCREEN | RUNTIME_SKIP_FROM_GAMEPAD) && seen.source == source,
          "both controls hold it at once, with the same source");
    release();
    runtime_pad_android_key(GAMEPAD, DCP_AKEY_BUTTON_Y, 1);
    guest_read();
    CHECK(seen.down == RUNTIME_SKIP_FROM_GAMEPAD, "the gamepad's Y / Triangle is the Skip Dialogue button");
    runtime_pad_android_key(GAMEPAD, DCP_AKEY_BUTTON_Y, 0);
    runtime_pad_android_key(99, DCP_AKEY_BUTTON_Y, 1);
    guest_read();
    CHECK(seen.down == RUNTIME_SKIP_FROM_GAMEPAD, "a button from a device Android does not list as a gamepad counts too");
    runtime_pad_android_key(99, DCP_AKEY_BUTTON_Y, 0);

    static const struct { const char *line; uint32_t bit; } saved[] = {
        {"gamepad_skip_dialogue = west\n", BTN_SQUARE}, {"gamepad_skip_dialogue = east\n", BTN_CIRCLE},
        {"gamepad_skip_dialogue = leftshoulder\n", BTN_L1}, {"gamepad_skip_dialogue = dpup\n", BTN_UP},
        {"gamepad_skip_dialogue = start\n", BTN_OPTIONS}, {"gamepad_skip_dialogue = guide\n", BTN_TRIANGLE},
        {"", BTN_TRIANGLE},
    };
    for (size_t i = 0; i < sizeof(saved) / sizeof(*saved); ++i) {
        save_button(saved[i].line);
        press(saved[i].bit);
        guest_read();
        CHECK(seen.down == RUNTIME_SKIP_FROM_SCREEN, "the saved button is followed on the on-screen controller");
        release();
        if (saved[i].bit == BTN_TRIANGLE) continue;
        press(BTN_TRIANGLE);
        guest_read();
        CHECK(!seen.down, "Triangle no longer skips once another button is saved");
        release();
    }
    runtime_pad_android_axes(GAMEPAD, 0, 0, 0, 0, 0, 0, 0, -1.0f);
    save_button("gamepad_skip_dialogue = dpup\n");
    guest_read();
    CHECK(seen.down == RUNTIME_SKIP_FROM_GAMEPAD, "a D-pad that reports as a hat counts");
    runtime_pad_android_axes(GAMEPAD, 0, 0, 0, 0, 0, 0, 0, 0);
    save_button("gamepad_skip_dialogue = north\n");

    focus = 2;
    press(BTN_TRIANGLE);
    guest_read();
    CHECK(seen.blocked, "without the game screen's focus the press is blocked");
    focus = 1;
    release();
    capture = 1;
    press(BTN_TRIANGLE);
    CHECK(guest_read().buttons == 0 && seen.blocked, "an overlay keeps the press");
    capture = 0;
    CHECK(guest_read().buttons == 0 && seen.blocked, "a press held since an overlay stays blocked");
    release();
    guest_read();
    CHECK(!seen.blocked && !seen.down, "releasing it ends the block");
    press(BTN_TRIANGLE);
    guest_read();
    CHECK(seen.down && !seen.blocked, "and the next press counts");
    release();

    press(BTN_TRIANGLE);
    uint32_t menu = 0;
    uint8_t x, y;
    seen.down = 0;
    runtime_pad_android_menu_state(1, &menu, &x, &y);
    CHECK((menu & BTN_TRIANGLE) && !seen.down, "a menu's own read never reports to Skip Dialogue");
    guest_read();
    CHECK(seen.down, "and leaves the press to the game");
    release();

    runtime_pad_android_virtual_enabled(0);
    runtime_pad_android_virtual_enabled(1);
    runtime_pad_android_devices(NULL, NULL, NULL, 0);
    press(BTN_TRIANGLE);
    guest_read();
    CHECK(seen.down == RUNTIME_SKIP_FROM_SCREEN, "the on-screen button works again after hiding the controller and losing a gamepad");
    release();
}

static uint32_t menu_buttons(int player) {
    uint32_t buttons = 0;
    uint8_t x, y;
    runtime_pad_android_menu_state(player, &buttons, &x, &y);
    return buttons;
}

/* The online menu's combination reaches the port's menus and never the game, from both held until both released. */
static void test_online_chord(void) {
    connect(1);
    runtime_pad_android_key(GAMEPAD, DCP_AKEY_BUTTON_THUMBL, 1);
    CHECK(guest_read().buttons == BTN_L3, "L3 alone is the game's");
    runtime_pad_android_key(GAMEPAD, DCP_AKEY_BUTTON_THUMBR, 1);
    runtime_pad_android_key(GAMEPAD, DCP_AKEY_BUTTON_A, 1);
    CHECK(guest_read().buttons == BTN_CROSS, "L3 + R3 is the online menu's; what else is held stays the game's");
    CHECK((menu_buttons(1) & (BTN_L3 | BTN_R3)) == (BTN_L3 | BTN_R3), "the menus see the combination");
    RuntimePadState online;
    runtime_pad_sample(1, &online);
    CHECK(online.buttons == BTN_CROSS, "a Remote Play guest does not send it to the host either");
    runtime_pad_android_key(GAMEPAD, DCP_AKEY_BUTTON_THUMBL, 0);
    CHECK(guest_read().buttons == BTN_CROSS, "a half release never reaches the game");
    runtime_pad_android_key(GAMEPAD, DCP_AKEY_BUTTON_THUMBR, 0);
    runtime_pad_android_key(GAMEPAD, DCP_AKEY_BUTTON_A, 0);
    CHECK(guest_read().buttons == 0, "releasing both ends it");
    runtime_pad_android_key(GAMEPAD, DCP_AKEY_BUTTON_THUMBR, 1);
    CHECK(guest_read().buttons == BTN_R3, "R3 alone is the game's again");
    release();

    press(BTN_L3 | BTN_R3);
    CHECK(guest_read().buttons == 0, "the on-screen L3 + R3 is held back too");
    release();

    save_button("controller_online_menu = back+r3\n");
    runtime_pad_android_key(GAMEPAD, DCP_AKEY_BUTTON_THUMBL, 1);
    runtime_pad_android_key(GAMEPAD, DCP_AKEY_BUTTON_THUMBR, 1);
    CHECK(guest_read().buttons == (BTN_L3 | BTN_R3), "with another combination saved, L3 + R3 is the game's");
    runtime_pad_android_key(GAMEPAD, DCP_AKEY_BUTTON_THUMBL, 0);
    runtime_pad_android_key(GAMEPAD, DCP_AKEY_BUTTON_SELECT, 1);
    PadData d = guest_read();
    CHECK(d.buttons == 0 && d.touch_count == 0, "Back + R3 neither clicks nor touches the touchpad");
    release();
    runtime_pad_android_virtual(BTN_R3, 1, -1, -1, -1, -1, 0, 0);
    d = guest_read();
    CHECK(d.buttons == 0 && d.touch_count == 0, "nor does the on-screen touchpad button with R3");
    release();

    save_button("controller_online_menu = off\n");
    press(BTN_L3 | BTN_R3);
    CHECK(guest_read().buttons == (BTN_L3 | BTN_R3), "with the combination off, both buttons are the game's");
    release();
    save_button("");

    const int32_t ids[] = {10, 11}, numbers[] = {1, 2};
    const uint64_t identities[] = {100, 200};
    runtime_pad_android_devices(ids, identities, numbers, 2);
    PadData two;
    runtime_pad_android_key(11, DCP_AKEY_BUTTON_THUMBL, 1);
    runtime_pad_android_key(11, DCP_AKEY_BUTTON_THUMBR, 1);
    runtime_pad_android_key(GAMEPAD, DCP_AKEY_BUTTON_THUMBR, 1);
    CHECK(read_state(2, &two) == 0 && two.buttons == 0 && guest_read().buttons == BTN_R3,
          "player 2's combination holds back player 2's buttons only");
    runtime_pad_android_devices(ids, identities, numbers, 1);
    CHECK(read_state(2, &two) == 0 && !two.connected, "player 2's gamepad is gone");
    const RuntimePadState remote = {.buttons = BTN_L3 | BTN_R3, .left_x = 128, .left_y = 128, .right_x = 128, .right_y = 128};
    runtime_pad_set_remote(2, &remote, 1);
    CHECK(read_state(2, &two) == 0 && two.buttons == (BTN_L3 | BTN_R3), "a Remote Play guest's buttons are the game's");
    runtime_pad_set_remote(2, NULL, 0);
    runtime_pad_android_devices(NULL, NULL, NULL, 0);
    release();
}

int main(void) {
    test_on_screen();
    test_gamepad();
    test_online_chord();
    test_skip_sources();
    printf("Android pad: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
#endif
