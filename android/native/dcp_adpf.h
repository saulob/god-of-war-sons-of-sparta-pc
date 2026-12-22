/* SPDX-License-Identifier: GPL-2.0-or-later
 * Android Performance Hints (ADPF) for the game's tick and frame threads. Every call is safe before configure,
 * after shutdown and on Android versions without the API. */
#ifndef DCP_ADPF_H
#define DCP_ADPF_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { DCP_ADPF_TICK = 0, DCP_ADPF_FRAME = 1 };

/* Starts a fresh run, on by itself where the phone supports it. For diagnosis only, SOS_ADPF=0 or
 * `adb shell setprop debug.sos.adpf 0` turns it off. */
void dcp_adpf_configure(void);
void dcp_adpf_register_current_thread(int group);
void dcp_adpf_unregister_current_thread(void);
/* Guest threads: Unity's render thread and its task executor join the frame group; another name leaves it. */
void dcp_adpf_guest_thread_named(const char *name);
void dcp_adpf_on_flip(void);
void dcp_adpf_set_background(int background);
void dcp_adpf_shutdown(void);
/* One line for the session log and bug reports; DCP_ADPF_DESCRIBE_SIZE holds all of it. */
enum { DCP_ADPF_DESCRIBE_SIZE = 1024 };
void dcp_adpf_describe(char *out, size_t size);

#ifdef __cplusplus
}
#endif
#endif
