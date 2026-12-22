#include "sos_keys.h"

#include "dcp_pad_buttons.h"

#include <SDL3/SDL.h>
#include <string.h>

const SosKeyInfo sos_key_actions[SOS_KEY_COUNT] = {
    {"key_left_stick_up", "Left stick up", SDL_SCANCODE_W},
    {"key_left_stick_down", "Left stick down", SDL_SCANCODE_S},
    {"key_left_stick_left", "Left stick left", SDL_SCANCODE_A},
    {"key_left_stick_right", "Left stick right", SDL_SCANCODE_D},
    {"key_right_stick_up", "Right stick up", SDL_SCANCODE_UP},
    {"key_right_stick_down", "Right stick down", SDL_SCANCODE_DOWN},
    {"key_right_stick_left", "Right stick left", SDL_SCANCODE_LEFT},
    {"key_right_stick_right", "Right stick right", SDL_SCANCODE_RIGHT},
    {"key_cross", "Cross (A)", SDL_SCANCODE_SPACE},
    {"key_circle", "Circle (B)", SDL_SCANCODE_LSHIFT},
    {"key_square", "Square (X)", SDL_SCANCODE_E},
    {"key_triangle", "Triangle (Y)", SDL_SCANCODE_Q},
    {"key_l1", "L1", SDL_SCANCODE_1},
    {"key_r1", "R1", SDL_SCANCODE_3},
    {"key_l2", "L2", SDL_SCANCODE_R},
    {"key_r2", "R2", SDL_SCANCODE_F},
    {"key_l3", "L3", SDL_SCANCODE_Z},
    {"key_r3", "R3", SDL_SCANCODE_C},
    {"key_dpad_up", "D-pad up", SDL_SCANCODE_I},
    {"key_dpad_down", "D-pad down", SDL_SCANCODE_K},
    {"key_dpad_left", "D-pad left", SDL_SCANCODE_J},
    {"key_dpad_right", "D-pad right", SDL_SCANCODE_L},
    {"key_options", "Options (Start)", SDL_SCANCODE_RETURN},
    {"key_touchpad_left", "Touchpad left (Back)", SDL_SCANCODE_TAB},
    {"key_touchpad_right", "Touchpad right", SDL_SCANCODE_BACKSPACE},
    {"hotkey_cheats_menu", "Cheats menu", SDL_SCANCODE_F10},
    {"hotkey_window_mode", "Window mode", SDL_SCANCODE_F11},
    {"hotkey_skip_dialogue", "Skip Dialogue", SDL_SCANCODE_G},
    {"hotkey_online_menu", "Online menu", SDL_SCANCODE_F9},
};

/* SDL's own names for the buttons a shortcut may use, saved as they are so a later SDL keeps reading them. */
static const struct { const char *name; int button; } pad_aliases[] = {
    {"south", SDL_GAMEPAD_BUTTON_SOUTH}, {"east", SDL_GAMEPAD_BUTTON_EAST},
    {"west", SDL_GAMEPAD_BUTTON_WEST}, {"north", SDL_GAMEPAD_BUTTON_NORTH},
    {"back", SDL_GAMEPAD_BUTTON_BACK}, {"guide", SDL_GAMEPAD_BUTTON_GUIDE},
    {"start", SDL_GAMEPAD_BUTTON_START},
    {"leftstick", SDL_GAMEPAD_BUTTON_LEFT_STICK}, {"rightstick", SDL_GAMEPAD_BUTTON_RIGHT_STICK},
    {"leftshoulder", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER}, {"rightshoulder", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
    {"dpup", SDL_GAMEPAD_BUTTON_DPAD_UP}, {"dpdown", SDL_GAMEPAD_BUTTON_DPAD_DOWN},
    {"dpleft", SDL_GAMEPAD_BUTTON_DPAD_LEFT}, {"dpright", SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
    {"misc1", SDL_GAMEPAD_BUTTON_MISC1}, {"touchpad", SDL_GAMEPAD_BUTTON_TOUCHPAD},
};

static const struct { const char *name; int scancode; } aliases[] = {
    {"space", SDL_SCANCODE_SPACE}, {"enter", SDL_SCANCODE_RETURN}, {"tab", SDL_SCANCODE_TAB},
    {"backspace", SDL_SCANCODE_BACKSPACE}, {"delete", SDL_SCANCODE_DELETE}, {"insert", SDL_SCANCODE_INSERT},
    {"home", SDL_SCANCODE_HOME}, {"end", SDL_SCANCODE_END},
    {"pgup", SDL_SCANCODE_PAGEUP}, {"pgdown", SDL_SCANCODE_PAGEDOWN},
    {"up", SDL_SCANCODE_UP}, {"down", SDL_SCANCODE_DOWN}, {"left", SDL_SCANCODE_LEFT}, {"right", SDL_SCANCODE_RIGHT},
    {"lshift", SDL_SCANCODE_LSHIFT}, {"rshift", SDL_SCANCODE_RSHIFT},
    {"lctrl", SDL_SCANCODE_LCTRL}, {"rctrl", SDL_SCANCODE_RCTRL},
    {"lalt", SDL_SCANCODE_LALT}, {"ralt", SDL_SCANCODE_RALT},
    {"kp0", SDL_SCANCODE_KP_0}, {"kp1", SDL_SCANCODE_KP_1}, {"kp2", SDL_SCANCODE_KP_2}, {"kp3", SDL_SCANCODE_KP_3},
    {"kp4", SDL_SCANCODE_KP_4}, {"kp5", SDL_SCANCODE_KP_5}, {"kp6", SDL_SCANCODE_KP_6}, {"kp7", SDL_SCANCODE_KP_7},
    {"kp8", SDL_SCANCODE_KP_8}, {"kp9", SDL_SCANCODE_KP_9}, {"kpperiod", SDL_SCANCODE_KP_PERIOD},
    {"kpslash", SDL_SCANCODE_KP_DIVIDE}, {"kpasterisk", SDL_SCANCODE_KP_MULTIPLY},
    {"kpminus", SDL_SCANCODE_KP_MINUS}, {"kpplus", SDL_SCANCODE_KP_PLUS}, {"kpenter", SDL_SCANCODE_KP_ENTER},
};

int sos_key_bindable(int scancode) {
    if (scancode <= SDL_SCANCODE_UNKNOWN || scancode >= SDL_SCANCODE_COUNT || scancode == SDL_SCANCODE_ESCAPE) return 0;
    const char *name = SDL_GetScancodeName((SDL_Scancode)scancode);
    return name && *name;
}

int sos_pad_button_from_name(const char *name) {
    if (!name || !*name) return -1;
    for (size_t i=0;i<sizeof(pad_aliases)/sizeof(*pad_aliases);++i)
        if (!SDL_strcasecmp(name,pad_aliases[i].name)) return pad_aliases[i].button;
    const int button=(int)SDL_GetGamepadButtonFromString(name);
    return button>SDL_GAMEPAD_BUTTON_INVALID && button<SDL_GAMEPAD_BUTTON_COUNT ? button : -1;
}

const char *sos_pad_button_name(int button, char *buffer, size_t size) {
    if (!buffer) return buffer;
    if (size) buffer[0]=0;
    if (!size || button<=SDL_GAMEPAD_BUTTON_INVALID || button>=SDL_GAMEPAD_BUTTON_COUNT) return buffer;
    for (size_t i=0;i<sizeof(pad_aliases)/sizeof(*pad_aliases);++i) {
        if (pad_aliases[i].button==button) { SDL_strlcpy(buffer,pad_aliases[i].name,size); return buffer; }
    }
    const char *name=SDL_GetGamepadStringForButton((SDL_GamepadButton)button);
    SDL_strlcpy(buffer,name ? name : "",size);
    return buffer;
}

unsigned sos_pad_button_ps4_bit(int button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return BTN_CROSS;
    case SDL_GAMEPAD_BUTTON_EAST: return BTN_CIRCLE;
    case SDL_GAMEPAD_BUTTON_WEST: return BTN_SQUARE;
    case SDL_GAMEPAD_BUTTON_NORTH: return BTN_TRIANGLE;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return BTN_L1;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return BTN_R1;
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: return BTN_L3;
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return BTN_R3;
    case SDL_GAMEPAD_BUTTON_START: return BTN_OPTIONS;
    case SDL_GAMEPAD_BUTTON_BACK: case SDL_GAMEPAD_BUTTON_TOUCHPAD: return BTN_TOUCHPAD;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return BTN_UP;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return BTN_DOWN;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return BTN_LEFT;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return BTN_RIGHT;
    default: return 0;
    }
}

int sos_key_from_name(const char *name) {
    if (!name || !*name) return 0;
    int scancode=SDL_SCANCODE_UNKNOWN;
    for (size_t i=0;i<sizeof(aliases)/sizeof(*aliases);++i) if (!SDL_strcasecmp(name,aliases[i].name)) scancode=aliases[i].scancode;
    if (!scancode) scancode=(int)SDL_GetScancodeFromName(name);
    return sos_key_bindable(scancode) ? scancode : 0;
}

const char *sos_key_name(int scancode, char *buffer, size_t size) {
    if (size) buffer[0]=0;
    if (!sos_key_bindable(scancode) || !size) return buffer;
    for (size_t i=0;i<sizeof(aliases)/sizeof(*aliases);++i) {
        if (aliases[i].scancode==scancode) { SDL_strlcpy(buffer,aliases[i].name,size); return buffer; }
    }
    SDL_strlcpy(buffer,SDL_GetScancodeName((SDL_Scancode)scancode),size);
    for (char *c=buffer;*c;++c) if (*c>='A' && *c<='Z') *c=(char)(*c-'A'+'a');
    return buffer;
}

void sos_keys_defaults(SosKeyMap *map) {
    for (int i=0;i<SOS_KEY_COUNT;++i) map->scancode[i]=sos_key_actions[i].default_scancode;
    map->skip_dialogue_button=sos_pad_button_from_name(SOS_SKIP_DIALOGUE_BUTTON_DEFAULT);
    map->online_chord=0;
}

int sos_keys_apply(SosKeyMap *map, const char *ini_key, const char *value) {
    if (!strcmp(ini_key,SOS_SKIP_DIALOGUE_BUTTON_KEY)) {
        const int button=sos_pad_button_from_name(value);
        if (button<0) return 0;
        map->skip_dialogue_button=button;
        return 1;
    }
    if (!strcmp(ini_key,SOS_ONLINE_CHORD_KEY)) {
        const int chord=sos_online_chord_from_name(value);
        if (chord<0) return 0;
        map->online_chord=chord;
        return 1;
    }
    for (int i=0;i<SOS_KEY_COUNT;++i) {
        if (strcmp(ini_key,sos_key_actions[i].ini_key)) continue;
        const int scancode=sos_key_from_name(value);
        if (!scancode) return 0;
        map->scancode[i]=scancode;
        return 1;
    }
    return 0;
}

static char *trim(char *text) {
    while (*text==' ' || *text=='\t') ++text;
    char *end=text+strlen(text);
    while (end>text && (end[-1]==' ' || end[-1]=='\t' || end[-1]=='\r')) *--end=0;
    return text;
}

void sos_keys_load(const char *path, SosKeyMap *map) {
    sos_keys_defaults(map);
    size_t size=0;
    char *text=path && *path ? (char *)SDL_LoadFile(path,&size) : NULL;
    if (!text) return;
    char *line=text;
    while (line && *line) {
        char *next=strchr(line,'\n');
        if (next) *next++=0;
        char *eq=strchr(line,'=');
        if (eq && *trim(line)!='#') {
            *eq=0;
            char *value=trim(eq+1);
            char *comment=strstr(value," #");
            if (comment) *comment=0;
            sos_keys_apply(map,trim(line),trim(value));
        }
        line=next;
    }
    SDL_free(text);
}
