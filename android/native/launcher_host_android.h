/* SPDX-License-Identifier: GPL-2.0-or-later
 * The desktop launcher on LauncherActivity's surface (launcher_host_android.cpp), for jni_bridge.cpp. Every function
 * but sos_launcher_android_run is called from the activity's thread and returns at once. */
#ifndef SOS_ANDROID_LAUNCHER_HOST_H
#define SOS_ANDROID_LAUNCHER_HOST_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct ANativeWindow;

/* Longest link or driver command handed to the activity, without its terminating zero. */
#define SOS_LAUNCHER_ANDROID_TEXT_MAX 2048

/* Runs the launcher for the installed game in `game_dir` (android/native/game_import.h layout) with the launcher's
 * pictures under `base_dir`; blocks until Play (1), Quit (0) or an error (-1). */
int sos_launcher_android_run(const char *game_dir, const char *base_dir);

/* The activity's surface (one reference, which the launcher then owns and releases), or NULL once it is destroyed.
 * 0 when the launcher did not let go of the previous surface within 2 seconds. */
int sos_launcher_android_surface(struct ANativeWindow *window);

/* action: 0 down, 1 move, 2 up, 3 cancel, 4 the gesture's first finger down; x and y in 0..1 of the surface. */
void sos_launcher_android_touch(int action, int finger, float x, float y);
void sos_launcher_android_text(const char *utf8);
/* NativeBridge's key numbers: 0 Backspace, 1 Enter, 2 Delete, 3 Left, 4 Right, 5 Tab, 6 to 9 D-pad up, down, left,
 * right, 10 activate, 11 cancel, 12 L1, 13 R1. */
void sos_launcher_android_key(int key);
void sos_launcher_android_back(void);
void sos_launcher_android_focus(int focused);
/* Ends a running launcher as its Quit button does. */
void sos_launcher_android_quit(void);
/* 1 while a text field has the focus: the activity shows the system keyboard. */
int sos_launcher_android_wants_text(void);
/* Ends the edit of the focused field, keeping its text. */
void sos_launcher_android_hide_keyboard(void);
/* The screen the launcher asked for, once (0 none, 1 import package, 2 import folder, 3 recovery tools). */
int sos_launcher_android_action(void);
/* The next link to open, text to copy to the system clipboard or GPU Driver command, once: 1 with it in `out` (size at least
 * SOS_LAUNCHER_ANDROID_TEXT_MAX + 1), 0 when there is none or `out` is too small (it stays queued). */
int sos_launcher_android_take_link(char *out, size_t size);
int sos_launcher_android_take_copy(char *out, size_t size);
int sos_launcher_android_take_driver_command(char *out, size_t size);
/* The activity's answer to a driver command; `catalog` NULL or empty keeps the last catalog. */
void sos_launcher_android_driver_result(int ok, const char *message, const char *catalog);
/* The picker's answer: a package document's descriptor (the launcher then owns it), the app copy of a chosen folder,
 * the folder copy's progress, or nothing to install (cancelled, or failed with `detail`). */
void sos_launcher_android_pick_package(int fd);
void sos_launcher_android_pick_folder(const char *path);
void sos_launcher_android_pick_progress(int64_t done, int64_t total);
void sos_launcher_android_pick_ended(int cancelled, const char *detail);
/* A listed folder waiting for the Install Game confirmation: its param.sfo, unpacked size and largest file. */
void sos_launcher_android_pick_folder_scanned(const uint8_t *sfo, size_t sfo_size, int64_t payload, int64_t largest);
/* The volumes the activity listed (StorageVolumes.java), sent at start and whenever storage is mounted or removed. */
void sos_launcher_android_volumes(const char *listing);
/* The launcher's next request to the activity's storage code, once: 1 with "volumes", "copy\t<root>" or "forget" in
 * `out`, 0 when there is none. */
int sos_launcher_android_take_storage_request(char *out, size_t size);
/* 1 while a game storage operation runs. */
int sos_launcher_android_busy(void);
/* 1 once after the launcher's Cancel during a folder copy. */
int sos_launcher_android_pick_cancel_requested(void);
/* Pixels of the surface the system keyboard covers, the display density (Android's DisplayMetrics.density) and the
 * system font size (Configuration.fontScale). */
void sos_launcher_android_layout(int keyboard_covers, float density, float font_scale);

#ifdef __cplusplus
}
#endif
#endif
