/* DEBUG_SAULO: temporary report of a guest frame or presentation stall (SOS-8RNBA6). Prints only during a stall; never
 * changes behavior. */
#include "runtime_stall.h"

#include "dcpgpu.h"
#include "runtime_log.h"
#include "runtime_performance.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>

#define STALL_ROWS 16
#define STALL_WORDS 2048
#define STALL_FRAMES 12
#define STALL_FULL_ROWS 4 /* the later, less relevant rows show half the frames */
#define STALL_MIN_WAIT_MS 1000
#define STALL_CALLS_MS 100

static int game_frozen;

SosStallAction sos_stall_update(SosStallTracker *t, uint64_t now_ms, uint64_t count, int excused) {
    if (!count) return SOS_STALL_NONE;
    if (count != t->count || excused) {
        const int was_active = t->active, advanced = count != t->count;
        t->count = count;
        if (advanced) t->frozen = 0;
        t->advanced_ms = now_ms;
        t->active = 0;
        t->episode_reports = 0;
        return !was_active ? SOS_STALL_NONE : advanced ? SOS_STALL_RESUMED : SOS_STALL_UNRESOLVED;
    }
    const uint64_t stopped = now_ms - t->advanced_ms;
    if (stopped >= SOS_STALL_FROZEN_MS) t->frozen = 1;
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

void sos_stall_describe_thread(const RuntimeWaitingThread *row, uint64_t calls_since, uintptr_t guest_address, unsigned since_ms,
                               char *out, size_t size) {
    if (row->point) {
        char object[192] = "", counts[96] = "";
        if (runtime_is_guest_code(row->object)) runtime_describe_guest_address(row->object, object, sizeof(object));
        if (row->need)
            snprintf(counts, sizeof(counts), " '%s', needs 0x%llx, had 0x%llx", row->object_name, (unsigned long long)row->need,
                     (unsigned long long)row->have);
        snprintf(out, size, "in %s (0x%llx%s%s%s) for %llu ms", row->point, (unsigned long long)row->object, object[0] ? ", " : "",
                 object, counts, (unsigned long long)row->waited_ms);
        return;
    }
    if (!row->host_calls) {
        snprintf(out, size, "running, or in a call the runtime does not record");
        return;
    }
    char caller[192], at[192] = "an unknown guest address";
    const char *call = row->host_call ? row->host_call : "?";
    if (guest_address) runtime_describe_guest_address(guest_address, at, sizeof(at));
    runtime_describe_guest_address((uintptr_t)row->host_caller, caller, sizeof(caller));
    if (calls_since)
        snprintf(out, size, "running, %llu host calls in %u ms, one of them %s from %s", (unsigned long long)calls_since, since_ms,
                 call, caller);
    else if (row->in_host_call)
        snprintf(out, size, "blocked in %s, called from %s", call, caller);
    else
        snprintf(out, size, "in guest code at %s, no host call since %s from %s", at, call, caller);
}

/* Threads outside a tracked wait are looked at twice, which tells a spinning thread from a blocked one. */
static void look_again(const RuntimeWaitingThread *rows, size_t count, uint64_t *since, uintptr_t *guest_address) {
    int running = 0;
    for (size_t i = 0; i < count; ++i) {
        if (rows[i].point || !rows[i].host_calls) continue;
        running = 1;
        if (!rows[i].in_host_call) runtime_thread_locate(rows[i].id);
    }
    if (!running) return;
    const struct timespec pause = {0, STALL_CALLS_MS * 1000000L};
    nanosleep(&pause, NULL);
    for (size_t i = 0; i < count; ++i) {
        if (rows[i].point || !rows[i].host_calls) continue;
        const uint64_t calls = runtime_thread_host_calls(rows[i].id, &guest_address[i]);
        since[i] = calls > rows[i].host_calls ? calls - rows[i].host_calls : 0;
    }
}

static void report_waiting_threads(void) {
    static RuntimeWaitingThread rows[STALL_ROWS];
    static uintptr_t words[STALL_ROWS * STALL_WORDS];
    const size_t count = runtime_thread_waiting(rows, STALL_ROWS, STALL_MIN_WAIT_MS, words, STALL_WORDS);
    uint64_t calls_since[STALL_ROWS] = {0};
    uintptr_t guest_address[STALL_ROWS] = {0};
    look_again(rows, count, calls_since, guest_address);
    for (size_t i = 0; i < count; ++i) {
        uintptr_t frames[STALL_FRAMES];
        const size_t found = sos_stall_return_addresses(words + i * STALL_WORDS, rows[i].stack_words, read_guest_code, frames,
                                                        i < STALL_FULL_ROWS ? STALL_FRAMES : STALL_FRAMES / 2);
        char state[640], stack[128];
        sos_stall_describe_thread(&rows[i], calls_since[i], guest_address[i], STALL_CALLS_MS, state, sizeof(state));
        if (rows[i].no_stack) snprintf(stack, sizeof(stack), "no guest stack: %s", rows[i].no_stack);
        else snprintf(stack, sizeof(stack), "%zu guest return addresses above 0x%llx", found, (unsigned long long)rows[i].stack_address);
        printf("Frame stall: '%s' %s%s, %s\n", rows[i].name, state, rows[i].signals, stack);
        for (size_t f = 0; f < found; ++f) {
            char where[192];
            runtime_describe_guest_address(frames[f], where, sizeof(where));
            printf("Frame stall:   #%zu %s\n", f, where);
        }
    }
}

void sos_stall_report(uint64_t stopped_ms, uint64_t flips) {
    char progress[768];
    dcpgpu_progress_summary(progress, sizeof(progress));
    printf("Frame stall: no guest flip for %.1f s after flip %" PRIu64 "; %s\n", stopped_ms / 1000.0, flips,
           progress);
    dcpgpu_fault_watch_summary(progress, sizeof(progress));
    printf("Frame stall: %s\n", progress);
    runtime_thread_diag_dump();
    report_waiting_threads();
    runtime_sema_diag_dump();
    runtime_signal_diag_dump();
    runtime_history_dump();
    runtime_log_flush();
}

typedef struct { int64_t calls, ns, amount; } Cost;
static Cost cost_between(const SosCostTotal *from, const SosCostTotal *to, SosCost first, SosCost last) {
    Cost sum = {0, 0, 0};
    for (int k = first; k <= (int)last; ++k) {
        sum.calls += to[k].calls - from[k].calls;
        sum.ns += to[k].ns - from[k].ns;
        sum.amount += to[k].amount - from[k].amount;
    }
    return sum;
}
static double ms(int64_t ns) { return (double)ns / 1e6; }

void sos_stall_describe_cause(const SosStallSample *from, const SosStallSample *to, char *out, size_t size) {
    const SosCostTotal *before = from->costs.main, *after = to->costs.main;
    const Cost files = cost_between(before, after, SOS_COST_FILE_OPEN, SOS_COST_FILE_STAT);
    const Cost read = cost_between(before, after, SOS_COST_FILE_READ, SOS_COST_FILE_READ);
    const Cost memory = cost_between(before, after, SOS_COST_MEMORY_MAP, SOS_COST_MEMORY_PROTECT);
    const Cost modules = cost_between(before, after, SOS_COST_MODULE_LOAD, SOS_COST_DLSYM);
    const Cost loads = cost_between(before, after, SOS_COST_MODULE_LOAD, SOS_COST_MODULE_LOAD);
    const Cost sleeps = cost_between(before, after, SOS_COST_SLEEP, SOS_COST_SLEEP);
    const Cost faults = cost_between(before, after, SOS_COST_GPU_FAULT, SOS_COST_GPU_FAULT);
    const Cost all_read = cost_between(from->costs.process, to->costs.process, SOS_COST_FILE_READ, SOS_COST_FILE_READ);
    const int64_t translation = (int64_t)(to->cpu.main_translation_ns - from->cpu.main_translation_ns);
    const uint64_t blocks = to->cpu.translated_blocks - from->cpu.translated_blocks;
    const int64_t wall = to->costs.wall_ns > from->costs.wall_ns ? to->costs.wall_ns - from->costs.wall_ns : 1;
    const int cpu_known = from->costs.main_cpu_ns >= 0 && to->costs.main_cpu_ns >= from->costs.main_cpu_ns;
    const int64_t cpu = cpu_known ? to->costs.main_cpu_ns - from->costs.main_cpu_ns : 0;

    const struct { const char *cause; int64_t ns; } parts[] = {
        {"module loading", modules.ns},        {"file access", files.ns},
        {"memory mapping", memory.ns},         {"guest code translation", translation},
        {"GPU memory faults", faults.ns},      {"the game sleeping", sleeps.ns},
    };
    const char *cause = "no single cause";
    int64_t most = 0;
    for (size_t i = 0; i < sizeof(parts) / sizeof(*parts); ++i)
        if (parts[i].ns > most) {
            most = parts[i].ns;
            cause = parts[i].cause;
        }
    if (most * 5 < wall * 2) {
        cause = !cpu_known          ? "unknown (no main thread CPU time)"
                : cpu * 5 >= wall * 3 ? "the game's own work on its main thread"
                : cpu * 4 < wall    ? "the main thread waiting"
                                    : "no single cause";
    }

    char processor[64] = "CPU time unknown", translated[96] = "";
    if (cpu_known) snprintf(processor, sizeof(processor), "%.0f ms of CPU (%.0f%%)", ms(cpu), 100.0 * (double)cpu / (double)wall);
    if (blocks)
        snprintf(translated, sizeof(translated), ", translation %.0f ms (all threads %.0f ms, %" PRIu64 " blocks)", ms(translation),
                 ms((int64_t)(to->cpu.translation_ns - from->cpu.translation_ns)), blocks);
    snprintf(out, size,
             "%s; main thread in %.0f ms: %s, files %.0f ms (%" PRId64 " reads, %.1f MiB), modules %.0f ms (%" PRId64 "), "
             "memory maps %.0f ms (%" PRId64 "), sleeps %.0f ms, GPU faults %.0f ms (%" PRId64 ")%s; all threads read %.1f MiB",
             cause, ms(wall), processor, ms(files.ns), read.calls, (double)read.amount / 1048576.0, ms(modules.ns), loads.calls,
             ms(memory.ns), memory.calls, ms(sleeps.ns), ms(faults.ns), faults.calls, translated,
             (double)all_read.amount / 1048576.0);
}

static void take_sample(SosStallSample *sample) {
    sos_cost_snapshot(&sample->costs);
    guest_cpu_stats(&sample->cpu);
}
static void print_cause(const char *what, const SosStallSample *from) {
    SosStallSample now;
    char line[768];
    take_sample(&now);
    sos_stall_describe_cause(from, &now, line, sizeof(line));
    printf("Frame stall %s: %s\n", what, line);
}

static void print_progress(const char *what, double seconds) {
    char progress[768];
    dcpgpu_progress_summary(progress, sizeof(progress));
    printf("%s %.1f s; %s\n", what, seconds, progress);
}

static void *watch(void *unused) {
    (void)unused;
    SosStallTracker frames = {0}, presents = {0};
    static SosStallSample last_flip;
    uint64_t sampled_flips = 0;
    const struct timespec period = {0, 250 * 1000000};
    for (;;) {
        nanosleep(&period, NULL);
        const uint64_t now = now_ms();
        uint64_t flips = 0, presented = 0;
        dcpgpu_frame_counts(&flips, &presented);
        const int paused = dcpgpu_paused();
        switch (sos_stall_update(&frames, now, flips, paused)) {
        case SOS_STALL_REPORT:
            sos_stall_report(now - frames.since_ms, flips);
            print_cause("so far", &last_flip);
            runtime_log_flush();
            break;
        case SOS_STALL_RESUMED:
            print_progress("Frame stall ended after", (now - frames.since_ms) / 1000.0);
            print_cause("cause", &last_flip);
            break;
        case SOS_STALL_UNRESOLVED:
            print_progress("Frame stall unresolved when the game was hidden or closed, after", (now - frames.since_ms) / 1000.0);
            print_cause("so far", &last_flip);
            runtime_log_flush();
            break;
        case SOS_STALL_NONE:
            break;
        }
        __atomic_store_n(&game_frozen, frames.frozen, __ATOMIC_RELEASE);
        if (flips != sampled_flips) {
            sampled_flips = flips;
            take_sample(&last_flip);
        }
        /* Only while the guest flips: otherwise the frame stall report covers it. */
        const int guest_flipping = flips && !paused && now - frames.advanced_ms < SOS_STALL_FIRST_MS;
        switch (sos_stall_update(&presents, now, presented, !guest_flipping)) {
        case SOS_STALL_REPORT:
            print_progress("Presentation stall: guest flips continue, no successful present for",
                           (now - presents.since_ms) / 1000.0);
            runtime_log_flush();
            break;
        case SOS_STALL_RESUMED:
            print_progress("Presentation stall ended after", (now - presents.since_ms) / 1000.0);
            break;
        case SOS_STALL_UNRESOLVED:
            print_progress("Presentation stall unresolved when the guest flips stopped, after", (now - presents.since_ms) / 1000.0);
            break;
        case SOS_STALL_NONE:
            break;
        }
        runtime_performance_poll(now, paused);
    }
    return NULL;
}

int runtime_stall_frozen(void) { return __atomic_load_n(&game_frozen, __ATOMIC_ACQUIRE); }

void runtime_stall_watch_start(void) {
    sos_cost_watch();
    guest_cpu_watch_main_thread();
    pthread_t thread;
    if (!pthread_create(&thread, NULL, watch, NULL)) pthread_detach(thread);
}
