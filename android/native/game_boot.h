/* SPDX-License-Identifier: GPL-2.0-or-later
 * The game boot of the Android game process: SoS's own loader (src/loader.c) on a game thread, with the stop, cancel
 * and report handling the game screen needs. */
#ifndef SOS_ANDROID_GAME_BOOT_H
#define SOS_ANDROID_GAME_BOOT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Boots the installed game from `game_dir` and returns when it stops; the report says how far it got. 0 for a clean
 * guest exit or Exit Game; an Exit Game that left a game already frozen is not clean. */
int dcp_game_boot(const char *game_dir, char *report, size_t report_size);
/* Stops a running boot after any save in progress; returns at once. */
void dcp_game_boot_cancel(void);
int dcp_game_save_busy(void);
/* A session the player would lose by leaving the game screen: online co-op or a save being written. */
int dcp_game_background_blocked(void);
/* Exit Game on Android: the cancel path, so the game screen returns to the launcher. 1 when this call started it. */
int dcp_game_boot_request_exit(void);
int dcp_game_exit_requested(void);
/* 1 when the game had stopped presenting frames before Exit Game was chosen. */
int dcp_game_exit_frozen(void);
/* 1 once a running boot recorded a stop or waits for a save to stop. */
int dcp_game_boot_stopping(void);
int dcp_game_gpu_active(void);
uint64_t dcp_game_last_pss_kib(void);
/* Async-signal-safe: the guest and boot context of a fatal signal, for the fault log. */
size_t dcp_game_boot_describe_fault(int sig, void *info, void *context, char *out, size_t size);
void dcp_game_boot_guest_section(int entering);

#ifdef __cplusplus
}
#endif
#endif
