#include "startup_overlay.h"
#include "startup_phase.h"
#include <stdatomic.h>

static atomic_int state;
static atomic_int drawn;
static _Thread_local int pending_draw;

void sos_startup_overlay_begin(int enabled) {
    int expected = SOS_OVERLAY_OFF;
    atomic_compare_exchange_strong(&state, &expected, enabled ? SOS_OVERLAY_SKIPPING : SOS_OVERLAY_DONE);
}

void sos_startup_overlay_scene(void) {
    int expected = SOS_OVERLAY_SKIPPING;
    atomic_compare_exchange_strong(&state, &expected, SOS_OVERLAY_LOADING);
}

void sos_startup_overlay_ready(void) {
    int old = atomic_load(&state);
    while (old == SOS_OVERLAY_SKIPPING || old == SOS_OVERLAY_LOADING) {
        if (atomic_compare_exchange_weak(&state, &old, SOS_OVERLAY_READY)) {
            sos_startup_milestone("title readiness signaled");
            return;
        }
    }
}

void sos_startup_overlay_cancel(void) { atomic_store(&state, SOS_OVERLAY_DONE); }
int sos_startup_overlay_state(void) { return atomic_load(&state); }
const char *sos_startup_overlay_text(int value) {
    if (value == SOS_OVERLAY_SKIPPING) return "Skipping intro...";
    if (value == SOS_OVERLAY_LOADING || value == SOS_OVERLAY_READY) return "Loading main menu...";
    return "";
}
int sos_startup_overlay_stack_fps(int fps_shown, int fps_corner) { return fps_shown && fps_corner == 0; }

void sos_startup_overlay_drawn(void) {
    pending_draw = 1;
}

void sos_startup_overlay_presented(int success, int title_frame) {
    if (success && pending_draw && !atomic_exchange(&drawn, 1)) sos_startup_milestone("startup overlay displayed");
    pending_draw = 0;
    if (!success || !title_frame) return;
    int expected = SOS_OVERLAY_READY;
    if (atomic_compare_exchange_strong(&state, &expected, SOS_OVERLAY_DONE))
        sos_startup_milestone("startup overlay dismissed after presentation following title readiness");
}
