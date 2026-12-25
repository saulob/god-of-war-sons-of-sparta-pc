/* Stack bounds reported to guest code under a translated backend (Android FEX crash in the IL2CPP collector, same mark
 * loop as issue #5). Translated guest threads run on their own guest stack and host threads that call guest code on the
 * backend's private stack, while the host pthread keeps another one. The backend below switches to the stack it is
 * given exactly as FEX does, so the collector's scan from the guest rsp to the reported base is real. POSIX x86-64 only. */
#define _GNU_SOURCE
#include "guest_cpu.h"
#include "guest_entry.h"
#include "runtime.h"
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define PAGE ((uintptr_t)4096)
#define PRIVATE_STACK ((size_t)1 << 20)

int64_t runtime_file_pread(int fd, void *buffer, uint64_t size, int64_t offset) {
    (void)fd; (void)buffer; (void)size; (void)offset;
    return -1;
}
void runtime_log_exit_request(const char *api, int status, uintptr_t caller) {
    (void)caller;
    printf("  [fail] the runtime ended the process (%s, status %d)\n", api, status);
    fflush(stdout);
    _Exit(status ? status : 1);
}
void sos_thread_label_set(const char *name) { (void)name; }
void runtime_thread_keys_cleanup(void) {}
void runtime_signal_deliver_pending(void) {}
void runtime_signal_interrupt(void *native) { (void)native; }
int runtime_signal_deliverable(void) { return 0; }
void runtime_module_tls_release(void) {}
uintptr_t runtime_mutex_resolve(const char *name) { (void)name; return 0; }
uintptr_t runtime_rwlock_resolve(const char *name) { (void)name; return 0; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    for (size_t i = 0; i < count; ++i) if (!strcmp(table[i].name, name)) return (uintptr_t)table[i].function;
    return 0;
}

/* A translated backend with FEX's stack rules (guest_cpu_fex.cpp): guest_call_on_stack runs on the given stack and keeps
 * it for later calls; a thread without one gets a private 1 MiB guest stack; call_info reports [private, top). */
static __thread unsigned char *private_stack, *stack_top;

GuestCpuBackend guest_cpu_backend(void) { return GUEST_CPU_FEX; }
void guest_set_gs_base(uint64_t base) { (void)base; }
int guest_context_get(GuestContext *out) { (void)out; return 0; }
void guest_cpu_watch_activity(GuestCpuActivity *slot) { (void)slot; }
int guest_cpu_return_now(uint64_t retval) { (void)retval; return 0; }
int guest_cpu_take_fault_context(GuestFault *out, GuestContext *ctx) { (void)out; (void)ctx; return 0; }
static __thread int thread_exits;
void guest_cpu_thread_exit(void) {
    ++thread_exits;
    if (private_stack) munmap(private_stack, PRIVATE_STACK);
    private_stack = stack_top = NULL;
}
static void *enter(uintptr_t entry, const uint64_t *args, unsigned count, unsigned char *top) {
    return sos_guest_enter((void *)entry, (void *)(uintptr_t)(count ? args[0] : 0), (void *)(uintptr_t)(count > 1 ? args[1] : 0),
                           top);
}
uint64_t guest_call_on_stack(uintptr_t entry, const uint64_t *args, unsigned count, void *top) {
    stack_top = top;
    return (uint64_t)(uintptr_t)enter(entry, args, count, top);
}
uint64_t guest_call(uintptr_t entry, const uint64_t *args, unsigned count) {
    if (!stack_top) {
        void *stack = mmap(NULL, PRIVATE_STACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (stack == MAP_FAILED) return 0;
        private_stack = stack;
        stack_top = private_stack + PRIVATE_STACK;
    }
    return (uint64_t)(uintptr_t)enter(entry, args, count, stack_top - 4096);
}
void guest_cpu_call_info(uint64_t *stack_low, uint64_t *stack_high, uint64_t *return_address) {
    *stack_high = (uint64_t)(uintptr_t)stack_top;
    *stack_low = (uint64_t)(uintptr_t)private_stack;
    *return_address = 0;
}

typedef void *(ABI *Entry)(void *);
typedef void *(ABI *SelfFn)(void);
typedef int32_t (ABI *AttrFn)(void **);
typedef int32_t (ABI *AttrGetFn)(void *, void **);
typedef int32_t (ABI *AttrAddrFn)(void **, void **);
typedef int32_t (ABI *AttrSizeFn)(void **, uint64_t *);
typedef int32_t (ABI *CreateFn)(void **, void **, Entry, void *, const char *);
typedef int32_t (ABI *JoinFn)(void *, void **);

static SelfFn self_fn;
static AttrFn attr_init_fn, attr_destroy_fn;
static AttrGetFn attr_get_fn;
static AttrAddrFn attr_addr_fn;
static AttrSizeFn attr_size_fn;
static CreateFn create_fn;
static JoinFn join_fn;
static int failures, checks;

static void check(const char *name, int ok) {
    ++checks;
    printf("  [%s] %s\n", ok ? "ok" : "fail", name);
    if (!ok) ++failures;
    fflush(stdout);
}

typedef struct { uintptr_t low, high; } Bounds;

static Bounds reported_bounds(void) {
    void *attr = NULL, *address = NULL;
    uint64_t size = 0;
    if (attr_init_fn(&attr) || attr_get_fn(self_fn(), &attr) || attr_addr_fn(&attr, &address) || attr_size_fn(&attr, &size))
        return (Bounds){0, 0};
    attr_destroy_fn(&attr);
    return (Bounds){(uintptr_t)address, (uintptr_t)address + size};
}
static Bounds host_bounds(void) {
    pthread_attr_t attr;
    void *address = NULL;
    size_t size = 0;
    if (pthread_getattr_np(pthread_self(), &attr)) return (Bounds){0, 0};
    pthread_attr_getstack(&attr, &address, &size);
    pthread_attr_destroy(&attr);
    return (Bounds){(uintptr_t)address, (uintptr_t)address + size};
}
static __attribute__((noinline)) uintptr_t current_rsp(void) {
    uintptr_t sp;
    __asm__ volatile("movq %%rsp, %0" : "=r"(sp));
    return sp;
}
static int contains(Bounds b, uintptr_t address) { return b.low <= address && address < b.high; }
static int same(Bounds a, Bounds b) { return a.low == b.low && a.high == b.high; }
static int mapped(uintptr_t address) {
    return msync((void *)(address & ~(PAGE - 1)), PAGE, MS_ASYNC) == 0 || errno != ENOMEM;
}
/* msync counts a PROT_NONE guard page as mapped, so the kernel is asked to read it: write() fails instead of faulting. */
static int probe_pipe[2];
static int readable(uintptr_t page) {
    char byte;
    return write(probe_pipe[1], (const void *)page, 1) == 1 && read(probe_pipe[0], &byte, 1) == 1;
}
/* The collector's scan of [sp, high), stopped at the first unreadable page instead of faulting there; 0 when every word
 * was read. */
static uintptr_t scan(uintptr_t sp, uintptr_t high) {
    if (sp >= high) return sp ? sp : 1;
    for (uintptr_t page = sp & ~(PAGE - 1); page < high; page += PAGE)
        if (!readable(page)) return page < sp ? sp : page;
    volatile uint64_t sum = 0;
    for (uintptr_t word = sp; word + sizeof(uint64_t) <= high; word += sizeof(uint64_t)) sum += *(volatile uint64_t *)word;
    (void)sum;
    return 0;
}

typedef struct {
    uintptr_t rsp, stack_end, scan_stop, old_scan_stop;
    Bounds seen, host;
} Observed;

static ABI void *observe(void *argument) {
    Observed *o = argument;
    o->rsp = current_rsp();
    o->seen = reported_bounds();
    o->host = host_bounds();
    o->stack_end = runtime_thread_stack_end();
    o->scan_stop = scan(o->rsp, o->seen.high);
    o->old_scan_stop = scan(o->rsp, o->host.high);
    return NULL;
}

typedef struct {
    int exits_after_detach, exits_after_second_detach, stack_released;
} Released;
static Released decoder_released;

static void *host_thread(void *argument) {
    runtime_thread_attach_host("decoder");
    guest_call((uintptr_t)observe, (const uint64_t[]){(uint64_t)(uintptr_t)argument}, 1);
    Observed *o = argument;
    o->host.low = (uintptr_t)private_stack;
    o->host.high = (uintptr_t)private_stack + PRIVATE_STACK;
    const uintptr_t stack = (uintptr_t)private_stack;
    runtime_thread_detach_host();
    decoder_released.exits_after_detach = thread_exits;
    decoder_released.stack_released = stack && !private_stack && !mapped(stack);
    runtime_thread_detach_host();
    decoder_released.exits_after_second_detach = thread_exits;
    return NULL;
}

static int resolve(void) {
    runtime_thread_attach_main();
    self_fn = (SelfFn)runtime_thread_resolve("aI+OeCz8xrQ#libkernel");
    attr_init_fn = (AttrFn)runtime_thread_resolve("nsYoNRywwNg#libkernel");
    attr_destroy_fn = (AttrFn)runtime_thread_resolve("62KCwEMmzcM#libkernel");
    attr_get_fn = (AttrGetFn)runtime_thread_resolve("x1X76arYMxU#libkernel");
    attr_addr_fn = (AttrAddrFn)runtime_extra_resolve("scePthreadAttrGetstackaddr");
    attr_size_fn = (AttrSizeFn)runtime_thread_resolve("-fA+7ZlGDQs#libkernel");
    create_fn = (CreateFn)runtime_thread_resolve("6UgtwV+0zb4#libkernel");
    join_fn = (JoinFn)runtime_thread_resolve("onNY9Byn-W8#libkernel");
    return self_fn && attr_init_fn && attr_destroy_fn && attr_get_fn && attr_addr_fn && attr_size_fn && create_fn && join_fn;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (pipe(probe_pipe)) return 2;
    check("the guest pthread exports resolve", resolve());

    Observed worker;
    memset(&worker, 0, sizeof(worker));
    void *handle = NULL;
    const int ran = create_fn(&handle, NULL, observe, &worker, "posix") == 0 && join_fn(handle, NULL) == 0;
    printf("  guest thread rsp 0x%lx, reported 0x%lx-0x%lx, host pthread 0x%lx-0x%lx\n", (unsigned long)worker.rsp,
           (unsigned long)worker.seen.low, (unsigned long)worker.seen.high, (unsigned long)worker.host.low,
           (unsigned long)worker.host.high);
    check("a translated guest thread runs on its guest stack, not on its host pthread stack",
          ran && worker.rsp && !contains(worker.host, worker.rsp));
    check("crash reproduced: a scan from that rsp to the host pthread base leaves the guest stack",
          ran && worker.old_scan_stop != 0);
    check("the translated guest thread reports the stack that holds its rsp", ran && contains(worker.seen, worker.rsp));
    check("the translated guest thread does not report its host pthread stack", ran && !same(worker.seen, worker.host));
    check("the collector's scan from rsp to the reported base reads every word", ran && worker.scan_stop == 0);
    check("runtime_thread_stack_end is the reported base", ran && worker.stack_end == worker.seen.high);

    Observed decoder;
    memset(&decoder, 0, sizeof(decoder));
    pthread_t thread;
    const int hosted = pthread_create(&thread, NULL, host_thread, &decoder) == 0 && pthread_join(thread, NULL) == 0;
    printf("  host thread rsp 0x%lx, reported 0x%lx-0x%lx, private guest stack 0x%lx-0x%lx\n", (unsigned long)decoder.rsp,
           (unsigned long)decoder.seen.low, (unsigned long)decoder.seen.high, (unsigned long)decoder.host.low,
           (unsigned long)decoder.host.high);
    check("a host thread calling guest code reports the backend's private guest stack",
          hosted && decoder.host.low && same(decoder.seen, decoder.host));
    check("that stack holds its rsp and the scan reads every word",
          hosted && contains(decoder.seen, decoder.rsp) && decoder.scan_stop == 0);
    check("detaching the host thread releases its guest CPU state once and unmaps its private guest stack",
          hosted && decoder_released.exits_after_detach == 1 && decoder_released.stack_released);
    check("a second detach of the same host thread releases nothing", hosted && decoder_released.exits_after_second_detach == 1);

    printf("fex-thread-stack tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
