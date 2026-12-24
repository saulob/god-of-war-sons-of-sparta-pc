// The controllers of a crossplay peer: this player's own, and the second player as the simulated game reads it.
#pragma once

#include <stdint.h>

#include "runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

void crossplay_pad_start(void);
// Holds PS4 buttons, the left stick's X and R2 on this player's controller; on Android, on the on-screen controller.
void crossplay_hold(unsigned buttons, int left_x, int r2);
// Android: Cross on a physical gamepad through its Android key code; 0 where the peer has none.
int crossplay_gamepad(int down);
// 1 while the game sees a connected second player; the state is what its pad read returns.
int crossplay_game_reads_second(RuntimePadState *out);

#ifdef __cplusplus
}
#endif
