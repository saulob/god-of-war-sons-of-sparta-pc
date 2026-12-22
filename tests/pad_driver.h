/* A production pad adapter under the Skip Dialogue test: its inputs, and the game's own scePadReadState. */
#ifndef SOS_TEST_PAD_DRIVER_H
#define SOS_TEST_PAD_DRIVER_H

#include <stdint.h>

typedef enum { PAD_DRIVER_KEYBOARD, PAD_DRIVER_GAMEPAD, PAD_DRIVER_SCREEN, PAD_DRIVER_ORIGINS } PadDriverOrigin;
typedef enum { PAD_DRIVER_SKIP, PAD_DRIVER_CONFIRM, PAD_DRIVER_WEST } PadDriverButton;

void pad_driver_start(void (*observer)(int down, int blocked, uint64_t source));
const char *pad_driver_name(void);
int pad_driver_has(PadDriverOrigin origin);
void pad_driver_hold(PadDriverOrigin origin, PadDriverButton button, int down);
void pad_driver_gamepad(int connected);
/* Saves another controller button for Skip Dialogue; 0 is the default (Y / Triangle), 1 is X / Square. */
void pad_driver_bind(int west);
/* One read by the game: the PS4 buttons it got. */
uint32_t pad_driver_read(void);

#endif
