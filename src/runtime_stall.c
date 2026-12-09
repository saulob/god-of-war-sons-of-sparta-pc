/* DEBUG_SAULO: temporary report of a guest frame or presentation stall (SOS-8RNBA6). Prints only during a stall; never
 * changes behavior. */
#include "runtime_stall.h"

#include "dcpgpu.h"
#include "runtime.h"
#include "runtime_log.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>

#define STALL_ROWS 6
#define STALL_WORDS 2048
#define STALL_FRAMES 12
#define STALL_MIN_WAIT_MS 1000

SosStallAction sos_stall_update(SosStallTracker *t, uint64_t now_ms, uint64_t count, int excused) {
    if (!count) return SOS_STALL_NONE;
    if (count != t->count || excused) {
        const int was_active = t->active;
        t->count = count;
        t->advanced_ms = now_ms;
        t->active = 0;
        t->episode_reports = 0;
        return was_active ? SOS_STALL_RESUMED : SOS_STALL_NONE;
    }
    const uint64_t stopped = now_ms - t->advanced_ms;
    const unsigned due = stopped >= SOS_STALL_SECOND_MS ? 2u : stopped >= SOS_STALL_FIRST_MS ? 1u : 0u;
    if (due <= t->episode_reports || t->reports >= SOS_STALL_MAX_REPORTS) return SOS_STALL_NONE;
    if (!t->active) {
        t->active = 1;
        t->since_ms = t->advanced_ms;
    }
    t->episode_reports = due;
    ++t->reports;
    return SOS_STALL_REPORT;
}

int sos_stall_follows_call(const unsigned char *r) {
    if (r[-5] == 0xE8) return 1; /* call rel32 */
    if (r[-2] == 0xFF && (r[-1] & 0x38) == 0x10 && (r[-1] >> 6) != 1 && (r[-1] >> 6) != 2 && (r[-1] & 7) != 4 &&
        ((r[-1] >> 6) == 3 || (r[-1] & 7) != 5))
        return 1; /* call reg / [reg] */
    if (r[-3] == 0xFF && (r[-2] & 0x38) == 0x10 && (r[-2] >> 6) == 1 && (r[-2] & 7) != 4) return 1; /* [reg+d8] */
    if (r[-4] == 0xFF && (r[-3] & 0x38) == 0x10 && (r[-3] >> 6) == 1 && (r[-3] & 7) == 4) return 1; /* [sib+d8] */
    if (r[-6] == 0xFF && (r[-5] & 0x38) == 0x10 &&
        (((r[-5] >> 6) == 2 && (r[-5] & 7) != 4) || ((r[-5] >> 6) == 0 && (r[-5] & 7) == 5)))
        return 1; /* [reg+d32], [rip+d32] */
    if (r[-7] == 0xFF && (r[-6] & 0x38) == 0x10 && (r[-6] >> 6) == 2 && (r[-6] & 7) == 4) return 1; /* [sib+d32] */
    return 0;
}

size_t sos_stall_return_addresses(const uintptr_t *words, size_t count, SosStallCodeReader read, uintptr_t *out,
                                  size_t max) {
    size_t found = 0;
    unsigned char before[7];
    for (size_t i = 0; i < count && found < max; ++i) {
        const uintptr_t word = words[i];
        if (word < 8 || (found && out[found - 1] == word) || !read(word, before)) continue;
        if (sos_stall_follows_call(before + sizeof(before))) out[found++] = word;
    }
    return found;
}

static __attribute__((noinline)) void copy_code_before(uintptr_t address, unsigned char before[7]) {
    for (int i = 0; i < 7; ++i) before[i] = ((const volatile unsigned char *)(address - 7))[i];
}

/* The guest image keeps no-access pages between its segments: a fault only rejects the word. */
static int read_guest_code(uintptr_t address, unsigned char before[7]) {
    if (!runtime_is_guest_code(address) || !runtime_is_guest_code(address - 7)) return 0;
    sigjmp_buf recover;
    if (sigsetjmp(recover, 0)) {
        runtime_fault_recover = NULL;
        return 0;
    }
    runtime_fault_recover = &recover;
    copy_code_before(address, before);
    runtime_fault_recover = NULL;
    return 1;
}

static uint64_t now_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

static void report_waiting_threads(void) {
    static RuntimeWaitingThread rows[STALL_ROWS];
    static uintptr_t words[STALL_ROWS * STALL_WORDS];
    const size_t count = runtime_thread_waiting(rows, STALL_ROWS, STALL_MIN_WAIT_MS, words, STALL_WORDS);
    for (size_t i = 0; i < count; ++i) {
        uintptr_t frames[STALL_FRAMES];
        const size_t found = sos_stall_return_addresses(words + i * STALL_WORDS, rows[i].stack_words, read_guest_code,
                                                        frames, STALL_FRAMES);
        char object[192] = "";
        if (runtime_is_guest_code(rows[i].object)) runtime_describe_guest_address(rows[i].object, object, sizeof(object));
        printf("[DEBUG_SAULO] Frame stall: '%s' in %s (0x%llx%s%s) for %llu ms, %zu guest return addresses above 0x%llx\n",
               rows[i].name, rows[i].point, (unsigned long long)rows[i].object, object[0] ? ", " : "", object,
               (unsigned long long)rows[i].waited_ms, found, (unsigned long long)rows[i].stack_address);
        for (size_t f = 0; f < found; ++f) {
            char where[192];
            runtime_describe_guest_address(frames[f], where, sizeof(where));
            printf("[DEBUG_SAULO]   #%zu %s\n", f, where);
        }
    }
}

void sos_stall_report(uint64_t stopped_ms, uint64_t flips) {
    char progress[768];
    dcpgpu_progress_summary(progress, sizeof(progress));
    printf("[DEBUG_SAULO] Frame stall: no guest flip for %.1f s after flip %" PRIu64 "; %s\n", stopped_ms / 1000.0, flips,
           progress);
    dcpgpu_fault_watch_summary(progress, sizeof(progress));
    printf("[DEBUG_SAULO] Frame stall: %s\n", progress);
    runtime_thread_diag_dump();
    report_waiting_threads();
    runtime_sema_diag_dump();
    runtime_history_dump();
    runtime_log_flush();
}

static void print_progress(const char *what, double seconds) {
    char progress[768];
    dcpgpu_progress_summary(progress, sizeof(progress));
    printf("[DEBUG_SAULO] %s %.1f s; %s\n", what, seconds, progress);
}

static void *watch(void *unused) {
    (void)unused;
    SosStallTracker frames = {0}, presents = {0};
    const struct timespec period = {0, 250 * 1000000};
    for (;;) {
        nanosleep(&period, NULL);
        const uint64_t now = now_ms();
        uint64_t flips = 0, presented = 0;
        dcpgpu_frame_counts(&flips, &presented);
        switch (sos_stall_update(&frames, now, flips, 0)) {
        case SOS_STALL_REPORT:
            sos_stall_report(now - frames.since_ms, flips);
            break;
        case SOS_STALL_RESUMED:
            print_progress("Frame stall ended after", (now - frames.since_ms) / 1000.0);
            break;
        case SOS_STALL_NONE:
            break;
        }
        /* Only while the guest flips: otherwise the frame stall report covers it. */
        const int guest_flipping = flips && now - frames.advanced_ms < SOS_STALL_FIRST_MS;
        switch (sos_stall_update(&presents, now, presented, !guest_flipping)) {
        case SOS_STALL_REPORT:
            print_progress("Presentation stall: guest flips continue, no successful present for",
                           (now - presents.since_ms) / 1000.0);
            runtime_log_flush();
            break;
        case SOS_STALL_RESUMED:
            print_progress("Presentation stall ended after", (now - presents.since_ms) / 1000.0);
            break;
        case SOS_STALL_NONE:
            break;
        }
    }
    return NULL;
}

void runtime_stall_watch_start(void) {
    pthread_t thread;
    if (!pthread_create(&thread, NULL, watch, NULL)) pthread_detach(thread);
}
