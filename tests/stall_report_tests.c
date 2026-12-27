/* src/runtime_stall.c and src/host_costs.c with stubbed runtime and video core: the stall episodes, the return-address
 * filter, the report text, the host cost totals and the stall cause. Portable C (MinGW clang on Windows, gcc or clang on Linux). */
#include "runtime.h"
#include "runtime_performance.h"
#include "runtime_stall.h"
#include "dcpgpu.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <unistd.h>
#endif

static char captured[16384];
static size_t captured_size;
static int failures;
static int thread_dumps, sema_dumps, signal_dumps, history_dumps, flushes;
static int odin_stall; /* runtime_thread_waiting reports the Odin2 Portal stop at 10 of 11 threads */
static int32_t located[4];
static size_t located_count;

int runtime_log_printf(const char *format, ...) {
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(captured + captured_size, sizeof(captured) - captured_size, format, args);
    va_end(args);
    if (n > 0) {
        captured_size += (size_t)n;
        if (captured_size >= sizeof(captured)) captured_size = sizeof(captured) - 1;
    }
    return n;
}

/* Guest code: a call of each form, each followed by a nop that the return address points at. */
static unsigned char code[] = {
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0xE8, 0x10, 0x20, 0x30, 0x40, 0x90,              /* call rel32           ret @13 */
    0xFF, 0xD0, 0x90,                                /* call rax             ret @16 */
    0x41, 0xFF, 0xD3, 0x90,                          /* call r11             ret @20 */
    0xFF, 0x10, 0x90,                                /* call [rax]           ret @23 */
    0xFF, 0x50, 0x08, 0x90,                          /* call [rax+8]         ret @27 */
    0xFF, 0x54, 0x24, 0x08, 0x90,                    /* call [rsp+8]         ret @32 */
    0xFF, 0x90, 0x88, 0x02, 0x00, 0x00, 0x90,        /* call [rax+0x288]     ret @39 */
    0xFF, 0x15, 0x10, 0x20, 0x30, 0x40, 0x90,        /* call [rip+d32]       ret @46 */
    0xFF, 0x94, 0x24, 0x00, 0x01, 0x00, 0x00, 0x90,  /* call [rsp+0x100]     ret @54 */
    0x48, 0x89, 0xC7, 0x48, 0x89, 0xC6, 0x90,        /* mov rdi,rax; mov rsi,rax   @61 */
    0xE9, 0x10, 0x20, 0x30, 0x40, 0x90,              /* jmp rel32                  @67 */
    0xFF, 0xE0, 0x90,                                /* jmp rax                    @70 */
    0xFF, 0x20, 0x90,                                /* jmp [rax]                  @73 */
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
};
static const size_t calls[] = {13, 16, 20, 23, 27, 32, 39, 46, 54};
static const size_t not_calls[] = {61, 67, 70, 73};

static uintptr_t at(size_t offset) { return (uintptr_t)code + offset; }

__thread sigjmp_buf *runtime_fault_recover;
#ifdef _WIN32
int sos_setjmp(sos_jmp_buf buffer) { (void)buffer; return 0; }
void sos_longjmp(sos_jmp_buf buffer, int value) { (void)buffer; _Exit(value); }
#endif
int runtime_is_guest_code(uintptr_t address) { return address >= at(0) && address < at(sizeof(code)); }
static int read_code(uintptr_t address, unsigned char before[7]) {
    if (!runtime_is_guest_code(address) || !runtime_is_guest_code(address - 7)) return 0;
    memcpy(before, (const void *)(address - 7), 7);
    return 1;
}
void runtime_describe_guest_address(uintptr_t address, char *out, size_t size) {
    snprintf(out, size, "code+0x%zx", (size_t)(address - at(0)));
}
void guest_cpu_stats(GuestCpuStats *out) { memset(out, 0, sizeof(*out)); }
void guest_cpu_watch_main_thread(void) {}
void runtime_performance_poll(uint64_t now_ms, int paused) { (void)now_ms; (void)paused; }
int dcpgpu_paused(void) { return 0; }
void runtime_thread_diag_dump(void) { ++thread_dumps; }
void runtime_sema_diag_dump(void) { ++sema_dumps; }
void runtime_signal_diag_dump(void) { ++signal_dumps; }
void runtime_thread_locate(int32_t id) { if (located_count < 4) located[located_count++] = id; }
uint64_t runtime_thread_host_calls(int32_t id, uintptr_t *guest_address) {
    *guest_address = id == 60 ? at(67) : 0;
    return id == 60 ? 5 : 0;
}
void runtime_history_dump(void) { ++history_dumps; }
void runtime_log_flush(void) { ++flushes; }
void dcpgpu_frame_counts(uint64_t *flips, uint64_t *presents) { *flips = *presents = 0; }
void dcpgpu_progress_summary(char *out, size_t size) { snprintf(out, size, "flip prepared=42, present=40"); }
void dcpgpu_fault_watch_summary(char *out, size_t size) { snprintf(out, size, "GPU commands: 0 waiting"); }

static size_t odin_rows(RuntimeWaitingThread *rows, size_t max_rows, uintptr_t *words, size_t words_per_row) {
    static const char *const stopped[] = {"Timer-Scheduler", "SaveDataNotifications", "SaveDataDispatchQueue", "SaveDataProcessQueue",
                                          "Requests Thread", "Sony Np", "Loading.PreloadManager", "Job.Worker 3", "Job.Worker 1",
                                          "GC Finalizer"};
    const size_t count = 2 + sizeof(stopped) / sizeof(*stopped);
    if (max_rows < count) return 0;
    memset(rows, 0, count * sizeof(*rows));
    for (size_t i = 0; i < count; ++i) {
        snprintf(rows[i].name, sizeof(rows[i].name), "%s", i == 0 ? "main" : i == 1 ? "Job.Worker 0" : stopped[i - 2]);
        rows[i].stack_address = 0x7000 + i * 0x100;
        rows[i].stack_words = 1;
        rows[i].waited_ms = 3173;
        words[i * words_per_row] = at(calls[i % 9]);
        if (i > 1) {
            rows[i].point = "event flag wait";
            rows[i].need = 1;
            snprintf(rows[i].object_name, sizeof(rows[i].object_name), "resumeEvent");
            snprintf(rows[i].signals, sizeof(rows[i].signals), "; in the handler of signal 30 for 3170 ms");
        }
    }
    rows[0].point = "semaphore wait";
    rows[0].object = 1;
    rows[0].need = 11;
    snprintf(rows[0].object_name, sizeof(rows[0].object_name), "SuspendSemaphore");
    rows[1].id = 60;
    rows[1].host_calls = 5;
    rows[1].host_call = "scePthreadSelf";
    rows[1].host_caller = at(13);
    snprintf(rows[1].signals, sizeof(rows[1].signals), "; signal 30 not taken for 3172 ms");
    return count;
}

size_t runtime_thread_waiting(RuntimeWaitingThread *rows, size_t max_rows, uint64_t min_ms, uintptr_t *words,
                              size_t words_per_row) {
    if (odin_stall) return odin_rows(rows, max_rows, words, words_per_row);
    if (min_ms != 1000 || max_rows < 2 || words_per_row < 6) return 0;
    memset(rows, 0, 2 * sizeof(*rows));
    snprintf(rows[0].name, sizeof(rows[0].name), "main");
    rows[0].point = "event queue wait";
    rows[0].object = 0x55;
    rows[0].waited_ms = 4000;
    rows[0].stack_address = 0x7000;
    const uintptr_t main_stack[] = {0x1234, at(13), at(13), at(61), 0, at(39)};
    memcpy(words, main_stack, sizeof(main_stack));
    rows[0].stack_words = 6;
    snprintf(rows[1].name, sizeof(rows[1].name), "render");
    rows[1].point = "GPU memory fault";
    rows[1].object = at(61);
    rows[1].waited_ms = 3500;
    rows[1].stack_address = 0x9000;
    words[words_per_row] = at(46);
    rows[1].stack_words = 1;
    return 2;
}

static void check(const char *name, int ok) {
    fprintf(stdout, "  [%s] %s\n", ok ? "ok" : "fail", name);
    if (!ok) ++failures;
}

static int contains(const char *text) { return strstr(captured, text) != NULL; }

static void test_episodes(void) {
    SosStallTracker t = {0};
    int ok = 1;
    ok &= sos_stall_update(&t, 1000, 0, 0) == SOS_STALL_NONE;
    ok &= sos_stall_update(&t, 60000, 0, 0) == SOS_STALL_NONE;
    check("no report before the first guest flip", ok);

    ok = sos_stall_update(&t, 100000, 5, 0) == SOS_STALL_NONE;
    ok &= sos_stall_update(&t, 100000 + SOS_STALL_FIRST_MS - 1, 5, 0) == SOS_STALL_NONE;
    check("flips stopped for less than the first threshold are not a stall", ok);

    ok = sos_stall_update(&t, 100000 + SOS_STALL_FIRST_MS, 5, 0) == SOS_STALL_REPORT && t.since_ms == 100000;
    ok &= sos_stall_update(&t, 100000 + SOS_STALL_FIRST_MS + 500, 5, 0) == SOS_STALL_NONE;
    ok &= sos_stall_update(&t, 100000 + SOS_STALL_SECOND_MS - 1, 5, 0) == SOS_STALL_NONE;
    check("a stall is reported once at the first threshold", ok);

    ok = sos_stall_update(&t, 100000 + SOS_STALL_SECOND_MS, 5, 0) == SOS_STALL_REPORT;
    ok &= sos_stall_update(&t, 100000 + 10 * SOS_STALL_SECOND_MS, 5, 0) == SOS_STALL_NONE;
    check("a long stall is reported once more, then stays quiet", ok);

    ok = sos_stall_update(&t, 400000, 6, 0) == SOS_STALL_RESUMED && t.since_ms == 100000;
    ok &= sos_stall_update(&t, 400100, 7, 0) == SOS_STALL_NONE;
    check("the next flip ends the episode once", ok);

    unsigned reports = 2;
    uint64_t now = 500000, flips = 7;
    for (int episode = 0; episode < 10; ++episode) {
        sos_stall_update(&t, now, ++flips, 0);
        if (sos_stall_update(&t, now + SOS_STALL_FIRST_MS, flips, 0) == SOS_STALL_REPORT) ++reports;
        now += SOS_STALL_FIRST_MS + 1000;
    }
    ok = reports == SOS_STALL_MAX_REPORTS;
    ok &= sos_stall_update(&t, now, ++flips, 0) == SOS_STALL_NONE;
    ok &= sos_stall_update(&t, now + SOS_STALL_SECOND_MS, flips, 0) == SOS_STALL_NONE;
    ok &= sos_stall_update(&t, now + SOS_STALL_SECOND_MS + 1, ++flips, 0) == SOS_STALL_NONE;
    check("at most SOS_STALL_MAX_REPORTS reports per session, with no end line for an unreported episode", ok);

    SosStallTracker p = {0};
    ok = sos_stall_update(&p, 1000, 3, 0) == SOS_STALL_NONE;
    ok &= sos_stall_update(&p, 1000 + 10 * SOS_STALL_FIRST_MS, 3, 1) == SOS_STALL_NONE;
    ok &= sos_stall_update(&p, 1000 + 11 * SOS_STALL_FIRST_MS - 1, 3, 0) == SOS_STALL_NONE;
    ok &= sos_stall_update(&p, 1000 + 11 * SOS_STALL_FIRST_MS, 3, 0) == SOS_STALL_REPORT;
    ok &= sos_stall_update(&p, 1000 + 12 * SOS_STALL_FIRST_MS, 3, 1) == SOS_STALL_UNRESOLVED;
    ok &= sos_stall_update(&p, 1000 + 12 * SOS_STALL_FIRST_MS + 1, 3, 1) == SOS_STALL_NONE;
    check("an excused sample restarts the wait and ends an episode as unresolved, once", ok);

    /* The Odin2 Portal session: the last flip, 3 s and 20 s of stall, then Exit Game hides the game. */
    SosStallTracker g = {0};
    ok = sos_stall_update(&g, 10000, 4937, 0) == SOS_STALL_NONE;
    ok &= sos_stall_update(&g, 12999, 4937, 0) == SOS_STALL_NONE && sos_stall_update(&g, 13000, 4937, 0) == SOS_STALL_REPORT;
    ok &= sos_stall_update(&g, 29999, 4937, 0) == SOS_STALL_NONE && sos_stall_update(&g, 30000, 4937, 0) == SOS_STALL_REPORT;
    ok &= sos_stall_update(&g, 47300, 4937, 1) == SOS_STALL_UNRESOLVED;
    check("a stall is reported at 3 s and at 20 s, and leaving the game does not end it as recovered", ok);
    ok = sos_stall_update(&g, 60000, 4938, 0) == SOS_STALL_NONE && sos_stall_update(&g, 63000, 4938, 0) == SOS_STALL_REPORT;
    ok &= sos_stall_update(&g, 63250, 4939, 1) == SOS_STALL_RESUMED;
    check("a new flip is a real recovery, whatever excuses the sample", ok);

    SosStallTracker z = {0};
    ok = sos_stall_update(&z, 10000, 4937, 0) == SOS_STALL_NONE;
    sos_stall_update(&z, 19999, 4937, 0);
    ok &= !z.frozen;
    sos_stall_update(&z, 20000, 4937, 0);
    ok &= z.frozen;
    sos_stall_update(&z, 47300, 4937, 1);
    ok &= z.frozen;
    sos_stall_update(&z, 47550, 4938, 1);
    ok &= !z.frozen;
    check("a game is frozen from 10 s without a flip until its next one, also while Exit Game hides it", ok);
    SosStallTracker h = {0};
    for (uint64_t now = 1000; now < 61000; now += 250) sos_stall_update(&h, now, 7, now > 2000);
    check("a game waiting in the background is not frozen", !h.frozen);
}

static void test_return_addresses(void) {
    int ok = 1;
    for (size_t i = 0; i < sizeof(calls) / sizeof(*calls); ++i) ok &= sos_stall_follows_call(code + calls[i]);
    check("each call form is recognized before its return address", ok);
    ok = 1;
    for (size_t i = 0; i < sizeof(not_calls) / sizeof(*not_calls); ++i) ok &= !sos_stall_follows_call(code + not_calls[i]);
    check("moves and jumps are not calls", ok);

    const uintptr_t words[] = {0, 0x1234, at(13), at(13), at(61), at(3), at(sizeof(code)), at(16), at(70), at(54)};
    uintptr_t out[8];
    size_t n = sos_stall_return_addresses(words, sizeof(words) / sizeof(*words), read_code, out, 8);
    check("stack words keep only guest return addresses, without consecutive repeats",
          n == 3 && out[0] == at(13) && out[1] == at(16) && out[2] == at(54));
    n = sos_stall_return_addresses(words, sizeof(words) / sizeof(*words), read_code, out, 2);
    check("the frame limit is honored", n == 2 && out[1] == at(16));
}

/* Windows routes printf to runtime_log_printf (runtime.h); elsewhere stdout is redirected to a temporary file. */
static void capture_report(void) {
    captured_size = 0;
    captured[0] = 0;
#ifdef _WIN32
    sos_stall_report(3000, 42);
#else
    FILE *sink = tmpfile();
    if (!sink) return;
    fflush(stdout);
    const int saved = dup(STDOUT_FILENO);
    dup2(fileno(sink), STDOUT_FILENO);
    sos_stall_report(3000, 42);
    fflush(stdout);
    dup2(saved, STDOUT_FILENO);
    close(saved);
    rewind(sink);
    captured_size = fread(captured, 1, sizeof(captured) - 1, sink);
    captured[captured_size] = 0;
    fclose(sink);
#endif
}

static void test_report(void) {
    capture_report();
    check("the report names the stall and the VideoOut/GPU stages",
          contains("Frame stall: no guest flip for 3.0 s after flip 42; flip prepared=42, present=40\n"));
    check("the report states the GPU command waits and draw pipe",
          contains("Frame stall: GPU commands: 0 waiting\n"));
    check("a waiting thread is listed with its wait and the guest frames above it",
          contains("Frame stall: 'main' in event queue wait (0x55) for 4000 ms, 2 guest return addresses above 0x7000\n") &&
              contains("Frame stall:   #0 code+0xd\n") && contains("Frame stall:   #1 code+0x27\n"));
    check("a GPU memory fault names the faulting guest instruction",
          contains("'render' in GPU memory fault (0x") && contains(", code+0x3d) for 3500 ms, 1 guest return addresses") &&
              contains("Frame stall:   #0 code+0x2e\n"));
    check("the thread, semaphore, signal and PS4 call dumps run once, then the log is flushed",
          thread_dumps == 1 && sema_dumps == 1 && signal_dumps == 1 && history_dumps == 1 && flushes == 1);
}

static void test_stopped_world_report(void) {
    odin_stall = 1;
    capture_report();
    odin_stall = 0;
    check("the main thread's wait names its semaphore and what it needs",
          contains("Frame stall: 'main' in semaphore wait (0x1 'SuspendSemaphore', needs 0xb, had 0x0) for 3173 ms, 1 guest return "
                   "addresses above 0x7000\n"));
    check("the thread that did not stop is described by its place in guest code",
          contains("Frame stall: 'Job.Worker 0' in guest code at code+0x43, no host call since scePthreadSelf from code+0xd; signal 30 "
                   "not taken for 3172 ms, 1 guest return addresses above 0x7100\n"));
    check("only the thread outside a wait and a host call is located", located_count == 1 && located[0] == 60);
    check("every blocked thread is listed, not the first six",
          contains("'Timer-Scheduler' in event flag wait (0x0 'resumeEvent', needs 0x1, had 0x0) for 3173 ms; in the handler of signal 30") &&
              contains("'Loading.PreloadManager' in event flag wait") && contains("'Job.Worker 3' in") && contains("'Job.Worker 1' in") &&
              contains("'GC Finalizer' in event flag wait"));
    check("the main thread comes first", strstr(captured, "'main' in") < strstr(captured, "'Job.Worker 0' in") &&
                                              strstr(captured, "'Job.Worker 0' in") < strstr(captured, "'Timer-Scheduler' in"));
}

static const char *thread_line(const RuntimeWaitingThread *row, uint64_t calls_since, uintptr_t guest_address) {
    static char line[640];
    sos_stall_describe_thread(row, calls_since, guest_address, 100, line, sizeof(line));
    return line;
}
static void test_thread_lines(void) {
    RuntimeWaitingThread row;
    memset(&row, 0, sizeof(row));
    check("a native thread outside a wait says what is not known",
          !strcmp(thread_line(&row, 0, 0), "running, or in a call the runtime does not record"));
    row.host_calls = 9;
    row.host_call = "scePthreadYield";
    row.host_caller = at(13);
    check("a thread that keeps calling the runtime is running",
          !strcmp(thread_line(&row, 4000, 0), "running, 4000 host calls in 100 ms, one of them scePthreadYield from code+0xd"));
    check("a thread in guest code that could not be located says so",
          !strcmp(thread_line(&row, 0, 0), "in guest code at an unknown guest address, no host call since scePthreadYield from code+0xd"));
    row.in_host_call = 1;
    check("a thread inside an unrecorded host call names the call and its guest caller",
          !strcmp(thread_line(&row, 0, 0), "blocked in scePthreadYield, called from code+0xd"));
}

static void *read_on_other_thread(void *unused) {
    (void)unused;
    sos_cost_end(SOS_COST_FILE_READ, sos_cost_begin(), 1000);
    return NULL;
}

static void test_costs(void) {
    SosCostSnapshot before, after;
    sos_cost_end(SOS_COST_FILE_READ, sos_cost_begin(), 5);
    sos_cost_snapshot(&before);
    check("nothing is counted until the costs are watched", !before.process[SOS_COST_FILE_READ].calls && before.main_cpu_ns < 0);
    sos_cost_watch();
    sos_cost_snapshot(&before);
    const int64_t start = sos_cost_begin();
    /* CPU time advances in clock ticks, which a loaded PC may not charge to a loop of fixed length. */
    volatile unsigned spin = 0;
    do {
        for (unsigned i = 0; i < 60000000u; ++i) spin += i;
        sos_cost_snapshot(&after);
    } while (after.main_cpu_ns <= before.main_cpu_ns && after.wall_ns - before.wall_ns < 10000000000);
    sos_cost_end(SOS_COST_FILE_READ, start, 24);
    pthread_t thread;
    const int started = !pthread_create(&thread, NULL, read_on_other_thread, NULL);
    if (started) pthread_join(thread, NULL);
    sos_cost_snapshot(&after);
    const SosCostTotal *main_read = &after.main[SOS_COST_FILE_READ], *all_read = &after.process[SOS_COST_FILE_READ];
    check("a service counts its calls, amount and wall time",
          main_read->calls == 1 && main_read->amount == 24 && main_read->ns > 0 && main_read->ns <= after.wall_ns - before.wall_ns);
    check("another thread's services count for the process, not for the main thread",
          started && all_read->calls == 2 && all_read->amount == 1024);
    check("the main thread's CPU time is measured", before.main_cpu_ns >= 0 && after.main_cpu_ns > before.main_cpu_ns);
}

static const char *cause_line(const SosStallSample *from, const SosStallSample *to) {
    static char line[768];
    sos_stall_describe_cause(from, to, line, sizeof(line));
    return line;
}
static int starts_with(const char *text, const char *start) { return !strncmp(text, start, strlen(start)); }

static void test_cause(void) {
    const int64_t ms = 1000000;
    SosStallSample from, to;
    memset(&from, 0, sizeof(from));
    from.costs.wall_ns = 1000 * ms;
    from.costs.main_cpu_ns = 500 * ms;
    from.costs.main[SOS_COST_FILE_READ] = (SosCostTotal){10, 100 * ms, 1 << 20};

    to = from;
    to.costs.wall_ns += 5800 * ms;
    to.costs.main_cpu_ns += 5220 * ms;
    to.costs.main[SOS_COST_FILE_READ] = (SosCostTotal){1862, 900 * ms, 171ll << 20};
    to.costs.process[SOS_COST_FILE_READ] = (SosCostTotal){2000, 1200 * ms, 180ll << 20};
    to.costs.main[SOS_COST_MODULE_LOAD] = (SosCostTotal){5, 320 * ms, 5};
    to.cpu.translated_blocks = 18000;
    to.cpu.translation_ns = 1500000000;
    to.cpu.main_translation_ns = 1100000000;
    const char *line = cause_line(&from, &to);
    check("a busy main thread without a dominant service is the game's own work", starts_with(line, "the game's own work on its main thread; "));
    check("the cause line has CPU, files, modules and translation between the samples",
          strstr(line, "main thread in 5800 ms: 5220 ms of CPU (90%), files 800 ms (1852 reads, 170.0 MiB), modules 320 ms (5)") &&
              strstr(line, ", translation 1100 ms (all threads 1500 ms, 18000 blocks); all threads read 180.0 MiB"));

    to.cpu.main_translation_ns = 3000000000ull;
    check("translation that takes over two fifths of the stall is its cause", starts_with(cause_line(&from, &to), "guest code translation; "));
    to.cpu = from.cpu;
    check("native execution has no translation part", !strstr(cause_line(&from, &to), "translation"));
    to.costs.main[SOS_COST_MODULE_LOAD].ns = 2400 * ms;
    check("module loading over two fifths of the stall is its cause", starts_with(cause_line(&from, &to), "module loading; "));
    to.costs.main[SOS_COST_FILE_READ].ns = 4000 * ms;
    check("the largest part wins", starts_with(cause_line(&from, &to), "file access; "));

    to = from;
    to.costs.wall_ns += 4000 * ms;
    to.costs.main_cpu_ns += 100 * ms;
    check("an idle main thread was waiting", starts_with(cause_line(&from, &to), "the main thread waiting; "));
    to.costs.main_cpu_ns += 1500 * ms;
    check("mixed work names no cause", starts_with(cause_line(&from, &to), "no single cause; "));
    to.costs.main_cpu_ns = -1;
    check("an unknown CPU time is said", starts_with(cause_line(&from, &to), "unknown (no main thread CPU time); "));
}

int main(void) {
    test_episodes();
    test_return_addresses();
    test_report();
    test_stopped_world_report();
    test_thread_lines();
    test_costs();
    test_cause();
    if (failures) {
        fprintf(stdout, "stall report: %d failures\n", failures);
        return 1;
    }
    fprintf(stdout, "stall report: all checks passed\n");
    return 0;
}
