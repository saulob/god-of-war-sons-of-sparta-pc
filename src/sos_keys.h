/* Keyboard bindings: the actions, their defaults and the saved key names, shared by the launcher, the runtime pad
 * and the video core. Keys are SDL scancodes, saved as the shadPS4 names (space, lshift, f10, pgup...) or SDL's own
 * lowercase names for the rest. Skip Dialogue's controller button is one saved gamepad button name beside them. */
#ifndef SOS_KEYS_H
#define SOS_KEYS_H

#include <stddef.h>
#include <string.h>

#include <SDL3/SDL_gamepad.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SOS_KEY_LEFT_STICK_UP, SOS_KEY_LEFT_STICK_DOWN, SOS_KEY_LEFT_STICK_LEFT, SOS_KEY_LEFT_STICK_RIGHT,
    SOS_KEY_RIGHT_STICK_UP, SOS_KEY_RIGHT_STICK_DOWN, SOS_KEY_RIGHT_STICK_LEFT, SOS_KEY_RIGHT_STICK_RIGHT,
    SOS_KEY_CROSS, SOS_KEY_CIRCLE, SOS_KEY_SQUARE, SOS_KEY_TRIANGLE,
    SOS_KEY_L1, SOS_KEY_R1, SOS_KEY_L2, SOS_KEY_R2, SOS_KEY_L3, SOS_KEY_R3,
    SOS_KEY_DPAD_UP, SOS_KEY_DPAD_DOWN, SOS_KEY_DPAD_LEFT, SOS_KEY_DPAD_RIGHT,
    SOS_KEY_OPTIONS, SOS_KEY_TOUCHPAD_LEFT, SOS_KEY_TOUCHPAD_RIGHT,
    SOS_KEY_HOTKEY_CHEATS_MENU, SOS_KEY_HOTKEY_WINDOW_MODE, SOS_KEY_HOTKEY_SKIP_DIALOGUE, SOS_KEY_HOTKEY_ONLINE_MENU,
    SOS_KEY_COUNT
} SosKeyAction;

#define SOS_KEY_FIRST_HOTKEY SOS_KEY_HOTKEY_CHEATS_MENU

/* Skip Dialogue's controller button: the gamepad button (SDL_GAMEPAD_BUTTON_NORTH by default, Y / Triangle / the
 * Nintendo X position) saved beside the keyboard bindings. */
#define SOS_SKIP_DIALOGUE_BUTTON_KEY "gamepad_skip_dialogue"
#define SOS_SKIP_DIALOGUE_BUTTON_DEFAULT "north"

/* The online menu's controller combination, one saved preset name. Index 0 is the default. */
#define SOS_ONLINE_CHORD_KEY "controller_online_menu"

typedef struct {
    const char *name;
    const char *label;
    int first, second; /* gamepad buttons; -1 for Off */
} SosPadChord;

static const SosPadChord sos_online_chords[] = {
    {"l3+r3", "L3 + R3", SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK},
    {"back+r3", "View / Back + R3", SDL_GAMEPAD_BUTTON_BACK, SDL_GAMEPAD_BUTTON_RIGHT_STICK},
    {"back+l3", "View / Back + L3", SDL_GAMEPAD_BUTTON_BACK, SDL_GAMEPAD_BUTTON_LEFT_STICK},
    {"l1+r3", "L1 + R3", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_STICK},
    {"r1+l3", "R1 + L3", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_LEFT_STICK},
    {"off", "Off", -1, -1},
};

#define SOS_ONLINE_CHORD_COUNT ((int)(sizeof(sos_online_chords) / sizeof(sos_online_chords[0])))

/* -1 when the name is no preset. */
static inline int sos_online_chord_from_name(const char *name) {
    for (int i = 0; name && i < SOS_ONLINE_CHORD_COUNT; ++i)
        if (!strcmp(name, sos_online_chords[i].name)) return i;
    return -1;
}

static inline const SosPadChord *sos_online_chord(int index) {
    return &sos_online_chords[index >= 0 && index < SOS_ONLINE_CHORD_COUNT ? index : 0];
}

typedef struct {
    const char *ini_key; /* the line in sons_of_sparta.ini */
    const char *label;   /* the launcher's row */
    int default_scancode;
} SosKeyInfo;

extern const SosKeyInfo sos_key_actions[SOS_KEY_COUNT];

typedef struct { int scancode[SOS_KEY_COUNT]; int skip_dialogue_button; int online_chord; } SosKeyMap;

void sos_keys_defaults(SosKeyMap *map);

/* The scancode a saved name stands for (case-insensitive), or 0 when it names no bindable key. */
int sos_key_from_name(const char *name);
/* False for no key and for Escape, which cancels a capture. */
int sos_key_bindable(int scancode);
/* The name saved for a scancode, written to `buffer`; empty when the key is not bindable. */
const char *sos_key_name(int scancode, char *buffer, size_t size);

/* The gamepad button a saved name stands for (case-insensitive), or -1 when it names no bindable button. */
int sos_pad_button_from_name(const char *name);
/* The name saved for a gamepad button, written to `buffer`; empty when the button is not bindable. */
const char *sos_pad_button_name(int button, char *buffer, size_t size);
/* The PS4 button bit a gamepad button drives in the runtime pad's SDL layout; 0 for one without a PS4 button. */
unsigned sos_pad_button_ps4_bit(int button);

/* Applies one saved line to the map; false when the key is not an action or the value names no bindable key. */
int sos_keys_apply(SosKeyMap *map, const char *ini_key, const char *value);
/* Defaults, then every valid binding in the sons_of_sparta.ini at `path`; a missing file or line keeps the default. */
void sos_keys_load(const char *path, SosKeyMap *map);

#ifdef __cplusplus
}
#endif

#endif
