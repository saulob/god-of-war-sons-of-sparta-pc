/* src/runtime_stall.c with stubbed runtime and video core: the stall episodes, the return-address filter and the report
 * text. Portable C (MinGW clang on Windows, gcc or clang on Linux). */
#include "runtime.h"
#include "runtime_stall.h"
#include "dcpgpu.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

static char captured[16384];
static size_t captured_size;
static int failures;
static int thread_dumps, sema_dumps, history_dumps, flushes;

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
void runtime_thread_diag_dump(void) { ++thread_dumps; }
void runtime_sema_diag_dump(void) { ++sema_dumps; }
void runtime_history_dump(void) { ++history_dumps; }
void runtime_log_flush(void) { ++flushes; }
void dcpgpu_frame_counts(uint64_t *flips, uint64_t *presents) { *flips = *presents = 0; }
void dcpgpu_progress_summary(char *out, size_t size) { snprintf(out, size, "flip prepared=42, present=40"); }
void dcpgpu_fault_watch_summary(char *out, size_t size) { snprintf(out, size, "GPU commands: 0 waiting"); }

size_t runtime_thread_waiting(RuntimeWaitingThread *rows, size_t max_rows, uint64_t min_ms, uintptr_t *words,
                              size_t words_per_row) {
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
    ok &= sos_stall_update(&p, 1000 + 12 * SOS_STALL_FIRST_MS, 3, 1) == SOS_STALL_RESUMED;
    check("an excused sample restarts the wait and ends an episode (presents while the guest does not flip)", ok);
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
          contains("[DEBUG_SAULO] Frame stall: no guest flip for 3.0 s after flip 42; flip prepared=42, present=40\n"));
    check("the report states the GPU command waits and draw pipe",
          contains("[DEBUG_SAULO] Frame stall: GPU commands: 0 waiting\n"));
    check("a waiting thread is listed with its wait and the guest frames above it",
          contains("[DEBUG_SAULO] Frame stall: 'main' in event queue wait (0x55) for 4000 ms, 2 guest return addresses above 0x7000\n") &&
              contains("[DEBUG_SAULO]   #0 code+0xd\n") && contains("[DEBUG_SAULO]   #1 code+0x27\n"));
    check("a GPU memory fault names the faulting guest instruction",
          contains("'render' in GPU memory fault (0x") && contains(", code+0x3d) for 3500 ms, 1 guest return addresses") &&
              contains("[DEBUG_SAULO]   #0 code+0x2e\n"));
    check("the thread, semaphore and PS4 call dumps run once, then the log is flushed",
          thread_dumps == 1 && sema_dumps == 1 && history_dumps == 1 && flushes == 1);
}

int main(void) {
    test_episodes();
    test_return_addresses();
    test_report();
    if (failures) {
        fprintf(stdout, "stall report: %d failures\n", failures);
        return 1;
    }
    fprintf(stdout, "stall report: all checks passed\n");
    return 0;
}
