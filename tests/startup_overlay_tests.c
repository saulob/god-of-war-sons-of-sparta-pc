#include "startup_overlay.c"
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static atomic_int events;
void sos_startup_milestone(const char *format, ...) { (void)format; atomic_fetch_add(&events, 1); }
static char last_event[160];
static int closes;
void sos_startup_event(const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(last_event, sizeof(last_event), format, arguments);
    va_end(arguments);
    ++closes;
}
static int failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed: %s:%d: %s\n", __FILE__, __LINE__, #x); ++failures; } } while (0)

static void restart(void) {
    atomic_store(&state, SOS_OVERLAY_OFF);
    atomic_store(&drawn, 0);
    atomic_store(&skips_intro, 0);
    atomic_store(&title_followed, 0);
    atomic_store(&video_playing, 0);
    atomic_store(&events, 0);
    pending_draw = 0;
}

static void *publish(void *unused) {
    (void)unused;
    for (int i = 0; i < 1000; ++i) {
        sos_startup_overlay_video(); sos_startup_overlay_scene(); sos_startup_overlay_video_ended(); sos_startup_overlay_ready();
    }
    return NULL;
}

static void text_and_placement(void) {
    CHECK(!sos_startup_overlay_stack_fps(0, 0));
    CHECK(sos_startup_overlay_stack_fps(1, 0));
    CHECK(!sos_startup_overlay_stack_fps(1, 1));
    CHECK(!strcmp(sos_startup_overlay_text(SOS_OVERLAY_GAME), "Loading game..."));
    CHECK(!strcmp(sos_startup_overlay_text(SOS_OVERLAY_SKIPPING), "Skipping intro..."));
    CHECK(!strcmp(sos_startup_overlay_text(SOS_OVERLAY_LOADING), "Loading main menu..."));
    CHECK(!strcmp(sos_startup_overlay_text(SOS_OVERLAY_READY), "Loading main menu..."));
    CHECK(!*sos_startup_overlay_text(SOS_OVERLAY_INTRO) && !*sos_startup_overlay_text(SOS_OVERLAY_DONE));
}

/* Skip Intro off: shown before the first video and after the last one, never over a video. */
static void intro_plays(void) {
    restart();
    CHECK(!sos_startup_overlay_visible() && !sos_startup_overlay_loading());
    sos_startup_overlay_begin(0);
    sos_startup_overlay_follow_title();
    for (int frame = 0; frame < 3000; ++frame) {
        CHECK(sos_startup_overlay_state() == SOS_OVERLAY_GAME && sos_startup_overlay_visible());
        sos_startup_overlay_drawn();
        sos_startup_overlay_presented(1, 0);
    }
    CHECK(atomic_load(&events) == 1);
    sos_startup_overlay_ready();
    sos_startup_overlay_title_menu();
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_GAME);
    sos_startup_overlay_video();
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_INTRO && !sos_startup_overlay_visible());
    sos_startup_overlay_video_ended();
    CHECK(!sos_startup_overlay_visible());
    sos_startup_overlay_video();
    sos_startup_overlay_scene();
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_LOADING && sos_startup_overlay_loading() && !sos_startup_overlay_visible());
    sos_startup_overlay_video_ended();
    CHECK(sos_startup_overlay_visible());
    sos_startup_overlay_video();
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_LOADING && !sos_startup_overlay_visible());
    sos_startup_overlay_video_ended();
    sos_startup_overlay_title_menu();
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_READY && sos_startup_overlay_visible());
    sos_startup_overlay_presented(1, 0);
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_READY);
    sos_startup_overlay_presented(1, 1);
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_DONE && !sos_startup_overlay_visible());
    CHECK(atomic_load(&events) == 3);
}

/* Every order of up to five startup events: nothing over a video with the intro on, nothing once dismissed. */
static void every_event_order(int skip) {
    enum { EVENTS = 12, DEPTH = 5 };
    int over_video = 0, after_done = 0, sequences = 1;
    for (int i = 0; i < DEPTH; ++i) sequences *= EVENTS;
    for (int sequence = 0; sequence < sequences; ++sequence) {
        restart();
        sos_startup_overlay_follow_title();
        sos_startup_overlay_begin(skip);
        int playing = 0, done = 0;
        for (int i = 0, rest = sequence; i < DEPTH; ++i, rest /= EVENTS) {
            switch (rest % EVENTS) {
            case 0: sos_startup_overlay_video(); playing = 1; break;
            case 1: sos_startup_overlay_video_ended(); playing = 0; break;
            case 2: sos_startup_overlay_scene(); break;
            case 3: sos_startup_overlay_ready(); break;
            case 4: sos_startup_overlay_title_menu(); break;
            case 5: sos_startup_overlay_drawn(); break;
            case 6: sos_startup_overlay_presented(1, 0); break;
            case 7: sos_startup_overlay_presented(1, 1); break;
            case 8: sos_startup_overlay_presented(0, 1); break;
            case 9: sos_startup_overlay_begin(!skip); break;
            case 10: sos_startup_overlay_follow_title(); break;
            default: sos_startup_overlay_cancel(); break;
            }
            over_video += !skip && playing && sos_startup_overlay_visible();
            done |= sos_startup_overlay_state() == SOS_OVERLAY_DONE;
            after_done += done && (sos_startup_overlay_visible() || sos_startup_overlay_loading());
        }
    }
    CHECK(over_video == 0);
    CHECK(after_done == 0);
}

static void no_video_and_no_title(void) {
    restart();
    sos_startup_overlay_begin(0);
    sos_startup_overlay_follow_title();
    sos_startup_overlay_scene();
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_LOADING);
    restart();
    sos_startup_overlay_begin(0);
    sos_startup_overlay_scene();
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_DONE);
    restart();
    sos_startup_overlay_begin(0);
    sos_startup_overlay_video();
    sos_startup_overlay_scene();
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_DONE);
}

static void intro_skipped(void) {
    restart();
    sos_startup_overlay_scene(); sos_startup_overlay_ready(); sos_startup_overlay_presented(1, 1);
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_OFF);
    sos_startup_overlay_begin(1);
    sos_startup_overlay_follow_title();
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_SKIPPING && sos_startup_overlay_visible());
    sos_startup_overlay_drawn(); sos_startup_overlay_drawn();
    sos_startup_overlay_presented(1, 0);
    sos_startup_overlay_video();
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_SKIPPING && sos_startup_overlay_visible());
    sos_startup_overlay_scene(); sos_startup_overlay_scene();
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_LOADING);
    sos_startup_overlay_title_menu();
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_LOADING);
    sos_startup_overlay_ready(); sos_startup_overlay_ready(); sos_startup_overlay_scene();
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_READY);
    sos_startup_overlay_presented(0, 1);
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_READY);
    sos_startup_overlay_presented(1, 1); sos_startup_overlay_presented(1, 1);
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_DONE);
    sos_startup_overlay_begin(1); sos_startup_overlay_scene(); sos_startup_overlay_ready();
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_DONE);
    CHECK(atomic_load(&events) == 3);
}

static void closed_during_startup(void) {
    for (int skip = 0; skip < 2; ++skip) {
        restart();
        closes = 0;
        sos_startup_overlay_closed();
        CHECK(closes == 0);
        sos_startup_overlay_follow_title();
        sos_startup_overlay_begin(skip);
        sos_startup_overlay_closed();
        CHECK(closes == 1 && strstr(last_event, "closed while the game was still loading"));
        sos_startup_overlay_video();
        sos_startup_overlay_closed();
        CHECK(closes == (skip ? 2 : 1));
        sos_startup_overlay_scene();
        closes = 0;
        sos_startup_overlay_closed();
        CHECK(closes == 1 && strstr(last_event, "Loading main menu..."));
        sos_startup_overlay_video_ended();
        sos_startup_overlay_ready();
        sos_startup_overlay_presented(1, 1);
        closes = 0;
        sos_startup_overlay_closed();
        CHECK(closes == 0);
    }
}
static void cancelled(void) {
    restart();
    sos_startup_overlay_begin(1); sos_startup_overlay_cancel();
    sos_startup_overlay_scene(); sos_startup_overlay_ready(); sos_startup_overlay_presented(1, 1); sos_startup_overlay_begin(1);
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_DONE && !sos_startup_overlay_loading() && !sos_startup_overlay_visible());
    CHECK(atomic_load(&events) == 0);
}

static void concurrent(int skip) {
    restart();
    sos_startup_overlay_follow_title();
    sos_startup_overlay_begin(skip);
    pthread_t threads[8];
    for (int i = 0; i < 8; ++i) CHECK(pthread_create(&threads[i], NULL, publish, NULL) == 0);
    for (int i = 0; i < 8; ++i) CHECK(pthread_join(threads[i], NULL) == 0);
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_READY);
    CHECK(atomic_load(&events) == 1);
    sos_startup_overlay_presented(1, 1);
    CHECK(sos_startup_overlay_state() == SOS_OVERLAY_DONE);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    text_and_placement();
    intro_plays();
    every_event_order(0);
    every_event_order(1);
    no_video_and_no_title();
    intro_skipped();
    cancelled();
    closed_during_startup();
    concurrent(0);
    concurrent(1);
    printf("startup overlay: %d failures\n", failures);
    return failures ? 1 : 0;
}
