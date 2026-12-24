/* The Android pad adapter in a crossplay peer: the on-screen controller and a gamepad as the JNI bridge drives them, and the
 * second player through the guest's own scePadOpen and scePadReadState. */
#include "../../android/native/runtime_pad_android.c"
#undef printf

#include "crossplay_pad.h"

#define CROSSPLAY_GAMEPAD 10

uint32_t dcpgpu_input_focus(void) { return 1; }
int dcpgpu_overlay_captures_input(void) { return 0; }
int dcpgpu_controller_rumble(void) { return 0; }
void dcpgpu_choice_set_input(uint32_t (*buttons)(void)) { (void)buttons; }
void sos_pad_kind_publish(int kind) { (void)kind; }

typedef ABI int32_t (*PadInit)(void);
typedef ABI int32_t (*PadOpen)(int32_t, int32_t, int32_t, const void *);
typedef ABI int32_t (*PadReadState)(int32_t, PadData *);

static PadOpen open_pad;
static PadReadState read_state;
static int32_t second_handle = -1;

void crossplay_pad_start(void) {
    const PadInit init = (PadInit)runtime_pad_resolve("scePadInit");
    open_pad = (PadOpen)runtime_pad_resolve("scePadOpen");
    read_state = (PadReadState)runtime_pad_resolve("scePadReadState");
    runtime_pad_android_virtual_enabled(1);
    init();
    open_pad(1, 0, 0, NULL);
}

void crossplay_hold(unsigned buttons, int left_x, int r2) {
    runtime_pad_android_virtual(buttons, 0, left_x, 128, -1, -1, 0, r2);
}

int crossplay_gamepad(int down) {
    const int32_t id = CROSSPLAY_GAMEPAD, number = 1;
    const uint64_t identity = 100;
    runtime_pad_android_devices(&id, &identity, &number, 1);
    return runtime_pad_android_key(CROSSPLAY_GAMEPAD, DCP_AKEY_BUTTON_A, down);
}

int crossplay_game_reads_second(RuntimePadState *out) {
    PadData data;
    memset(out, 0, sizeof(*out));
    if (runtime_user_player(2) != 2) return 0;
    if (second_handle < 0) second_handle = open_pad(2, 0, 0, NULL);
    if (second_handle < 0 || read_state(second_handle, &data) != 0) return 0;
    out->buttons = data.buttons;
    out->left_x = data.left_x;
    out->left_y = data.left_y;
    out->r2 = data.r2;
    out->connected = data.connected;
    return data.connected;
}
