/* libScePad on up to four SDL3 gamepads (pad handle N is player N), with a keyboard fallback for
 * player 1. SDL events are pumped by the window thread (gpu/shim/window.cpp); here state is only sampled.
 *
 * Keyboard layout: sos_keys.c holds the defaults; the launcher's bindings in sons_of_sparta.ini and then SOS_KEY_MAP
 * (see apply_button_map) change them. */
#define _GNU_SOURCE
#include "runtime.h"
#include "dcpgpu.h"
#include "sos_keys.h"
#include "sos_pad_kind.h"
#include "sos_pad_mapping.h"
#include "sos_sdl_compat.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <SDL3/SDL.h>
#include <sys/stat.h>

#define ERR_INVALID_ARG ((int32_t)0x80920001)
#define ERR_INVALID_HANDLE ((int32_t)0x80920003)
#define ERR_ALREADY_OPENED ((int32_t)0x80920004)
#define ERR_NOT_INITIALIZED ((int32_t)0x80920005)
#define ERR_NO_HANDLE ((int32_t)0x80920008)
#define ERR_USER_NOT_LOGIN ((int32_t)0x809b0081)
#define ERR_INVALID_USER ((int32_t)0x809b0001)
#define ERR_INVALID_LIGHTBAR ((int32_t)0x80920006)
#define MAX_PADS 4
#define NOTE_PAD(api) runtime_history_note(api,"libScePad",(uintptr_t)__builtin_return_address(0))

enum {
    BTN_L3=0x2, BTN_R3=0x4, BTN_OPTIONS=0x8, BTN_UP=0x10, BTN_RIGHT=0x20, BTN_DOWN=0x40, BTN_LEFT=0x80,
    BTN_L2=0x100, BTN_R2=0x200, BTN_L1=0x400, BTN_R1=0x800, BTN_TRIANGLE=0x1000, BTN_CIRCLE=0x2000,
    BTN_CROSS=0x4000, BTN_SQUARE=0x8000, BTN_TOUCHPAD=0x100000,
};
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
    float pixel_density; uint16_t resolution_x, resolution_y;
    uint8_t dead_zone_left, dead_zone_right, connection_type, connected_count;
    uint8_t connected, pad[3];
    int32_t device_class;
    uint8_t reserve[8];
} ControllerInfo;
_Static_assert(sizeof(PadData)==120,"OrbisPadData layout");
_Static_assert(sizeof(PadTouch)==8,"OrbisPadTouch layout");
_Static_assert(__builtin_offsetof(PadData,touches)==60,"OrbisPadData touch offset");
_Static_assert(__builtin_offsetof(PadData,timestamp)==80,"OrbisPadData timestamp offset");
_Static_assert(sizeof(ControllerInfo)==28,"OrbisPadControllerInformation layout");

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static int initialized, sdl_ready;
static char keys_file[4200];
static size_t reads;
typedef struct {
    bool opened;
    int32_t user;
    SDL_Gamepad *gamepad;
    uint8_t connected_count;
    int hold_after_capture;
} PadSlot;
static PadSlot slots[MAX_PADS]; /* slots[N-1]: player N, pad handle N */
static RuntimePadState remote_pad; /* player 2, from the online friend */
static int remote_connected, raw_sample, viewer;
static uint32_t suppressed_buttons;
static uint64_t suppressed_until;

static uint64_t now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (uint64_t)t.tv_sec*1000000u+(uint64_t)t.tv_nsec/1000u; }
#define STICK_DEADZONE 0.10f
static uint8_t axis(int16_t v) {
    float f=(float)v/32767.f;
    if (f>1) f=1;
    if (f<-1) f=-1;
    f=fabsf(f)<=STICK_DEADZONE ? 0.f : (f>0 ? f-STICK_DEADZONE : f+STICK_DEADZONE)/(1.f-STICK_DEADZONE);
    int x=(int)lroundf(f*127.5f+127.5f);
    return (uint8_t)(x<0 ? 0 : x>255 ? 255 : x);
}
static uint8_t trigger(int16_t v) { int x=v>>7; return (uint8_t)(x<0 ? 0 : x>255 ? 255 : x); }
static uint16_t touch_axis(float v, int max) {
    return (uint16_t)(v<=0.0f ? 0 : v>=1.0f ? max : (int)(v*max+0.5f));
}
static void touch_click(PadData *d, int right) {
    d->buttons|=BTN_TOUCHPAD;
    d->touch_count=1;
    d->touches[0]=(PadTouch){.x=right ? 1440 : 480,.y=471,.id=0};
}

static bool gamepad_assigned(SDL_JoystickID id) {
    for (int i=0;i<MAX_PADS;++i) if (slots[i].gamepad && SDL_GetGamepadID(slots[i].gamepad)==id) return true;
    return false;
}
static int free_slot(void) {
    for (int i=0;i<MAX_PADS;++i) if (!slots[i].gamepad) return i;
    return -1;
}
static int pad_kind_of(SDL_Gamepad *g) {
    switch (SDL_GetGamepadType(g)) {
        case SDL_GAMEPAD_TYPE_PS5: return SOS_PAD_PLAYSTATION5;
        case SDL_GAMEPAD_TYPE_PS4: return SOS_PAD_PLAYSTATION4;
        case SDL_GAMEPAD_TYPE_XBOX360:
        case SDL_GAMEPAD_TYPE_XBOXONE: return SOS_PAD_XBOX;
        default: return SOS_PAD_OTHER;
    }
}
/* Tells the controller prompts which kind the first connected gamepad is; only when gamepads come or go, never per sample. */
static void publish_pad_kind(void) {
    int kind=SOS_PAD_NONE;
    for (int i=0;i<MAX_PADS && kind==SOS_PAD_NONE;++i) if (slots[i].gamepad) kind=pad_kind_of(slots[i].gamepad);
    sos_pad_kind_publish(kind);
}
/* Loads optional user/gamecontrollerdb.txt once after SDL gamepad init; SDL_GAMECONTROLLERCONFIG keeps priority. */
static void load_user_gamepad_mappings(void) {
    char path[4300], line[384];
    SDL_PathInfo info;
    if (!sos_gamepad_db_path(keys_file,path,sizeof(path)) || !SDL_GetPathInfo(path,&info)) return;
    const int added=info.type==SDL_PATHTYPE_DIRECTORY ? -1 : SDL_AddGamepadMappingsFromFile(path);
    const char *reason=info.type==SDL_PATHTYPE_DIRECTORY ? "not a regular file" : SDL_GetError();
    sos_gamepad_db_load_line(added,path,reason,line,sizeof(line));
    printf("%s\n",line);
}
static void log_unmapped_joysticks(void) {
    static SosUnmappedSeen seen;
    int count=0;
    SDL_JoystickID *ids=SDL_GetJoysticks(&count);
    sos_unmapped_forget_absent(&seen,ids,ids ? (size_t)count : 0);
    for (int j=0;ids && j<count;++j) {
        if (SDL_IsGamepad(ids[j]) || !sos_unmapped_first_sight(&seen,ids[j])) continue;
        char guid[33], line[384];
        SDL_GUIDToString(SDL_GetJoystickGUIDForID(ids[j]),guid,sizeof(guid));
        sos_unmapped_joystick_line(SDL_GetJoystickNameForID(ids[j]),guid,SDL_GetJoystickVendorForID(ids[j]),
                                   SDL_GetJoystickProductForID(ids[j]),line,sizeof(line));
        printf("%s\n",line);
    }
    SDL_free(ids);
}
/* Gives new gamepads, in SDL's order, the lowest slots without one; called under lock. A disconnected
 * gamepad frees its slot, but the player stays logged in, as on the PS4. */
static void refresh_gamepads(void) {
    if (!sdl_ready) {
        if (!SDL_WasInit(SDL_INIT_GAMEPAD)) sos_prepare_sdl_gamepad();
        sdl_ready = SDL_WasInit(SDL_INIT_GAMEPAD) ? 1 : SDL_InitSubSystem(SDL_INIT_GAMEPAD) ? 1 : -1;
        if (sdl_ready>0) load_user_gamepad_mappings();
    }
    if (sdl_ready<0) return;
    int changed=0;
    for (int i=0;i<MAX_PADS;++i) {
        if (!slots[i].gamepad || SDL_GamepadConnected(slots[i].gamepad)) continue;
        printf("Runtime: gamepad %d disconnected\n",i+1);
        SDL_CloseGamepad(slots[i].gamepad);
        slots[i].gamepad=NULL;
        changed=1;
    }
    if (changed) publish_pad_kind();
    static uint64_t last_scan, last_unmapped_scan;
    const uint64_t now=now_us();
    if (!last_unmapped_scan || now-last_unmapped_scan>=250000) {
        last_unmapped_scan=now;
        log_unmapped_joysticks();
    }
    if (free_slot()<0 || (last_scan && now-last_scan<250000)) return;
    last_scan=now;
    int count=0;
    SDL_JoystickID *ids=SDL_GetGamepads(&count);
    for (int j=0;ids && j<count && free_slot()>=0;++j) {
        if (gamepad_assigned(ids[j])) continue;
        SDL_Gamepad *g=SDL_OpenGamepad(ids[j]);
        if (!g) continue;
        const int slot=free_slot();
        slots[slot].gamepad=g;
        ++slots[slot].connected_count;
        const unsigned vendor=SDL_GetGamepadVendor(g), product=SDL_GetGamepadProduct(g);
        printf("Runtime: gamepad %d connected: %s (%04x:%04x%s)\n",slot+1,SDL_GetGamepadName(g),vendor,product,
               vendor==0x28de && product==0x11ff ? ", Steam Input virtual gamepad" : "");
        runtime_user_login(slot+1);
        changed=1;
    }
    SDL_free(ids);
    if (changed) publish_pad_kind();
}
/* Button sources: a host button or key and the PS4 button it presses. The defaults below can be
 * changed per PS4 button with SOS_PAD_MAP (gamepad) and SOS_KEY_MAP (keyboard), e.g.
 * SOS_KEY_MAP="cross=Q,square=Left Shift" or SOS_PAD_MAP="cross=b,circle=a": comma-separated
 * <ps4 button>=<SDL key or gamepad button name>. A mapped PS4 button loses its default sources.
 * Sticks and the touchpad keys are set by the launcher only. */
static const struct { const char *name; uint32_t ps; } ps_names[]={
    {"cross",BTN_CROSS}, {"circle",BTN_CIRCLE}, {"square",BTN_SQUARE}, {"triangle",BTN_TRIANGLE},
    {"l1",BTN_L1}, {"r1",BTN_R1}, {"l2",BTN_L2}, {"r2",BTN_R2}, {"l3",BTN_L3}, {"r3",BTN_R3},
    {"options",BTN_OPTIONS}, {"touchpad",BTN_TOUCHPAD},
    {"up",BTN_UP}, {"down",BTN_DOWN}, {"left",BTN_LEFT}, {"right",BTN_RIGHT},
};
typedef struct { int source; uint32_t ps; } ButtonSource;
typedef struct { ButtonSource entries[48]; size_t count; } ButtonMap;
static ButtonMap pad_map={{
    {SDL_GAMEPAD_BUTTON_SOUTH,BTN_CROSS}, {SDL_GAMEPAD_BUTTON_EAST,BTN_CIRCLE},
    {SDL_GAMEPAD_BUTTON_WEST,BTN_SQUARE}, {SDL_GAMEPAD_BUTTON_NORTH,BTN_TRIANGLE},
    {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,BTN_L1}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,BTN_R1},
    {SDL_GAMEPAD_BUTTON_LEFT_STICK,BTN_L3}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK,BTN_R3},
    {SDL_GAMEPAD_BUTTON_START,BTN_OPTIONS}, {SDL_GAMEPAD_BUTTON_BACK,BTN_TOUCHPAD},
    {SDL_GAMEPAD_BUTTON_TOUCHPAD,BTN_TOUCHPAD},
    {SDL_GAMEPAD_BUTTON_DPAD_UP,BTN_UP}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN,BTN_DOWN},
    {SDL_GAMEPAD_BUTTON_DPAD_LEFT,BTN_LEFT}, {SDL_GAMEPAD_BUTTON_DPAD_RIGHT,BTN_RIGHT},
},15};
/* Back is Share/Create on a DualShock 4 or DualSense, which have a real touchpad; elsewhere it is View/Select. */
static bool back_is_touchpad=true;
static ButtonMap key_map;
static SosKeyMap keys={.skip_dialogue_button=SDL_GAMEPAD_BUTTON_INVALID};
void runtime_pad_set_settings(const char *settings_file) { snprintf(keys_file,sizeof(keys_file),"%s",settings_file ? settings_file : ""); }

static const struct { SosKeyAction action; uint32_t ps; } key_buttons[]={
    {SOS_KEY_CROSS,BTN_CROSS}, {SOS_KEY_CIRCLE,BTN_CIRCLE}, {SOS_KEY_SQUARE,BTN_SQUARE}, {SOS_KEY_TRIANGLE,BTN_TRIANGLE},
    {SOS_KEY_L1,BTN_L1}, {SOS_KEY_R1,BTN_R1}, {SOS_KEY_L2,BTN_L2}, {SOS_KEY_R2,BTN_R2},
    {SOS_KEY_L3,BTN_L3}, {SOS_KEY_R3,BTN_R3}, {SOS_KEY_OPTIONS,BTN_OPTIONS},
    {SOS_KEY_DPAD_UP,BTN_UP}, {SOS_KEY_DPAD_DOWN,BTN_DOWN}, {SOS_KEY_DPAD_LEFT,BTN_LEFT}, {SOS_KEY_DPAD_RIGHT,BTN_RIGHT},
};
static void load_key_map(void) {
    sos_keys_load(keys_file,&keys);
    key_map.count=0;
    for (size_t i=0;i<sizeof(key_buttons)/sizeof(*key_buttons);++i)
        key_map.entries[key_map.count++]=(ButtonSource){keys.scancode[key_buttons[i].action],key_buttons[i].ps};
}

static char *trim(char *text) {
    while (*text==' ' || *text=='\t') ++text;
    char *end=text+strlen(text);
    while (end>text && (end[-1]==' ' || end[-1]=='\t' || end[-1]=='\r' || end[-1]=='\n')) *--end=0;
    return text;
}

/* Applies a SOS_PAD_MAP/SOS_KEY_MAP value; returns how many entries were used. Bad entries are
 * logged and skipped, so their PS4 button keeps its default. */
static int apply_button_map(ButtonMap *map, const char *spec, bool keyboard) {
    if (!spec || !*spec) return 0;
    char copy[1024];
    snprintf(copy,sizeof(copy),"%s",spec);
    int used=0;
    char *entry=copy;
    while (entry) {
        char *next=strchr(entry,',');
        if (next) *next++=0;
        char *eq=strchr(entry,'=');
        if (!eq) {
            if (*trim(entry)) printf("Runtime: pad map: ignored '%s' (expected button=name)\n",trim(entry));
            entry=next;
            continue;
        }
        *eq=0;
        const char *button=trim(entry), *name=trim(eq+1);
        entry=next;
        uint32_t ps=0;
        for (size_t i=0;i<sizeof(ps_names)/sizeof(*ps_names);++i) if (!SDL_strcasecmp(button,ps_names[i].name)) ps=ps_names[i].ps;
        const int source=!*name ? -1 : keyboard ? (int)SDL_GetScancodeFromName(name) : (int)SDL_GetGamepadButtonFromString(name);
        if (!ps || source<=(keyboard ? (int)SDL_SCANCODE_UNKNOWN : (int)SDL_GAMEPAD_BUTTON_INVALID)) {
            printf("Runtime: pad map: ignored '%s=%s'\n",button,name);
            continue;
        }
        if (!keyboard && ps==BTN_TOUCHPAD) back_is_touchpad=false;
        size_t kept=0;
        for (size_t i=0;i<map->count;++i) if (map->entries[i].ps!=ps) map->entries[kept++]=map->entries[i];
        map->count=kept;
        if (map->count<sizeof(map->entries)/sizeof(*map->entries)) map->entries[map->count++]=(ButtonSource){source,ps};
        ++used;
    }
    return used;
}

static void load_button_maps(void) {
    static bool loaded;
    if (loaded) return;
    loaded=true;
    load_key_map();
    const int pad=apply_button_map(&pad_map,getenv("SOS_PAD_MAP"),false);
    const int keys=apply_button_map(&key_map,getenv("SOS_KEY_MAP"),true);
    if (pad || keys) printf("Runtime: pad map: %d gamepad and %d keyboard buttons remapped\n",pad,keys);
}

static void key_axis(uint8_t *axis, bool negative, bool positive) {
    if (negative || positive) *axis=(uint8_t)(128-(negative ? 128 : 0)+(positive ? 127 : 0));
}
/* Player 1 is always connected: the keyboard stands in for a missing gamepad. Player 2 may be the online friend. */
static bool slot_connected(int slot) {
    if (slot==0) return 1;
    return slot>0 && slot<MAX_PADS && (slots[slot].gamepad || (slot==1 && remote_connected));
}

int runtime_pad_slot_human(int slot) {
    if (slot==0) return 1;
    return slot>0 && slot<MAX_PADS && slots[slot].gamepad;
}
/* The online menu's combination belongs to the overlay from the moment both are held until both are released, so a
 * half release never reaches the game. */
static bool online_chord_active(int slot, SDL_Gamepad *g, const SosPadChord *chord) {
    static bool latched[MAX_PADS];
    const bool bound=chord->first>=0;
    const bool first=bound && SDL_GetGamepadButton(g,(SDL_GamepadButton)chord->first);
    const bool second=bound && SDL_GetGamepadButton(g,(SDL_GamepadButton)chord->second);
    if (first && second) latched[slot]=true;
    else if (!first && !second) latched[slot]=false;
    return latched[slot];
}

static void sample_host(int slot, PadData *d) {
    memset(d,0,sizeof(*d));
    d->left_x=d->left_y=d->right_x=d->right_y=128;
    d->orientation[3]=1.0f;
    d->timestamp=now_us();
    refresh_gamepads();
    SDL_Gamepad *g=slots[slot].gamepad;
    d->connected=slot_connected(slot);
    d->connected_count=slots[slot].connected_count ? slots[slot].connected_count : d->connected;
    if (slot==1 && !g && remote_connected) {
        d->buttons=remote_pad.buttons;
        d->left_x=remote_pad.left_x; d->left_y=remote_pad.left_y;
        d->right_x=remote_pad.right_x; d->right_y=remote_pad.right_y;
        d->l2=remote_pad.l2; d->r2=remote_pad.r2;
        return;
    }
    if (dcpgpu_overlay_captures_input()) return; /* settings menu open: neutral input */

    const bool *k=slot==0 && SDL_WasInit(SDL_INIT_VIDEO) ? SDL_GetKeyboardState(NULL) : NULL;
    load_button_maps();
    /* A touchscreen under Gamescope (SteamOS) is player 1's touchpad: its contacts come first, a controller touchpad
     * fills what is left of the two, and a tap adds the touchpad click. Elsewhere there are none. */
    if (slot==0) {
        uint16_t tx[2], ty[2]; uint8_t tid[2]; uint32_t tap=0;
        const int screen=dcpgpu_touchscreen_sample(tx,ty,tid,&tap);
        for (int i=0;i<screen && i<2;++i) d->touches[d->touch_count++]=(PadTouch){.x=tx[i],.y=ty[i],.id=tid[i]};
        d->buttons|=tap;
    }
    if (g) {
        const SosPadChord *online=sos_online_chord(keys.online_chord);
        const bool chord=online_chord_active(slot,g,online);
        const int kind=pad_kind_of(g);
        const bool playstation=kind==SOS_PAD_PLAYSTATION4 || kind==SOS_PAD_PLAYSTATION5;
        for (size_t i=0;i<pad_map.count;++i) {
            const int source=pad_map.entries[i].source;
            if (playstation && back_is_touchpad && source==SDL_GAMEPAD_BUTTON_BACK && pad_map.entries[i].ps==BTN_TOUCHPAD) continue;
            if (chord && (source==online->first || source==online->second)) continue;
            if (SDL_GetGamepadButton(g,(SDL_GamepadButton)source)) d->buttons|=pad_map.entries[i].ps;
        }
        const uint32_t mapped=d->buttons;
        d->left_x=axis(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_LEFTX)); d->left_y=axis(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_LEFTY));
        d->right_x=axis(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_RIGHTX)); d->right_y=axis(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_RIGHTY));
        d->l2=trigger(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_LEFT_TRIGGER)); d->r2=trigger(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
        if (d->l2>30) d->buttons|=BTN_L2;
        if (d->r2>30) d->buttons|=BTN_R2;
        if (mapped & BTN_L2) d->l2=255;
        if (mapped & BTN_R2) d->r2=255;
        if (SDL_GetNumGamepadTouchpads(g)>0) {
            const int fingers=SDL_GetNumGamepadTouchpadFingers(g,0);
            for (int finger=0;finger<fingers && d->touch_count<2;++finger) {
                bool down=false;
                float x=0, y=0;
                if (SDL_GetGamepadTouchpadFinger(g,0,finger,&down,&x,&y,NULL) && down) {
                    d->touches[d->touch_count++]=(PadTouch){.x=touch_axis(x,1919),
                        .y=touch_axis(y,942),.id=(uint8_t)finger};
                }
            }
        }
        // Back/Select on pads without a touch surface is a left-side click.
        if ((d->buttons & BTN_TOUCHPAD) && !d->touch_count) touch_click(d,0);
    }
    /* The keyboard works with or without a gamepad: its buttons add to the pad's, and a stick
     * follows the keys only while one of them is held. */
    if (!k) return;
    for (size_t i=0;i<key_map.count;++i) if (k[key_map.entries[i].source]) d->buttons|=key_map.entries[i].ps;
    if (k[keys.scancode[SOS_KEY_TOUCHPAD_LEFT]]) touch_click(d,0);
    if ((d->buttons & BTN_TOUCHPAD) && !d->touch_count) touch_click(d,0); /* a remapped touchpad key */
    if (k[keys.scancode[SOS_KEY_TOUCHPAD_RIGHT]]) touch_click(d,1);
    if (d->buttons & BTN_L2) d->l2=255;
    if (d->buttons & BTN_R2) d->r2=255;
    key_axis(&d->left_x,k[keys.scancode[SOS_KEY_LEFT_STICK_LEFT]],k[keys.scancode[SOS_KEY_LEFT_STICK_RIGHT]]);
    key_axis(&d->left_y,k[keys.scancode[SOS_KEY_LEFT_STICK_UP]],k[keys.scancode[SOS_KEY_LEFT_STICK_DOWN]]);
    key_axis(&d->right_x,k[keys.scancode[SOS_KEY_RIGHT_STICK_LEFT]],k[keys.scancode[SOS_KEY_RIGHT_STICK_RIGHT]]);
    key_axis(&d->right_y,k[keys.scancode[SOS_KEY_RIGHT_STICK_UP]],k[keys.scancode[SOS_KEY_RIGHT_STICK_DOWN]]);
}

/* SOS_PAD_FILE=<file>: scripted input for automated runs. The file holds whitespace-separated
 * tokens, re-read when it changes: button names (cross circle square triangle l1 r1 l2 r2 l3 r3
 * options touchpad touchpad_left touchpad_right up down left right) are held while listed;
 * touchpad defaults to a left-side click; lx= ly= rx= ry= (0..255) override
 * the sticks. An empty file releases everything. */
static struct { uint32_t buttons; int stick[4]; int touch_side; } injected={0,{-1,-1,-1,-1},-1};
static int replay_armed;      /* 1 while a SOS_PAD_REPLAY recording plays, 2 once it ended */
static uint64_t replay_start; /* 0: (re)start at the next sample */
static void read_inject(void) {
    static const char *path; static int checked; static uint64_t last_check; static struct timespec mtime;
    if (!checked) { path=getenv("SOS_PAD_FILE"); checked=1; }
    if (!path || !*path) return;
    uint64_t now=now_us();
    if (now-last_check<20000) return;
    last_check=now;
    struct stat st;
    if (stat(path,&st)!=0) return;
#ifdef _WIN32
    /* Whole-second mtimes: the size tells two edits within a second apart. */
    if (st.st_mtime==mtime.tv_sec && st.st_size==mtime.tv_nsec) return;
    mtime=(struct timespec){st.st_mtime,(long)st.st_size};
#else
    if (st.st_mtim.tv_sec==mtime.tv_sec && st.st_mtim.tv_nsec==mtime.tv_nsec) return;
    mtime=st.st_mtim;
#endif
    FILE *f=fopen(path,"r");
    if (!f) return;
    static const char *sticks[]={"lx=","ly=","rx=","ry="};
    injected.buttons=0;
    injected.touch_side=-1;
    for (int i=0;i<4;++i) injected.stick[i]=-1;
    char token[64];
    while (fscanf(f,"%63s",token)==1) {
        if (!strcmp(token,"replay") && replay_armed!=1) { replay_armed=1; replay_start=0; } /* SOS_PAD_REPLAY */
        if (!strcmp(token,"touchpad_left") || !strcmp(token,"touchpad_right")) {
            injected.buttons|=BTN_TOUCHPAD;
            injected.touch_side=!strcmp(token,"touchpad_right");
        }
        for (size_t i=0;i<sizeof(ps_names)/sizeof(*ps_names);++i) if (!strcmp(token,ps_names[i].name)) injected.buttons|=ps_names[i].ps;
        for (int i=0;i<4;++i) if (!strncmp(token,sticks[i],3)) { int v=atoi(token+3); injected.stick[i]=v<0 ? 0 : v>255 ? 255 : v; }
    }
    fclose(f);
    printf("Runtime: pad file: buttons 0x%x sticks %d %d %d %d\n",injected.buttons,
           injected.stick[0],injected.stick[1],injected.stick[2],injected.stick[3]);
}
/* SOS_PAD_RECORD=<file>: F9 starts and stops recording the pad state (gamepad or keyboard) with
 * the time since F9; SOS_PAD_REPLAY=<file> plays such a recording back, started by the token
 * "replay" in SOS_PAD_FILE (scripted tests repeat a route the player ran once). Lines: ms buttons
 * lx ly rx ry l2 r2, written when the state changes. */
typedef struct { uint32_t ms, buttons; uint8_t axes[4], l2, r2; } PadSample;
static FILE *record_file;
static uint64_t record_start;
static PadSample record_last;
static void record_sample(const PadData *d) {
    static const char *path; static int checked, f9_was_down;
    if (!checked) { path=getenv("SOS_PAD_RECORD"); checked=1; }
    if (!path || !*path || !sdl_ready) return;
    const bool *k=SDL_GetKeyboardState(NULL);
    const int f9=k && k[SDL_SCANCODE_F9];
    if (f9 && !f9_was_down) {
        if (record_file) {
            fclose(record_file); record_file=NULL;
            printf("Runtime: pad recording stopped (%s)\n",path);
        } else if ((record_file=fopen(path,"w"))) {
            record_start=now_us();
            memset(&record_last,0xff,sizeof(record_last));
            printf("Runtime: pad recording started (%s, F9 stops)\n",path);
        }
    }
    f9_was_down=f9;
    if (!record_file) return;
    PadSample s={(uint32_t)((now_us()-record_start)/1000),d->buttons,
                 {d->left_x,d->left_y,d->right_x,d->right_y},d->l2,d->r2};
    if (s.buttons==record_last.buttons && !memcmp(s.axes,record_last.axes,4) &&
        s.l2==record_last.l2 && s.r2==record_last.r2) return;
    record_last=s;
    fprintf(record_file,"%u %u %u %u %u %u %u %u\n",s.ms,s.buttons,s.axes[0],s.axes[1],s.axes[2],
            s.axes[3],s.l2,s.r2);
    fflush(record_file);
}
static PadSample *replay; static size_t replay_count, replay_next;
static void replay_sample(PadData *d) {
    if (!replay_armed) return;
    if (!replay_start) {
        static int loaded;
        if (!loaded) {
            loaded=1;
            const char *path=getenv("SOS_PAD_REPLAY");
            FILE *f=path ? fopen(path,"r") : NULL;
            PadSample s; unsigned v[8]; size_t cap=0;
            while (f && fscanf(f,"%u %u %u %u %u %u %u %u",&v[0],&v[1],&v[2],&v[3],&v[4],&v[5],&v[6],&v[7])==8) {
                s=(PadSample){v[0],v[1],{(uint8_t)v[2],(uint8_t)v[3],(uint8_t)v[4],(uint8_t)v[5]},(uint8_t)v[6],(uint8_t)v[7]};
                if (replay_count==cap && !(replay=realloc(replay,(cap=cap ? cap*2 : 1024)*sizeof(*replay)))) break;
                replay[replay_count++]=s;
            }
            if (f) fclose(f);
            printf("Runtime: pad replay of %zu samples from %s\n",replay_count,path ? path : "(unset)");
        }
        replay_start=now_us();
        replay_next=0;
    }
    const uint32_t ms=(uint32_t)((now_us()-replay_start)/1000);
    while (replay_next<replay_count && replay[replay_next].ms<=ms) ++replay_next;
    if (!replay_next) return;
    if (replay_next==replay_count && ms>replay[replay_count-1].ms+500) {
        if (replay_armed==1) { puts("Runtime: pad replay finished"); replay_armed=2; }
        return;
    }
    const PadSample *s=&replay[replay_next-1];
    d->buttons=s->buttons;
    d->left_x=s->axes[0]; d->left_y=s->axes[1]; d->right_x=s->axes[2]; d->right_y=s->axes[3];
    d->l2=s->l2; d->r2=s->r2;
}
/* Buttons of player 1's gamepad and keyboard as mapped, even while the overlay holds the game neutral. */
static uint32_t host_buttons(void) {
    uint32_t buttons=0;
    load_button_maps();
    refresh_gamepads();
    SDL_Gamepad *g=slots[0].gamepad;
    if (g) for (size_t i=0;i<pad_map.count;++i)
        if (SDL_GetGamepadButton(g,(SDL_GamepadButton)pad_map.entries[i].source)) buttons|=pad_map.entries[i].ps;
    const bool *k=SDL_WasInit(SDL_INIT_VIDEO) ? SDL_GetKeyboardState(NULL) : NULL;
    if (k) for (size_t i=0;i<key_map.count;++i) if (k[key_map.entries[i].source]) buttons|=key_map.entries[i].ps;
    return buttons;
}
/* Buttons for the port's save list (sceSaveDataDialog), polled by the overlay every frame while
 * it is open: the game stops reading the pad during the dialog. Gamepad and keyboard as mapped,
 * scripted input, and the left stick as up/down. */
static uint32_t list_buttons(void) {
    pthread_mutex_lock(&lock);
    read_inject();
    uint32_t buttons=host_buttons()|injected.buttons;
    SDL_Gamepad *g=slots[0].gamepad;
    if (g) {
        const int y=SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_LEFTY);
        if (y<-16000) buttons|=BTN_UP;
        else if (y>16000) buttons|=BTN_DOWN;
    }
    if (injected.stick[1]>=0 && injected.stick[1]<64) buttons|=BTN_UP;
    else if (injected.stick[1]>192) buttons|=BTN_DOWN;
    pthread_mutex_unlock(&lock);
    return buttons;
}
/* Skip Dialogue's own key and button (RUNTIME_SKIP_FROM_*), read before the game's PS4 mapping. A key shared with a menu
 * belongs to the menu. */
static int skip_dialogue_held(void) {
    const int key=keys.scancode[SOS_KEY_HOTKEY_SKIP_DIALOGUE];
    const bool *k=SDL_WasInit(SDL_INIT_VIDEO) ? SDL_GetKeyboardState(NULL) : NULL;
    if (k && key>SDL_SCANCODE_UNKNOWN && key!=keys.scancode[SOS_KEY_HOTKEY_CHEATS_MENU] &&
        key!=keys.scancode[SOS_KEY_HOTKEY_WINDOW_MODE] && key!=keys.scancode[SOS_KEY_HOTKEY_ONLINE_MENU] && k[key]) return RUNTIME_SKIP_FROM_KEYBOARD;
    SDL_Gamepad *g=slots[0].gamepad;
    return g && keys.skip_dialogue_button>SDL_GAMEPAD_BUTTON_INVALID &&
           keys.skip_dialogue_button<SDL_GAMEPAD_BUTTON_COUNT &&
           SDL_GetGamepadButton(g,(SDL_GamepadButton)keys.skip_dialogue_button) ? RUNTIME_SKIP_FROM_GAMEPAD : 0;
}

static void sample_player1_scripts(PadData *d) {
    record_sample(d);
    read_inject();
    replay_sample(d);
    d->buttons|=injected.buttons;
    if (injected.touch_side>=0) touch_click(d,injected.touch_side);
    else if ((d->buttons & BTN_TOUCHPAD) && !d->touch_count) touch_click(d,0);
    if (injected.buttons & BTN_L2) d->l2=255;
    if (injected.buttons & BTN_R2) d->r2=255;
    uint8_t *axes[4]={&d->left_x,&d->left_y,&d->right_x,&d->right_y};
    for (int i=0;i<4;++i) if (injected.stick[i]>=0) *axes[i]=(uint8_t)injected.stick[i];
}

static void sample(int slot, PadData *d) {
    PadSlot *s=&slots[slot];
    sample_host(slot,d);
    /* After the menu or the text dialog closes, buttons still held (the Cross that accepted a
     * name) stay hidden until released: the game would take them as a new press. */
    if (dcpgpu_overlay_captures_input()) {
        s->hold_after_capture=1;
        d->buttons=0;
        d->left_x=d->left_y=d->right_x=d->right_y=128;
        d->l2=d->r2=0;
        d->touch_count=0;
        return;
    }
    if (slot==0) sample_player1_scripts(d);
    if (s->hold_after_capture) {
        if (d->buttons || (slot==0 && skip_dialogue_held())) d->buttons=0;
        else s->hold_after_capture=0;
    }
    if (slot==0 && suppressed_buttons && d->timestamp<suppressed_until) d->buttons&=~suppressed_buttons;
    if (viewer) { /* the host's game is on screen: this PC's own game gets nothing, the pad goes to the host */
        d->buttons=0;
        d->left_x=d->left_y=d->right_x=d->right_y=128;
        d->l2=d->r2=0;
        d->touch_count=0;
    }
}

/* SOS_INPUT_LATENCY_TRACE=1: from the host press the window thread saw to the game's first read of it. */
static void trace_read(const PadData *d) {
    static uint32_t last_buttons;
    static uint64_t window_start, last_press, presses, sum_ns, max_ns, window_reads;
    if (!dcpgpu_latency_trace_enabled()) return;
    const uint64_t now=SDL_GetTicksNS(), press=dcpgpu_latency_press_ns();
    if (!window_start) window_start=now;
    ++window_reads;
    if ((d->buttons & ~last_buttons) && press && press!=last_press && press<=now) {
        last_press=press; ++presses; sum_ns+=now-press;
        if (now-press>max_ns) max_ns=now-press;
    }
    last_buttons=d->buttons;
    if (now-window_start<5000000000ull) return;
    printf("Latency trace: pad: %.0f reads/s; host press -> game read avg %.1f ms, max %.1f ms (%llu presses)\n",
           window_reads/((now-window_start)/1e9),presses ? sum_ns/1e6/presses : 0.0,max_ns/1e6,(unsigned long long)presses);
    window_start=now; presses=sum_ns=max_ns=window_reads=0;
}

static ABI int32_t pad_init(void) {
    pthread_mutex_lock(&lock); initialized=1; pthread_mutex_unlock(&lock);
    dcpgpu_choice_set_input(list_buttons);
    return 0;
}
/* The slot of an open pad handle, or -1. */
static int open_slot(int32_t handle) { return handle>=1 && handle<=MAX_PADS && slots[handle-1].opened ? handle-1 : -1; }
static ABI int32_t pad_open(int32_t user, int32_t type, int32_t index, const void *param) {
    NOTE_PAD("scePadOpen");
    (void)param;
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (user<0) return ERR_INVALID_USER;
    if (type!=0 && type!=2) return ERR_INVALID_ARG; /* standard / special port */
    if (index) return ERR_INVALID_ARG;
    const int player=runtime_user_player(user);
    if (!player) return ERR_USER_NOT_LOGIN;
    pthread_mutex_lock(&lock);
    PadSlot *s=&slots[player-1];
    const bool already=s->opened;
    if (!already) { s->opened=true; s->user=user; }
    pthread_mutex_unlock(&lock);
    if (already) return ERR_ALREADY_OPENED;
    printf("Runtime: pad %d opened for user %d (%s)\n",player,user,player==1 ? "SDL gamepad or keyboard" : "SDL gamepad");
    return player;
}
static void (*skip_dialogue_observer)(int down, int blocked, uint64_t source);

void runtime_pad_set_skip_dialogue_observer(void (*observer)(int down, int blocked, uint64_t source)) {
    skip_dialogue_observer=observer;
}

static ABI int32_t pad_close(int32_t handle) {
    const int slot=open_slot(handle);
    if (slot<0) return ERR_INVALID_HANDLE;
    pthread_mutex_lock(&lock);
    if (slots[slot].gamepad) SDL_RumbleGamepad(slots[slot].gamepad,0,0,0);
    slots[slot].opened=false;
    if (slot==0 && skip_dialogue_observer) skip_dialogue_observer(0,1,0);
    pthread_mutex_unlock(&lock);
    return 0;
}
static ABI int32_t pad_read_state(int32_t handle, PadData *data) {
    if (!data) return ERR_INVALID_ARG;
    const int slot=open_slot(handle);
    if (slot<0) return ERR_INVALID_HANDLE;
    pthread_mutex_lock(&lock);
    sample(slot,data); ++reads;
    if (slot==0) {
        trace_read(data);
        if (skip_dialogue_observer) {
            const uint32_t focus=dcpgpu_input_focus();
            const int blocked=slots[0].hold_after_capture || !(focus & 1u) || dcpgpu_overlay_captures_input();
            const uint32_t device=slots[0].gamepad ? SDL_GetGamepadID(slots[0].gamepad) : 0;
            skip_dialogue_observer(skip_dialogue_held(),blocked,((uint64_t)focus << 32) | device);
        }
    }
    pthread_mutex_unlock(&lock);
    return 0;
}
/* Buffered read: the port samples once per call, so one entry is returned. */
static ABI int32_t pad_read(int32_t handle, PadData *data, int32_t count) {
    if (!data || count<1 || count>64) return ERR_INVALID_ARG;
    if (open_slot(handle)<0) return ERR_INVALID_HANDLE;
    pad_read_state(handle,data);
    return 1;
}
static ABI int32_t pad_info(int32_t handle, ControllerInfo *info) {
    NOTE_PAD("scePadGetControllerInformation");
    const int slot=open_slot(handle);
    if (slot<0) return ERR_INVALID_HANDLE;
    if (!info) return ERR_INVALID_ARG;
    memset(info,0,sizeof(*info));
    info->pixel_density=44.86f; info->resolution_x=1920; info->resolution_y=943;
    info->dead_zone_left=info->dead_zone_right=2;
    info->connection_type=0; info->device_class=0;
    pthread_mutex_lock(&lock);
    refresh_gamepads();
    info->connected=slot_connected(slot);
    info->connected_count=slots[slot].connected_count ? slots[slot].connected_count : info->connected;
    pthread_mutex_unlock(&lock);
    return 0;
}
typedef struct { int32_t device_class; uint8_t reserved[4]; uint8_t class_data[12]; } DeviceClassExtendedInformation;
_Static_assert(sizeof(DeviceClassExtendedInformation)==20,"pad device class layout");
static ABI int32_t pad_device_class_info(int32_t handle, DeviceClassExtendedInformation *info) {
    NOTE_PAD("scePadDeviceClassGetExtendedInformation");
    if (open_slot(handle)<0) return ERR_INVALID_HANDLE;
    if (!info) return ERR_INVALID_ARG;
    memset(info,0,sizeof(*info));
    return 0;
}
static ABI int32_t pad_device_class_parse(int32_t handle, const void *data, void *out) {
    NOTE_PAD("scePadDeviceClassParseData");
    (void)data;
    (void)out;
    return open_slot(handle)<0 ? ERR_INVALID_HANDLE : 0;
}
static ABI int32_t pad_vibration(int32_t handle, const uint8_t *param) {
    const int slot=open_slot(handle);
    if (slot<0) return ERR_INVALID_HANDLE;
    if (!param) return ERR_INVALID_ARG;
    pthread_mutex_lock(&lock);
    refresh_gamepads();
    SDL_Gamepad *g=slots[slot].gamepad;
    if (g) SDL_RumbleGamepad(g,(uint16_t)(param[0]*257),(uint16_t)(param[1]*257),1000);
    pthread_mutex_unlock(&lock);
    return 0;
}
static ABI int32_t pad_ok_handle(int32_t handle) { return open_slot(handle)>=0 ? 0 : ERR_INVALID_HANDLE; }
static ABI int32_t pad_ok_handle_flag(int32_t handle, uint8_t flag) { (void)flag; return pad_ok_handle(handle); }

/* ScePadLightBarParam {r, g, b, reserved}: shown on gamepads that have a light (the game colours each local player). */
static void set_light(int slot, uint8_t r, uint8_t g, uint8_t b) {
    pthread_mutex_lock(&lock);
    refresh_gamepads();
    if (slots[slot].gamepad) SDL_SetGamepadLED(slots[slot].gamepad, r, g, b);
    pthread_mutex_unlock(&lock);
}
static ABI int32_t pad_light_bar(int32_t handle, const uint8_t *rgb) {
    const int slot=open_slot(handle);
    if (slot<0) return ERR_INVALID_HANDLE;
    if (!rgb) return ERR_INVALID_ARG;
    if (rgb[0]<0xD && rgb[1]<0xD && rgb[2]<0xD) return ERR_INVALID_LIGHTBAR;
    set_light(slot,rgb[0],rgb[1],rgb[2]);
    return 0;
}
/* The PS4's colour for each user: blue, red, green, pink. */
static ABI int32_t pad_reset_light_bar(int32_t handle) {
    static const uint8_t colors[MAX_PADS][3]={{0,0,255},{255,0,0},{0,255,0},{255,0,255}};
    const int slot=open_slot(handle);
    if (slot<0) return ERR_INVALID_HANDLE;
    set_light(slot,colors[slot][0],colors[slot][1],colors[slot][2]);
    return 0;
}
/* scePadGetHandle: the handle scePadOpen returned for this user's standard port. */
static ABI int32_t pad_get_handle(int32_t user, int32_t type, int32_t index) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if ((type!=0 && type!=2) || index) return ERR_INVALID_ARG;
    int32_t handle=ERR_NO_HANDLE;
    pthread_mutex_lock(&lock);
    for (int i=0;i<MAX_PADS;++i) if (slots[i].opened && slots[i].user==user) handle=i+1;
    pthread_mutex_unlock(&lock);
    return handle;
}
void runtime_pad_sample(int player, RuntimePadState *out) {
    if (!out) return;
    memset(out,0,sizeof(*out));
    if (player<1 || player>MAX_PADS) return;
    /* Two instances on one PC share the physical pads: only the focused window may send them anywhere. */
    if (dcpgpu_overlay_captures_input() || !(dcpgpu_input_focus() & 1u)) {
        out->left_x=out->left_y=out->right_x=out->right_y=128;
        out->connected=1;
        return;
    }
    PadData data;
    pthread_mutex_lock(&lock);
    raw_sample=1;
    sample_host(player-1,&data);
    raw_sample=0;
    pthread_mutex_unlock(&lock);
    out->buttons=data.buttons;
    out->left_x=data.left_x; out->left_y=data.left_y;
    out->right_x=data.right_x; out->right_y=data.right_y;
    out->l2=data.l2; out->r2=data.r2;
    out->connected=data.connected;
}
void runtime_pad_set_remote(int player, const RuntimePadState *state, int connected) {
    if (player!=2) return;
    pthread_mutex_lock(&lock);
    const int wanted=connected && !slots[1].gamepad;
    if (wanted && state) {
        remote_pad.buttons=state->buttons;
        remote_pad.left_x=state->left_x; remote_pad.left_y=state->left_y;
        remote_pad.right_x=state->right_x; remote_pad.right_y=state->right_y;
        remote_pad.l2=state->l2; remote_pad.r2=state->r2;
    } else {
        remote_pad=(RuntimePadState){.left_x=128,.left_y=128,.right_x=128,.right_y=128};
    }
    const int was=remote_connected;
    remote_connected=wanted;
    if (!was && wanted) ++slots[1].connected_count;
    pthread_mutex_unlock(&lock);
    if (was!=wanted) printf("Runtime: remote pad 2 %s\n", wanted ? "connected" : "released");
}
int runtime_pad_remote_ready(void) {
    pthread_mutex_lock(&lock);
    const int ready=remote_connected && slots[1].opened && !slots[1].gamepad;
    pthread_mutex_unlock(&lock);
    return ready;
}

void runtime_pad_set_viewer(int on) {
    pthread_mutex_lock(&lock);
    viewer=on ? 1 : 0;
    pthread_mutex_unlock(&lock);
}
void runtime_pad_suppress(uint32_t buttons, unsigned milliseconds) {
    pthread_mutex_lock(&lock);
    suppressed_buttons=buttons;
    suppressed_until=now_us()+(uint64_t)milliseconds*1000u;
    pthread_mutex_unlock(&lock);
}
int runtime_pad_physical_second(void) {
    pthread_mutex_lock(&lock);
    const int found=slots[1].gamepad!=NULL;
    pthread_mutex_unlock(&lock);
    return found;
}

static const RuntimeExport exports[]={
    {"scePadGetHandle",pad_get_handle},
    {"scePadSetLightBar",pad_light_bar}, {"scePadResetLightBar",pad_reset_light_bar},
    {"scePadInit",pad_init}, {"scePadOpen",pad_open}, {"scePadClose",pad_close},
    {"scePadReadState",pad_read_state}, {"scePadRead",pad_read},
    {"scePadGetControllerInformation",pad_info}, {"scePadSetVibration",pad_vibration},
    {"scePadDeviceClassGetExtendedInformation",pad_device_class_info},
    {"scePadDeviceClassParseData",pad_device_class_parse},
    {"scePadResetOrientation",pad_ok_handle},
    {"scePadSetAngularVelocityDeadbandState",pad_ok_handle_flag}, {"scePadSetTiltCorrectionState",pad_ok_handle_flag},
    {"scePadSetMotionSensorState",pad_ok_handle_flag},
};
uintptr_t runtime_pad_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
void runtime_pad_report(void) {
    char line[512];
    int used=snprintf(line,sizeof(line),"Runtime: pad reads=%zu",reads);
    for (int i=0;i<MAX_PADS && used>0 && (size_t)used<sizeof(line);++i)
        used+=snprintf(line+used,sizeof(line)-(size_t)used,", gamepad %d=%s",i+1,
                       slots[i].gamepad ? SDL_GetGamepadName(slots[i].gamepad) : "none");
    printf("%s\n",line);
}
