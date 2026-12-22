/* src/startup_phase.c outside Windows: PLAY handed over in SOS_STARTUP_PLAY, and the startup times it is the origin of. */
#include "startup_phase.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int main(void) {
    struct timespec now;
    char value[32], timeline[256];
    clock_gettime(CLOCK_MONOTONIC, &now);
    const long long ms = (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;

    snprintf(value, sizeof(value), "%lld", ms + 60000);
    setenv("SOS_STARTUP_PLAY", value, 1);
    sos_startup_inherit_play();
    sos_startup_milestone("a PLAY from the future");
    const int future_refused = sos_startup_timeline(timeline, sizeof(timeline)) && !strchr(timeline, '-');

    if (ms <= 5000) {
        puts("startup play tests: the machine started seconds ago, nothing to measure from");
        return 0;
    }
    snprintf(value, sizeof(value), "%lld", ms - 5000);
    setenv("SOS_STARTUP_PLAY", value, 1);
    sos_startup_inherit_play();
    sos_startup_milestone("GPU ready");
    sos_startup_timeline(timeline, sizeof(timeline));
    const char *ready = strstr(timeline, "; GPU ready ");
    const double seconds = ready ? atof(ready + strlen("; GPU ready ")) : 0;
    const int counted = seconds >= 4.9 && seconds < 10;

    char cut[32];
    const size_t length = sos_startup_timeline(cut, sizeof(cut));
    const int whole = length == strlen(cut) && !strstr(cut, "GPU ready");

    printf("startup play tests: future refused %d, counted from PLAY %d, cut at a whole entry %d\n", future_refused, counted, whole);
    return future_refused && counted && whole ? 0 : 1;
}
