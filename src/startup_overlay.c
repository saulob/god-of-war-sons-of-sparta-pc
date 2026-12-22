#include "startup_overlay.h"
#include "startup_phase.h"
#include <stdatomic.h>

static atomic_int state;
static atomic_int drawn;
static atomic_int skips_intro, title_followed, video_playing;
static _Thread_local int pending_draw;

void sos_startup_overlay_begin(int skip_intro) {
    int expected = SOS_OVERLAY_OFF;
    if (atomic_compare_exchange_strong(&state, &expected, skip_intro ? SOS_OVERLAY_SKIPPING : SOS_OVERLAY_GAME))
        atomic_store(&skips_intro, skip_intro != 0);
}

void sos_startup_overlay_follow_title(void) { atomic_store(&title_followed, 1); }

void sos_startup_overlay_video(void) {
    atomic_store(&video_playing, 1);
    int expected = SOS_OVERLAY_GAME;
    atomic_compare_exchange_strong(&state, &expected, SOS_OVERLAY_INTRO);
}

void sos_startup_overlay_video_ended(void) { atomic_store(&video_playing, 0); }

void sos_startup_overlay_scene(void) {
    int old = atomic_load(&state);
    while (old == SOS_OVERLAY_SKIPPING || old == SOS_OVERLAY_GAME || old == SOS_OVERLAY_INTRO) {
        const int next = old == SOS_OVERLAY_SKIPPING || atomic_load(&title_followed) ? SOS_OVERLAY_LOADING : SOS_OVERLAY_DONE;
        if (atomic_compare_exchange_weak(&state, &old, next)) return;
    }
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

void sos_startup_overlay_title_menu(void) {
    if (!atomic_load(&skips_intro) && atomic_load(&state) == SOS_OVERLAY_LOADING) sos_startup_overlay_ready();
}

void sos_startup_overlay_cancel(void) { atomic_store(&state, SOS_OVERLAY_DONE); }
int sos_startup_overlay_state(void) { return atomic_load(&state); }
int sos_startup_overlay_loading(void) {
    const int now = atomic_load(&state);
    return now == SOS_OVERLAY_GAME || (now >= SOS_OVERLAY_SKIPPING && now <= SOS_OVERLAY_READY);
}
int sos_startup_overlay_visible(void) {
    return sos_startup_overlay_loading() && (atomic_load(&skips_intro) || !atomic_load(&video_playing));
}
const char *sos_startup_overlay_text(int value) {
    if (value == SOS_OVERLAY_GAME) return "Loading game...";
    if (value == SOS_OVERLAY_SKIPPING) return "Skipping intro...";
    if (value == SOS_OVERLAY_LOADING || value == SOS_OVERLAY_READY) return "Loading main menu...";
    return "";
}
void sos_startup_overlay_closed(void) {
    if (sos_startup_overlay_loading())
        sos_startup_event("closed while the game was still loading (%s)", sos_startup_overlay_text(sos_startup_overlay_state()));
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
