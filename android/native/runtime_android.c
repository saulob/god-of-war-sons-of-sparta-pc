/* SPDX-License-Identifier: GPL-2.0-or-later
 * The desktop log lifecycle on Android: the launcher owns the session log file. */
#include "dcp_android_log.h"
#include "runtime.h"
#include "runtime_log.h"

#include <stdio.h>
#include <string.h>

/* The desktop log lifecycle on Android: the launcher creates the session log and dcp_log_capture_stdio sends stdout
 * and stderr into it, so the runtime only names that file and flushes. */
static char session_path[4096];
static int copy_session_path(char *path, size_t size) {
    const char *current = dcp_log_path();
    if (current && current[0]) snprintf(session_path, sizeof(session_path), "%s", current);
    if (path && size) snprintf(path, size, "%s", session_path);
    return session_path[0] != 0;
}
int runtime_log_create(const char *dir, const char *file, char *path, size_t size, void **handle) {
    (void)dir; (void)file;
    if (handle) *handle = NULL;
    return copy_session_path(path, size);
}
int runtime_log_start(const char *dir, const char *file, char *path, size_t size) {
    (void)dir; (void)file;
    return copy_session_path(path, size);
}
int runtime_log_continue(const char *file, char *path, size_t size) {
    (void)file;
    return copy_session_path(path, size);
}
int runtime_log_write_direct(const char *text) {
    if (!text) return 0;
    dcp_log_block(text);
    return 1;
}
void runtime_log_flush(void) { fflush(NULL); }
void runtime_log_drain(void) {}
int runtime_log_echo_nonblocking(int fd) { (void)fd; return -1; }
void runtime_log_release(void) { fflush(NULL); }
int runtime_log_should_remove(int detailed, int clean, int crashed) { (void)detailed; (void)clean; (void)crashed; return 0; }
void runtime_log_set_detailed(int enabled) { (void)enabled; }
void runtime_log_mark_clean_exit(void) {}
void runtime_log_mark_crash(void) {}
void runtime_log_set_session_path(const char *path) { snprintf(session_path, sizeof(session_path), "%s", path ? path : ""); }
const char *runtime_log_session_path(void) { return session_path; }
void runtime_log_finalize(void) { fflush(NULL); }
void runtime_log_install_cleanup(void) {}
