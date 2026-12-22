/* SPDX-License-Identifier: GPL-2.0-or-later
 * Android libScePad: src/runtime_pad.c's PS4 PadData (120 bytes) and ControllerInfo (28 bytes) contracts and its
 * runtime.h pad API without SDL3. Each gamepad GameActivity forwards takes a player; player 1 is also the touchscreen
 * and the on-screen controller and reads connected without a gamepad, so the boot never stops at a reconnect prompt. */
#define _GNU_SOURCE
#include "runtime.h"
#include "dcp_pad_owner.h"
#include "dcp_touchscreen.h"
#include "dcpgpu.h"
#include "pad_android_map.h"
#include "runtime_pad_android.h"
#include "sos_keys.h"
#include "sos_pad_kind.h"
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define ERR_INVALID_ARG ((int32_t)0x80920001)
#define ERR_INVALID_HANDLE ((int32_t)0x80920003)
#define ERR_ALREADY_OPENED ((int32_t)0x80920004)
#define ERR_NOT_INITIALIZED ((int32_t)0x80920005)
#define ERR_NO_HANDLE ((int32_t)0x80920008)
#define ERR_INVALID_LIGHTBAR ((int32_t)0x80920006)
#define ERR_USER_NOT_LOGIN ((int32_t)0x809b0081)
#define ERR_INVALID_USER ((int32_t)0x809b0001)
#define MAX_PADS 4

typedef struct { uint16_t x, y; uint8_t id, reserve[3]; } PadTouch;
typedef struct {
    uint32_t buttons;
    uint8_t left_x, left_y, right_x, right_y;
    uint8_t l2, r2, analog_padding[2];
    float orientation[4], acceleration[3], angular_velocity[3];
    uint8_t touch_count, touch_reserve[3];
    uint32_t touch_held_time;
    PadTouch touches[2];
    uint8_t connected, pad0[3];
    uint64_t timestamp;
    uint8_t extension[16];
    uint8_t connected_count, reserve[2], unique_length, unique[12];
} PadData;
typedef struct {
    float pixel_density;
    uint16_t resolution_x, resolution_y;
    uint8_t dead_zone_left, dead_zone_right, connection_type, connected_count;
    uint8_t connected, pad[3];
    int32_t device_class;
    uint8_t reserve[8];
} ControllerInfo;
typedef struct { int32_t device_class; uint8_t reserved[4]; uint8_t class_data[12]; } DeviceClassExtendedInformation;
_Static_assert(sizeof(PadData) == 120, "OrbisPadData layout");
_Static_assert(sizeof(PadTouch) == 8, "OrbisPadTouch layout");
_Static_assert(__builtin_offsetof(PadData, touches) == 60, "OrbisPadData touch offset");
_Static_assert(__builtin_offsetof(PadData, timestamp) == 80, "OrbisPadData timestamp offset");
_Static_assert(sizeof(ControllerInfo) == 28, "OrbisPadControllerInformation layout");
_Static_assert(sizeof(DeviceClassExtendedInformation) == 20, "pad device class layout");

typedef struct {
    int opened;
    int32_t user;
    uint8_t connected_count;
    int hold_after_capture;
    int online_chord_latched;
} PadSlot;
typedef struct {
    uint32_t key_buttons, hat_buttons;
    uint8_t left_x, left_y, right_x, right_y, l2, r2;
    int present;
    int32_t device;
} PhysicalPad;
#define NEUTRAL_PAD {0, 0, 128, 128, 128, 128, 0, 0, 0, 0}

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int initialized;
static size_t reads;
static PadSlot slots[MAX_PADS];
static PhysicalPad physical[MAX_PADS] = {NEUTRAL_PAD, NEUTRAL_PAD, NEUTRAL_PAD, NEUTRAL_PAD};
static DcpPadOwners owners;
static int owners_ready;
#define MAX_LISTED 16
static int32_t listed[MAX_LISTED];
static size_t listed_count;
static DcpVirtualInput on_screen = {DCP_VIRTUAL_PAD_NEUTRAL, {0}, 0, 0, {0}, 0};
static int on_screen_enabled;
static RuntimePadState remote_pad = {.left_x = 128, .left_y = 128, .right_x = 128, .right_y = 128};
static int remote_connected, viewer;
static uint32_t suppressed_buttons;
static uint64_t suppressed_until;
static void (*skip_dialogue_observer)(int down, int blocked, uint64_t source);
static uint32_t skip_dialogue_bit = BTN_TRIANGLE;
static uint32_t online_chord[2] = {BTN_L3, BTN_R3}; /* 0, 0 when Off */
static int skip_dialogue_down; /* RUNTIME_SKIP_FROM_* of the last game read, before the overlay gates */

static uint64_t now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

static int open_slot(int32_t handle) {
    return handle >= 1 && handle <= MAX_PADS && slots[handle - 1].opened ? handle - 1 : -1;
}

/* Under `lock`. Player 2 may be the online friend, as on the desktop. */
static int slot_connected(int slot) {
    if (slot == 0) return 1;
    return slot > 0 && slot < MAX_PADS && (physical[slot].present || (slot == 1 && remote_connected));
}

static void ensure_owners(void) {
    if (owners_ready) return;
    dcp_pad_owners_init(&owners);
    owners_ready = 1;
}

static void clear_input(PhysicalPad *p) {
    p->key_buttons = p->hat_buttons = 0;
    p->left_x = p->left_y = p->right_x = p->right_y = 128;
    p->l2 = p->r2 = 0;
}

/* Under `lock`: the player a device drives; -1 for a gamepad beyond the fourth, player 1 for a device that is not a
 * gamepad. */
static int input_slot(int32_t device) {
    ensure_owners();
    const int slot = dcp_pad_owners_slot_of(&owners, (uint32_t)device);
    if (slot >= 0) return slot;
    for (size_t i = 0; i < listed_count; ++i)
        if (listed[i] == device) return -1;
    return 0;
}

/* Where player 1's touchpad click, the game's Map, came from in one game read. */
enum { MAP_FROM_GAMEPAD = 1, MAP_FROM_BUTTON = 2, MAP_FROM_SCREEN_TAP = 4 };
typedef struct {
    uint32_t sources;
    uint8_t touch_id;
} MapOrigin;

static void touch_click(PadData *d, int right) {
    d->buttons |= BTN_TOUCHPAD;
    if (d->touch_count) return;
    d->touch_count = 1;
    d->touches[0] = (PadTouch){.x = right ? 1440 : 480, .y = 471, .id = 0};
}

static void neutral(PadData *d) {
    memset(d->touches, 0, sizeof(d->touches));
    d->buttons = 0;
    d->left_x = d->left_y = d->right_x = d->right_y = 128;
    d->l2 = d->r2 = 0;
    d->touch_count = 0;
}

/* Under `lock`: the buttons the online menu's combination keeps from the game, from both held until both released, as
 * src/runtime_pad.c's online_chord_active(). */
static uint32_t online_chord_mask(int slot, uint32_t held) {
    const int first = (held & online_chord[0]) != 0, second = (held & online_chord[1]) != 0;
    if (first && second) slots[slot].online_chord_latched = 1;
    else if (!first && !second) slots[slot].online_chord_latched = 0;
    return slots[slot].online_chord_latched ? online_chord[0] | online_chord[1] : 0;
}

/* READ_RAW: the port's own menus, which see the online menu's combination. READ_GAME also takes one sample of the touch
 * surface. */
typedef enum { READ_RAW, READ_PLAYER, READ_GAME } ReadKind;

/* Under `lock`. */
static void sample_host(int slot, PadData *out, ReadKind kind, MapOrigin *origin) {
    const int game_read = kind == READ_GAME;
    memset(out, 0, sizeof(*out));
    out->left_x = out->left_y = out->right_x = out->right_y = 128;
    out->orientation[3] = 1.0f;
    out->timestamp = now_us();
    out->connected = (uint8_t)slot_connected(slot);
    out->connected_count = slots[slot].connected_count ? slots[slot].connected_count : out->connected;
    const PhysicalPad *p = &physical[slot];
    if (slot == 0 && game_read) skip_dialogue_down = 0;
    if (slot == 1 && !p->present && remote_connected) {
        out->buttons = remote_pad.buttons;
        out->left_x = remote_pad.left_x;
        out->left_y = remote_pad.left_y;
        out->right_x = remote_pad.right_x;
        out->right_y = remote_pad.right_y;
        out->l2 = remote_pad.l2;
        out->r2 = remote_pad.r2;
        return;
    }
    if (p->present || slot == 0) {
        uint8_t l2 = p->l2, r2 = p->r2;
        if (p->key_buttons & BTN_L2) l2 = 255;
        if (p->key_buttons & BTN_R2) r2 = 255;
        out->buttons = p->key_buttons | p->hat_buttons | dcp_android_pad_trigger_bits(l2, r2);
        out->left_x = p->left_x;
        out->left_y = p->left_y;
        out->right_x = p->right_x;
        out->right_y = p->right_y;
        out->l2 = l2;
        out->r2 = r2;
        if (origin && ((p->key_buttons | p->hat_buttons) & BTN_TOUCHPAD)) origin->sources |= MAP_FROM_GAMEPAD;
        if (slot == 0 && game_read && (out->buttons & skip_dialogue_bit)) skip_dialogue_down |= RUNTIME_SKIP_FROM_GAMEPAD;
    }
    if (slot != 0) {
        if (kind != READ_RAW) out->buttons &= ~online_chord_mask(slot, out->buttons);
        return;
    }
    DcpVirtualPad v = dcp_virtual_input_read(&on_screen, now_us());
    dcp_android_pad_merge(&v, &out->buttons, &out->left_x, &out->left_y, &out->right_x, &out->right_y, &out->l2,
                          &out->r2);
    if (game_read) {
        if ((v.buttons | (v.touchpad ? BTN_TOUCHPAD : 0u)) & skip_dialogue_bit)
            skip_dialogue_down |= RUNTIME_SKIP_FROM_SCREEN;
    }
    if (kind != READ_RAW) {
        const uint32_t mask = online_chord_mask(0, out->buttons | (v.touchpad ? BTN_TOUCHPAD : 0u));
        out->buttons &= ~mask;
        if (mask & BTN_TOUCHPAD) v.touchpad = 0;
    }
    if (game_read) {
        DcpTouchSample screen;
        dcp_touchscreen_sample(dcp_touchscreen_global(), &screen);
        out->buttons |= screen.buttons;
        if (origin && (screen.buttons & BTN_TOUCHPAD)) {
            origin->sources |= MAP_FROM_SCREEN_TAP;
            origin->touch_id = screen.id;
        }
        if (screen.touch) {
            out->touches[0] = (PadTouch){.x = screen.x, .y = screen.y, .id = screen.id};
            out->touch_count = 1;
        }
    }
    if (origin && v.touchpad) origin->sources |= MAP_FROM_BUTTON;
    if (v.touchpad) touch_click(out, v.touchpad == 2);
    else if (out->buttons & BTN_TOUCHPAD) touch_click(out, 0);
}

/* Under `lock`. Map presses in the log, bounded: the first 16 and then each power of ten; SOS_INPUT_DIAG=1 logs up to 500
 * of each kind. */
static struct {
    int detail, down, logged;
    uint32_t sources;
    unsigned presses, refused;
    uint64_t since_us, silent_taps;
} map_watch = {.detail = -1};

static int map_line_due(uint64_t count) {
    if (map_watch.detail < 0) {
        const char *value = getenv("SOS_INPUT_DIAG");
        map_watch.detail = value && value[0] == '1';
    }
    if (map_watch.detail) return count <= 500;
    if (count <= 16) return 1;
    while (count >= 10 && count % 10 == 0) count /= 10;
    return count == 1;
}

static const char *map_sources(uint32_t sources, char *text, size_t size) {
    snprintf(text, size, "%s%s%s%s", sources & MAP_FROM_GAMEPAD ? " gamepad" : "",
             sources & MAP_FROM_BUTTON ? " on-screen-touchpad-button" : "",
             sources & MAP_FROM_SCREEN_TAP ? " screen-tap" : "", sources ? "" : " none");
    return text + 1;
}

static void watch_map(const PadData *d, const MapOrigin *origin, const char *refused_by) {
    char sources[64];
    const uint64_t taps = dcp_touchscreen_silent_taps(dcp_touchscreen_global());
    if (taps != map_watch.silent_taps) {
        map_watch.silent_taps = taps;
        if (map_line_due(taps))
            printf("Runtime: Map input: screen tap %llu outside the on-screen controls did not click the touchpad\n",
                   (unsigned long long)taps);
    }
    const int down = (d->buttons & BTN_TOUCHPAD) != 0;
    const uint64_t now = now_us();
    if (down && !map_watch.down) {
        ++map_watch.presses;
        map_watch.since_us = now;
        map_watch.logged = map_line_due(map_watch.presses);
        if (map_watch.logged)
            printf("Runtime: Map input: touchpad press %u from %s, touch id %u, buttons 0x%08x, on-screen controller %s, "
                   "focus %s\n",
                   map_watch.presses, map_sources(origin->sources, sources, sizeof(sources)), origin->touch_id,
                   d->buttons, on_screen_enabled ? "on" : "off", (dcpgpu_input_focus() & 1u) ? "yes" : "no");
    } else if (!down && map_watch.down && map_watch.logged) {
        printf("Runtime: Map input: touchpad press %u released after %llu ms\n", map_watch.presses,
               (unsigned long long)((now - map_watch.since_us) / 1000u));
    } else if (!down && refused_by && origin->sources && !map_watch.sources && map_line_due(++map_watch.refused)) {
        printf("Runtime: Map input: touchpad press from %s not given to the game (%s)\n",
               map_sources(origin->sources, sources, sizeof(sources)), refused_by);
    }
    map_watch.down = down;
    map_watch.sources = origin->sources;
}

/* Under `lock`: as src/runtime_pad.c's sample(). */
static void game_sample(int slot, PadData *d) {
    PadSlot *s = &slots[slot];
    MapOrigin origin = {0, 0};
    const char *refused_by = NULL;
    sample_host(slot, d, READ_GAME, &origin);
    if (dcpgpu_overlay_captures_input()) {
        s->hold_after_capture = 1;
        neutral(d);
        if (slot == 0) watch_map(d, &origin, "an overlay has the input");
        return;
    }
    if (s->hold_after_capture) {
        if (d->buttons || (slot == 0 && skip_dialogue_down)) {
            d->buttons = 0;
            refused_by = "held until released after an overlay";
        } else {
            s->hold_after_capture = 0;
        }
    }
    if (slot == 0 && suppressed_buttons && d->timestamp < suppressed_until) {
        if (d->buttons & suppressed_buttons & BTN_TOUCHPAD) refused_by = "suppressed";
        d->buttons &= ~suppressed_buttons;
    }
    if (viewer) {
        neutral(d);
        refused_by = "online viewer";
    }
    if (slot == 0) watch_map(d, &origin, refused_by);
}

static void publish_pad_kind(void) {
    int any = 0;
    for (int slot = 0; slot < MAX_PADS; ++slot) any |= physical[slot].present;
    sos_pad_kind_publish(any ? SOS_PAD_OTHER : SOS_PAD_NONE);
}

static int listed_in(const int32_t *ids, size_t count, int32_t device) {
    for (size_t i = 0; i < count; ++i)
        if (ids[i] == device) return 1;
    return 0;
}

/* A removed gamepad frees its player, who stays logged in, as on the PS4. */
void runtime_pad_android_devices(const int32_t *ids, const uint64_t *identities, const int32_t *numbers, size_t count) {
    if (count > MAX_LISTED) count = MAX_LISTED;
    DcpPadDevice devices[MAX_LISTED];
    for (size_t i = 0; i < count; ++i)
        devices[i] = (DcpPadDevice){(uint32_t)ids[i], identities[i], numbers[i] > 0 ? numbers[i] - 1 : -1};
    DcpPadAssignment assigned[MAX_PADS];
    pthread_mutex_lock(&lock);
    ensure_owners();
    int changed = 0;
    for (int slot = 0; slot < MAX_PADS; ++slot) {
        if (!physical[slot].present || listed_in(ids, count, physical[slot].device)) continue;
        printf("Runtime: gamepad %d disconnected\n", slot + 1);
        dcp_pad_owners_release(&owners, slot);
        clear_input(&physical[slot]);
        physical[slot].present = 0;
        changed = 1;
    }
    if (count) memcpy(listed, ids, count * sizeof(*ids));
    listed_count = count;
    const size_t n = dcp_pad_owners_assign(&owners, devices, count, assigned, MAX_PADS);
    for (size_t i = 0; i < n; ++i) {
        PhysicalPad *p = &physical[assigned[i].slot];
        clear_input(p);
        p->present = 1;
        p->device = (int32_t)assigned[i].device.instance;
        ++slots[assigned[i].slot].connected_count;
        changed = 1;
    }
    if (changed) publish_pad_kind();
    pthread_mutex_unlock(&lock);
    for (size_t i = 0; i < n; ++i) {
        printf("Runtime: gamepad %d connected (Android input device %d)\n", assigned[i].slot + 1,
               (int)assigned[i].device.instance);
        dcp_pad_telemetry_record(&assigned[i]);
        runtime_user_login(assigned[i].slot + 1);
    }
}

int runtime_pad_android_key(int32_t device, int keycode, int down) {
    const uint32_t bit = dcp_android_pad_button(keycode);
    if (!bit) return 0;
    pthread_mutex_lock(&lock);
    const int slot = input_slot(device);
    if (slot >= 0 && down) physical[slot].key_buttons |= bit;
    else if (slot >= 0) physical[slot].key_buttons &= ~bit;
    pthread_mutex_unlock(&lock);
    return 1;
}

void runtime_pad_android_axes(int32_t device, float lx, float ly, float rx, float ry, float l2, float r2, float hat_x,
                              float hat_y) {
    pthread_mutex_lock(&lock);
    const int slot = input_slot(device);
    if (slot >= 0) {
        PhysicalPad *p = &physical[slot];
        p->left_x = dcp_android_pad_stick(lx);
        p->left_y = dcp_android_pad_stick(ly);
        p->right_x = dcp_android_pad_stick(rx);
        p->right_y = dcp_android_pad_stick(ry);
        p->l2 = dcp_android_pad_trigger(l2);
        p->r2 = dcp_android_pad_trigger(r2);
        p->hat_buttons = dcp_android_pad_hat(hat_x, hat_y);
    }
    pthread_mutex_unlock(&lock);
}

void runtime_pad_android_virtual(uint32_t buttons, int touchpad, int lx, int ly, int rx, int ry, int l2, int r2) {
    const DcpVirtualPad now = {buttons, touchpad == 1 || touchpad == 2 ? touchpad : 0, lx, ly, rx, ry,
                               (uint8_t)(l2 < 0 ? 0 : l2 > 255 ? 255 : l2),
                               (uint8_t)(r2 < 0 ? 0 : r2 > 255 ? 255 : r2)};
    pthread_mutex_lock(&lock);
    if (on_screen_enabled) dcp_virtual_input_set(&on_screen, &now, now_us());
    pthread_mutex_unlock(&lock);
}

void runtime_pad_android_virtual_enabled(int enabled) {
    pthread_mutex_lock(&lock);
    const int changed = on_screen_enabled != !!enabled;
    on_screen_enabled = !!enabled;
    if (!enabled) dcp_virtual_input_reset(&on_screen);
    pthread_mutex_unlock(&lock);
    dcp_touchscreen_tap_clicks(dcp_touchscreen_global(), !enabled);
    if (changed)
        printf("Runtime: on-screen controller %s\n",
               enabled ? "enabled as player 1, screen taps do not click the touchpad (Map: the touchpad button)"
                       : "disabled, a screen tap clicks the touchpad");
}

void runtime_pad_android_release(void) {
    pthread_mutex_lock(&lock);
    dcp_virtual_input_reset(&on_screen);
    for (int slot = 0; slot < MAX_PADS; ++slot) clear_input(&physical[slot]);
    pthread_mutex_unlock(&lock);
    dcp_touchscreen_release_all(dcp_touchscreen_global());
}

void runtime_pad_android_menu_state(int player, uint32_t *buttons, uint8_t *left_x, uint8_t *left_y) {
    const int slot = player >= 1 && player <= MAX_PADS ? player - 1 : 0;
    PadData d;
    pthread_mutex_lock(&lock);
    /* Only local gamepads reach the port's menus, as on the desktop: a Remote Play guest's input never does. */
    if (slot == 0 || physical[slot].present) sample_host(slot, &d, READ_RAW, NULL);
    else neutral(&d);
    pthread_mutex_unlock(&lock);
    *buttons = d.buttons;
    *left_x = d.left_x;
    *left_y = d.left_y;
}

uint32_t runtime_pad_android_gamepad_buttons(int player) {
    if (player < 1 || player > MAX_PADS) return 0;
    pthread_mutex_lock(&lock);
    const PhysicalPad *p = &physical[player - 1];
    const uint32_t buttons = p->present ? p->key_buttons | p->hat_buttons : 0;
    pthread_mutex_unlock(&lock);
    return buttons;
}

/* The save list (sceSaveDataDialog) reads the pad itself: the game stops reading it while the list is open. */
static uint32_t list_buttons(void) {
    PadData state;
    pthread_mutex_lock(&lock);
    sample_host(0, &state, READ_RAW, NULL);
    pthread_mutex_unlock(&lock);
    return state.buttons | dcp_android_pad_list_bits(state.left_y);
}

static ABI int32_t pad_init(void) {
    pthread_mutex_lock(&lock);
    initialized = 1;
    ensure_owners();
    pthread_mutex_unlock(&lock);
    dcpgpu_choice_set_input(list_buttons);
    return 0;
}

static ABI int32_t pad_open(int32_t user, int32_t type, int32_t index, const void *param) {
    (void)param;
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (user < 0) return ERR_INVALID_USER;
    if ((type != 0 && type != 2) || index) return ERR_INVALID_ARG;
    const int player = runtime_user_player(user);
    if (player < 1 || player > MAX_PADS) return ERR_USER_NOT_LOGIN;
    pthread_mutex_lock(&lock);
    PadSlot *s = &slots[player - 1];
    const int already = s->opened;
    if (!already) {
        s->opened = 1;
        s->user = user;
    }
    pthread_mutex_unlock(&lock);
    if (already) return ERR_ALREADY_OPENED;
    printf("Runtime: pad %d opened for user %d (%s)\n", player, user,
           player == 1 ? "Android gamepad, touchscreen or on-screen controller" : "Android gamepad");
    return player;
}

void runtime_pad_set_skip_dialogue_observer(void (*observer)(int down, int blocked, uint64_t source)) {
    skip_dialogue_observer = observer;
}

static ABI int32_t pad_close(int32_t handle) {
    const int slot = open_slot(handle);
    if (slot < 0) return ERR_INVALID_HANDLE;
    pthread_mutex_lock(&lock);
    slots[slot].opened = 0;
    if (slot == 0 && skip_dialogue_observer) skip_dialogue_observer(0, 1, 0);
    pthread_mutex_unlock(&lock);
    return 0;
}

static ABI int32_t pad_get_handle(int32_t user, int32_t type, int32_t index) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if ((type != 0 && type != 2) || index) return ERR_INVALID_ARG;
    int32_t handle = ERR_NO_HANDLE;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_PADS; ++i)
        if (slots[i].opened && slots[i].user == user) handle = i + 1;
    pthread_mutex_unlock(&lock);
    return handle;
}

static ABI int32_t pad_read_state(int32_t handle, PadData *data) {
    if (!data) return ERR_INVALID_ARG;
    const int slot = open_slot(handle);
    if (slot < 0) return ERR_INVALID_HANDLE;
    pthread_mutex_lock(&lock);
    game_sample(slot, data);
    ++reads;
    if (slot == 0 && skip_dialogue_observer) {
        const uint32_t focus = dcpgpu_input_focus();
        const int blocked = slots[0].hold_after_capture || !(focus & 1u) || dcpgpu_overlay_captures_input();
        const uint32_t device = physical[0].present ? (uint32_t)physical[0].device : 0;
        skip_dialogue_observer(skip_dialogue_down, blocked, ((uint64_t)focus << 32) | device);
    }
    pthread_mutex_unlock(&lock);
    return 0;
}

static ABI int32_t pad_read(int32_t handle, PadData *data, int32_t count) {
    if (!data || count < 1 || count > 64) return ERR_INVALID_ARG;
    if (open_slot(handle) < 0) return ERR_INVALID_HANDLE;
    pad_read_state(handle, data);
    return 1;
}

static ABI int32_t pad_info(int32_t handle, ControllerInfo *info) {
    const int slot = open_slot(handle);
    if (slot < 0) return ERR_INVALID_HANDLE;
    if (!info) return ERR_INVALID_ARG;
    memset(info, 0, sizeof(*info));
    info->pixel_density = 44.86f;
    info->resolution_x = 1920;
    info->resolution_y = 943;
    info->dead_zone_left = info->dead_zone_right = 2;
    pthread_mutex_lock(&lock);
    info->connected = (uint8_t)slot_connected(slot);
    info->connected_count = slots[slot].connected_count ? slots[slot].connected_count : info->connected;
    pthread_mutex_unlock(&lock);
    return 0;
}

static ABI int32_t pad_device_class_info(int32_t handle, DeviceClassExtendedInformation *info) {
    if (open_slot(handle) < 0) return ERR_INVALID_HANDLE;
    if (!info) return ERR_INVALID_ARG;
    memset(info, 0, sizeof(*info));
    return 0;
}
static ABI int32_t pad_device_class_parse(int32_t handle, const void *data, void *out) {
    (void)data;
    (void)out;
    return open_slot(handle) < 0 ? ERR_INVALID_HANDLE : 0;
}
static ABI int32_t pad_ok_handle(int32_t handle) { return open_slot(handle) >= 0 ? 0 : ERR_INVALID_HANDLE; }
static ABI int32_t pad_ok_handle_flag(int32_t handle, uint8_t flag) { (void)flag; return pad_ok_handle(handle); }
/* Android has no light bar API for game controllers: the colour is accepted and not shown. */
static ABI int32_t pad_light_bar(int32_t handle, const uint8_t *rgb) {
    if (open_slot(handle) < 0) return ERR_INVALID_HANDLE;
    if (!rgb) return ERR_INVALID_ARG;
    return rgb[0] < 0xD && rgb[1] < 0xD && rgb[2] < 0xD ? ERR_INVALID_LIGHTBAR : 0;
}

/* Large << 8 | small while Controller Rumble is on, and in bits 16-30 a count of the game's calls so that a renewed
 * vibration is renewed; the activity drives that player's gamepad from it. */
static uint32_t rumble_motors[MAX_PADS], rumble_calls;
static ABI int32_t pad_vibration(int32_t handle, const uint8_t *param) {
    const int slot = open_slot(handle);
    if (slot < 0) return ERR_INVALID_HANDLE;
    if (!param) return ERR_INVALID_ARG;
    const uint32_t call = (__atomic_add_fetch(&rumble_calls, 1, __ATOMIC_RELAXED) & 0x7fff) << 16;
    __atomic_store_n(&rumble_motors[slot], call | (dcpgpu_controller_rumble() ? (uint32_t)param[0] << 8 | param[1] : 0),
                     __ATOMIC_RELEASE);
    return 0;
}
int runtime_pad_android_rumble(int player) {
    if (player < 1 || player > MAX_PADS) return 0;
    return (int)__atomic_load_n(&rumble_motors[player - 1], __ATOMIC_ACQUIRE);
}
int32_t runtime_pad_android_device(int player) {
    if (player < 1 || player > MAX_PADS) return -1;
    pthread_mutex_lock(&lock);
    const int32_t device = physical[player - 1].present ? physical[player - 1].device : -1;
    pthread_mutex_unlock(&lock);
    return device;
}

/* Only the controller's own settings apply, Skip Dialogue's button and the online menu's combination: the keyboard bindings of sons_of_sparta.ini are SDL scancodes, and
 * Android keys go through pad_android_map.h. */
void runtime_pad_set_settings(const char *settings_file) {
    SosKeyMap keys;
    sos_keys_load(settings_file, &keys);
    uint32_t bit = sos_pad_button_ps4_bit(keys.skip_dialogue_button);
    char name[32];
    sos_pad_button_name(keys.skip_dialogue_button, name, sizeof(name));
    if (!bit) {
        printf("Skip Dialogue: the saved button '%s' is not on Android controllers; North is used\n", name);
        bit = BTN_TRIANGLE;
    } else {
        printf("Skip Dialogue: button %s, on a gamepad and on the on-screen controller\n", name);
    }
    fflush(stdout);
    const SosPadChord *chord = sos_online_chord(keys.online_chord);
    pthread_mutex_lock(&lock);
    skip_dialogue_bit = bit;
    online_chord[0] = sos_pad_button_ps4_bit(chord->first);
    online_chord[1] = sos_pad_button_ps4_bit(chord->second);
    pthread_mutex_unlock(&lock);
}

int runtime_pad_slot_human(int slot) {
    if (slot == 0) return 1;
    if (slot < 0 || slot >= MAX_PADS) return 0;
    pthread_mutex_lock(&lock);
    const int present = physical[slot].present;
    pthread_mutex_unlock(&lock);
    return present;
}

void runtime_pad_sample(int player, RuntimePadState *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (player < 1 || player > MAX_PADS) return;
    if (dcpgpu_overlay_captures_input() || !(dcpgpu_input_focus() & 1u)) {
        out->left_x = out->left_y = out->right_x = out->right_y = 128;
        out->connected = 1;
        return;
    }
    PadData data;
    pthread_mutex_lock(&lock);
    sample_host(player - 1, &data, READ_PLAYER, NULL);
    pthread_mutex_unlock(&lock);
    out->buttons = data.buttons;
    out->left_x = data.left_x;
    out->left_y = data.left_y;
    out->right_x = data.right_x;
    out->right_y = data.right_y;
    out->l2 = data.l2;
    out->r2 = data.r2;
    out->connected = data.connected;
}

void runtime_pad_set_remote(int player, const RuntimePadState *state, int connected) {
    if (player != 2) return;
    pthread_mutex_lock(&lock);
    const int wanted = connected && !physical[1].present;
    if (wanted && state) {
        remote_pad = *state;
    } else {
        remote_pad = (RuntimePadState){.left_x = 128, .left_y = 128, .right_x = 128, .right_y = 128};
    }
    const int was = remote_connected;
    remote_connected = wanted;
    if (!was && wanted) ++slots[1].connected_count;
    pthread_mutex_unlock(&lock);
    if (was != wanted) printf("Runtime: remote pad 2 %s\n", wanted ? "connected" : "released");
}

int runtime_pad_remote_ready(void) {
    pthread_mutex_lock(&lock);
    const int ready = remote_connected && slots[1].opened && !physical[1].present;
    pthread_mutex_unlock(&lock);
    return ready;
}

void runtime_pad_set_viewer(int on) {
    pthread_mutex_lock(&lock);
    viewer = on ? 1 : 0;
    pthread_mutex_unlock(&lock);
}

void runtime_pad_suppress(uint32_t buttons, unsigned milliseconds) {
    pthread_mutex_lock(&lock);
    suppressed_buttons = buttons;
    suppressed_until = now_us() + (uint64_t)milliseconds * 1000u;
    pthread_mutex_unlock(&lock);
}

int runtime_pad_physical_second(void) {
    pthread_mutex_lock(&lock);
    const int found = physical[1].present;
    pthread_mutex_unlock(&lock);
    return found;
}

static const RuntimeExport exports[] = {
    {"scePadGetHandle", pad_get_handle},
    {"scePadSetLightBar", pad_light_bar},
    {"scePadResetLightBar", pad_ok_handle},
    {"scePadInit", pad_init},
    {"scePadOpen", pad_open},
    {"scePadClose", pad_close},
    {"scePadReadState", pad_read_state},
    {"scePadRead", pad_read},
    {"scePadGetControllerInformation", pad_info},
    {"scePadSetVibration", pad_vibration},
    {"scePadDeviceClassGetExtendedInformation", pad_device_class_info},
    {"scePadDeviceClassParseData", pad_device_class_parse},
    {"scePadResetOrientation", pad_ok_handle},
    {"scePadSetAngularVelocityDeadbandState", pad_ok_handle_flag},
    {"scePadSetTiltCorrectionState", pad_ok_handle_flag},
    {"scePadSetMotionSensorState", pad_ok_handle_flag},
};

uintptr_t runtime_pad_resolve(const char *name) { return RUNTIME_LOOKUP(exports, name); }

void runtime_pad_report(void) {
    int present[MAX_PADS];
    pthread_mutex_lock(&lock);
    const size_t count = reads;
    for (int slot = 0; slot < MAX_PADS; ++slot) present[slot] = physical[slot].present;
    pthread_mutex_unlock(&lock);
    printf("Runtime: pad reads=%zu", count);
    for (int slot = 0; slot < MAX_PADS; ++slot)
        printf(", gamepad %d=%s", slot + 1, present[slot] ? "Android gamepad" : "none");
    putchar('\n');
}
