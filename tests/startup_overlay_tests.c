#include "startup_overlay.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static atomic_int events;
void sos_startup_milestone(const char *format, ...) { (void)format; atomic_fetch_add(&events, 1); }
static int failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed: %s:%d: %s\n", __FILE__, __LINE__, #x); ++failures; } } while (0)

static void *publish(void *unused) {
    (void)unused;
    for (int i = 0; i < 1000; ++i) { sos_startup_overlay_scene(); sos_startup_overlay_ready(); }
    return NULL;
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    if (argc != 2) return 1;
    CHECK(!sos_startup_overlay_stack_fps(0, 0));
    CHECK(sos_startup_overlay_stack_fps(1, 0));
    CHECK(!sos_startup_overlay_stack_fps(1, 1));
    CHECK(!strcmp(sos_startup_overlay_text(SOS_OVERLAY_SKIPPING), "Skipping intro..."));
    CHECK(!strcmp(sos_startup_overlay_text(SOS_OVERLAY_LOADING), "Loading main menu..."));
    CHECK(!strcmp(sos_startup_overlay_text(SOS_OVERLAY_READY), "Loading main menu..."));
    if (!strcmp(argv[1], "disabled")) {
        sos_startup_overlay_begin(0);
        sos_startup_overlay_scene(); sos_startup_overlay_ready(); sos_startup_overlay_presented(1, 1); sos_startup_overlay_begin(1);
        CHECK(sos_startup_overlay_state() == SOS_OVERLAY_DONE);
        CHECK(atomic_load(&events) == 0);
    } else if (!strcmp(argv[1], "normal")) {
        sos_startup_overlay_scene(); sos_startup_overlay_ready(); sos_startup_overlay_presented(1, 1);
        CHECK(sos_startup_overlay_state() == SOS_OVERLAY_OFF);
        sos_startup_overlay_begin(1);
        CHECK(sos_startup_overlay_state() == SOS_OVERLAY_SKIPPING);
        sos_startup_overlay_drawn(); sos_startup_overlay_drawn();
        sos_startup_overlay_presented(1, 0);
        CHECK(sos_startup_overlay_state() == SOS_OVERLAY_SKIPPING);
        sos_startup_overlay_scene(); sos_startup_overlay_scene();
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
    } else if (!strcmp(argv[1], "cancel")) {
        sos_startup_overlay_begin(1); sos_startup_overlay_cancel();
        sos_startup_overlay_scene(); sos_startup_overlay_ready(); sos_startup_overlay_presented(1, 1); sos_startup_overlay_begin(1);
        CHECK(sos_startup_overlay_state() == SOS_OVERLAY_DONE);
        CHECK(atomic_load(&events) == 0);
    } else if (!strcmp(argv[1], "concurrent")) {
        sos_startup_overlay_begin(1);
        pthread_t threads[8];
        for (int i = 0; i < 8; ++i) CHECK(pthread_create(&threads[i], NULL, publish, NULL) == 0);
        for (int i = 0; i < 8; ++i) CHECK(pthread_join(threads[i], NULL) == 0);
        CHECK(sos_startup_overlay_state() == SOS_OVERLAY_READY);
        CHECK(atomic_load(&events) == 1);
        sos_startup_overlay_presented(1, 1);
        CHECK(sos_startup_overlay_state() == SOS_OVERLAY_DONE);
    } else CHECK(0);
    return failures ? 1 : 0;
}
