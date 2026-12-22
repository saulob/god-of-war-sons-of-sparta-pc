#ifndef _WIN32
#define _GNU_SOURCE
#endif
#include "startup_profile.h"

#include <pthread.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

static int watching, main_known;
static SosCostTotal process_costs[SOS_COST_COUNT], main_costs[SOS_COST_COUNT];
static _Thread_local int on_main_thread;
#ifdef _WIN32
static HANDLE main_thread;
#else
static clockid_t main_clock;
#endif

static int64_t to_ns(const struct timespec *t) { return (int64_t)t->tv_sec * 1000000000 + t->tv_nsec; }
static int64_t now_ns(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return to_ns(&now);
}

void sos_cost_watch(void) {
    if (on_main_thread) return;
    on_main_thread = 1;
    __atomic_store_n(&main_known, 0, __ATOMIC_RELEASE);
#ifdef _WIN32
    HANDLE self = NULL;
    const int known = DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self,
                                      THREAD_QUERY_INFORMATION, FALSE, 0) != 0;
    if (known) main_thread = self;
#else
    const int known = pthread_getcpuclockid(pthread_self(), &main_clock) == 0;
#endif
    __atomic_store_n(&main_known, known, __ATOMIC_RELEASE);
    __atomic_store_n(&watching, 1, __ATOMIC_RELEASE);
}

static int64_t main_cpu_ns(void) {
    if (!__atomic_load_n(&main_known, __ATOMIC_ACQUIRE)) return -1;
#ifdef _WIN32
    FILETIME unused, kernel, user;
    if (!GetThreadTimes(main_thread, &unused, &unused, &kernel, &user)) return -1;
    return (int64_t)(((uint64_t)kernel.dwHighDateTime << 32 | kernel.dwLowDateTime) +
                     ((uint64_t)user.dwHighDateTime << 32 | user.dwLowDateTime)) * 100;
#else
    struct timespec used;
    return clock_gettime(main_clock, &used) ? -1 : to_ns(&used);
#endif
}

int64_t sos_cost_begin(void) { return __atomic_load_n(&watching, __ATOMIC_RELAXED) ? now_ns() : 0; }

/* Also from the fault handlers: atomics only. */
static void add(SosCostTotal *total, int64_t ns, int64_t amount) {
    __atomic_fetch_add(&total->calls, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&total->ns, ns, __ATOMIC_RELAXED);
    __atomic_fetch_add(&total->amount, amount, __ATOMIC_RELAXED);
}
void sos_cost_end(SosCost kind, int64_t start, uint64_t amount) {
    if (!start) return;
    const int64_t ns = now_ns() - start;
    add(&process_costs[kind], ns, (int64_t)amount);
    if (on_main_thread) add(&main_costs[kind], ns, (int64_t)amount);
}

static SosCostTotal read_total(const SosCostTotal *total) {
    return (SosCostTotal){__atomic_load_n(&total->calls, __ATOMIC_RELAXED), __atomic_load_n(&total->ns, __ATOMIC_RELAXED),
                          __atomic_load_n(&total->amount, __ATOMIC_RELAXED)};
}
void sos_cost_snapshot(SosCostSnapshot *out) {
    memset(out, 0, sizeof(*out));
    out->wall_ns = now_ns();
    out->main_cpu_ns = main_cpu_ns();
    for (int k = 0; k < SOS_COST_COUNT; ++k) {
        out->process[k] = read_total(&process_costs[k]);
        out->main[k] = read_total(&main_costs[k]);
    }
}
