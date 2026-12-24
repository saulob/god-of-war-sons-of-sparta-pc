// A scripted pad for the desktop peers; src/runtime_pad.c needs SDL gamepads and is tested by tools/pad_input_tests.c.
#include <mutex>

#include "crossplay_pad.h"

extern "C" int runtime_user_player(int32_t user);

namespace {
std::mutex pad_mutex;
RuntimePadState own{0, 128, 128, 128, 128, 0, 0, 1}, remote{0, 128, 128, 128, 128, 0, 0, 0};
bool remote_connected = false;
}  // namespace

extern "C" {
void crossplay_pad_start(void) {}
void crossplay_hold(unsigned buttons, int left_x, int r2) {
    std::lock_guard lock(pad_mutex);
    own.buttons = buttons;
    own.left_x = uint8_t(left_x);
    own.r2 = uint8_t(r2);
}
int crossplay_gamepad(int) { return 0; }
int crossplay_game_reads_second(RuntimePadState* out) {
    std::lock_guard lock(pad_mutex);
    *out = remote;
    return remote_connected && runtime_user_player(2) == 2;
}
void runtime_pad_sample(int player, RuntimePadState* out) {
    std::lock_guard lock(pad_mutex);
    *out = player == 1 ? own : RuntimePadState{0, 128, 128, 128, 128, 0, 0, 0};
}
void runtime_pad_set_remote(int player, const RuntimePadState* state, int connected) {
    if (player != 2) return;
    std::lock_guard lock(pad_mutex);
    remote_connected = connected != 0;
    remote = connected && state ? *state : RuntimePadState{0, 128, 128, 128, 128, 0, 0, 0};
}
void runtime_pad_set_viewer(int) {}
int runtime_pad_remote_ready(void) {
    std::lock_guard lock(pad_mutex);
    return remote_connected && runtime_user_player(2) == 2;
}
int runtime_pad_physical_second(void) { return 0; }
}
