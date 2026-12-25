/* The real src/runtime_thread.c wait snapshot behind the stall report: a thread in a tracked wait is listed with the
 * stack words above the wait, bounded, and a GPU memory fault is a wait only where no other wait is recorded.
 * Windows (MinGW clang); the stubs are those of the pthread scheduling test. */
#include "runtime.h"
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

int runtime_log_printf(const char *format, ...) {
    va_list args;
    va_start(args, format);
    const int result = vfprintf(stdout, format, args);
    va_end(args);
    return result;
}
void runtime_log_exit_request(const char *api, int status, uintptr_t caller) {
    (void)api; (void)caller; _Exit(status);
}
FILE *sos_stderr_stream(void) { return stdout; }
void sos_thread_label_set(const char *name) { (void)name; }
void runtime_thread_keys_cleanup(void) {}
void runtime_signal_deliver_pending(void) {}
void runtime_signal_interrupt(void *native) { (void)native; }
int runtime_signal_deliverable(void) { return 0; }
void runtime_module_tls_release(void) {}
void compat_sleep_ns(uint64_t ns) { Sleep((DWORD)(ns / 1000000)); }
void compat_sleep_release(void) {}
int sos_setjmp(sos_jmp_buf buffer) { (void)buffer; return 0; }
void sos_longjmp(sos_jmp_buf buffer, int value) { (void)buffer; _Exit(value); }

#define MARKER ((uintptr_t)0x5AFE5AFE5AFE5AFEull)
#define WORDS 4096

static volatile LONG ready, release_worker;
static volatile uintptr_t marker_address;
static volatile LONG fault_marked, fault_listed, fault_bounded, fault_cleared, nested_kept;
static RuntimeWaitingThread rows[8];
static uintptr_t words[8 * WORDS];
static int failures;

static void check(const char *name, int condition) {
    printf(condition ? "  [ok]   %s\n" : "  [fail] %s\n", name);
    if (!condition) ++failures;
}

static const RuntimeWaitingThread *find(size_t count, const char *point, size_t *index) {
    for (size_t i = 0; i < count; ++i)
        if (rows[i].point && !strcmp(rows[i].point, point)) {
            if (index) *index = i;
            return &rows[i];
        }
    return NULL;
}

static __attribute__((noinline)) void wait_with_marker(void) {
    volatile uintptr_t frame[4] = {MARKER, MARKER + 1, MARKER + 2, MARKER + 3};
    marker_address = (uintptr_t)frame;
    runtime_thread_note_wait("test wait", 7);
    InterlockedExchange(&ready, 1);
    for (int waited = 0; !InterlockedCompareExchange(&release_worker, 0, 0) && waited < 5000; ++waited) Sleep(1);
    runtime_thread_note_wait(NULL, 0);
    (void)frame[0];
}

static void fault_waits(void) {
    const int began = runtime_thread_note_fault_begin(0xabc, (uintptr_t)words);
    fault_marked = began == 1;
    size_t n = runtime_thread_waiting(rows, 8, 0, words, WORDS);
    const RuntimeWaitingThread *row = find(n, "GPU memory fault", NULL);
    fault_listed = row && row->object == 0xabc && !strcmp(row->name, "host");
    fault_bounded = row && row->stack_words == 0;
    runtime_thread_note_fault_end(began);
    n = runtime_thread_waiting(rows, 8, 0, words, WORDS);
    fault_cleared = find(n, "GPU memory fault", NULL) == NULL;

    runtime_thread_note_wait("outer wait", 1);
    const int nested = runtime_thread_note_fault_begin(0xdef, 1);
    n = runtime_thread_waiting(rows, 8, 0, words, WORDS);
    runtime_thread_note_fault_end(nested);
    const size_t after = runtime_thread_waiting(rows, 8, 0, words, WORDS);
    nested_kept = nested == 0 && find(n, "outer wait", NULL) && !find(n, "GPU memory fault", NULL) &&
                  find(after, "outer wait", NULL);
    runtime_thread_note_wait(NULL, 0);
}

static DWORD WINAPI worker(void *unused) {
    (void)unused;
    runtime_thread_attach_host("host");
    wait_with_marker();
    fault_waits();
    return 0;
}

int main(void) {
    runtime_thread_track_waits(1);
    runtime_thread_attach_main();
    HANDLE thread = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    check("the waiting thread starts", thread != NULL);
    if (!thread) return 1;
    for (int waited = 0; !InterlockedCompareExchange(&ready, 0, 0) && waited < 5000; ++waited) Sleep(1);
    check("the thread records its wait", ready != 0);

    size_t index = 0;
    size_t n = runtime_thread_waiting(rows, 8, 0, words, WORDS);
    const RuntimeWaitingThread *row = find(n, "test wait", &index);
    check("a thread in a tracked wait is listed with its wait", row && row->object == 7 && !strcmp(row->name, "host"));
    const uintptr_t marker = marker_address;
    const int copied = row && row->stack_words && row->stack_address <= marker &&
                       (marker - row->stack_address) / sizeof(uintptr_t) < row->stack_words &&
                       words[index * WORDS + (marker - row->stack_address) / sizeof(uintptr_t)] == MARKER;
    check("the stack words above the wait are copied, including the waiting caller's frame", copied);
    check("the main thread, which is not waiting, is not listed", n == 1);

    runtime_thread_note_wait_on("main wait", 9, "SuspendSemaphore", 11, 10);
    n = runtime_thread_waiting(rows, 8, 0, words, WORDS);
    check("a waiting main thread is listed before a thread that started later",
          n == 2 && !strcmp(rows[0].name, "main") && rows[0].stack_words && !strcmp(rows[1].name, "host"));
    check("the row has the object's name and counts",
          n == 2 && !strcmp(rows[0].object_name, "SuspendSemaphore") && rows[0].need == 11 && rows[0].have == 10);
    n = runtime_thread_waiting(rows, 1, 0, words, WORDS);
    check("the main thread stays when there is room for one row", n == 1 && !strcmp(rows[0].name, "main"));
    runtime_thread_note_wait(NULL, 0);

    n = runtime_thread_waiting(rows, 8, 600000, words, WORDS);
    check("a wait shorter than the minimum is not listed", n == 0);
    n = runtime_thread_waiting(rows, 8, 0, words, 2);
    row = find(n, "test wait", NULL);
    check("the copy stops at the words per row", row && row->stack_words == 2);
    n = runtime_thread_waiting(rows, 0, 0, words, WORDS);
    check("no row is written when none is asked for", n == 0);

    InterlockedExchange(&release_worker, 1);
    check("the thread ends", WaitForSingleObject(thread, 5000) == WAIT_OBJECT_0);
    CloseHandle(thread);
    check("a GPU memory fault outside a wait is recorded", fault_marked);
    check("the fault is listed at the faulting instruction", fault_listed);
    check("a stack address outside the thread's stack copies nothing", fault_bounded);
    check("the fault wait ends with the fault", fault_cleared);
    check("a fault inside a recorded wait keeps that wait", nested_kept);
    if (failures) {
        printf("stall waits: %d failures\n", failures);
        return 1;
    }
    puts("stall waits: all checks passed");
    return 0;
}
