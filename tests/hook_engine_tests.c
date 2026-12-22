/* The detour engine of every native hook, on guest code that runs: natively on x86-64 and on the real FEXCore on ARM64
 * (tools/test_android_fex.ps1). Registers, flags, ymm, red zone and stack of each stub kind, and detours that come and go
 * while other threads run the code. */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include "guest_start.h"
#include "sos_cheat_patch.h"
#include "sos_guest_call.h"

static unsigned checks, failures;
#define CHECK(test, name) \
    do { \
        ++checks; \
        if (!(test)) { \
            ++failures; \
            printf("  [fail] %s: %s (line %d)\n", name, #test, __LINE__); \
        } \
    } while (0)

enum { PageSize = 4096, CodeBytes = 4 * PageSize, RedSlots = 16, Vectors = 16, Registers = 14 };

static uint8_t *map_code(void *at) {
#ifdef _WIN32
    return VirtualAlloc(at, CodeBytes, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
#else
    void *p = mmap(at, CodeBytes, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? NULL : p;
#endif
}

/* A POSIX hook write leaves its page read-execute. */
static void unseal_code(uint8_t *code) {
#ifndef _WIN32
    mprotect(code, CodeBytes, PROT_READ | PROT_WRITE | PROT_EXEC);
#else
    (void)code;
#endif
}

static void unmap_code(uint8_t *code) {
    sos_guest_code_changed(code, CodeBytes);
#ifdef _WIN32
    VirtualFree(code, 0, MEM_RELEASE);
#else
    munmap(code, CodeBytes);
#endif
}

/* ---- the probe: loads every register, the flags and the red zone, runs one site, stores them all again ------------- */

typedef struct {
    uint64_t gpr[Registers]; /* rax rcx rdx rbx rbp rsi rdi r8 r9 r10 r11 r12 r13 r14 */
    uint64_t r15, flags, rsp, executed;
    uint64_t red[RedSlots];
    uint8_t ymm[Vectors][32];
} State;

typedef struct {
    State in, out;
} Probe;

typedef struct {
    uint8_t *at;
} Asm;

static void put(Asm *a, const void *data, size_t size) {
    memcpy(a->at, data, size);
    a->at += size;
}
#define PUT(a, ...) put(a, (const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}))

static void put32(Asm *a, size_t value) {
    const uint32_t v = (uint32_t)value;
    put(a, &v, sizeof(v));
}

static const uint8_t machine[Registers + 1] = {0, 1, 2, 3, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
enum { SlotRdi = 6 };

/* mov r64, [rdi + disp32] or its store. */
static void mov_state(Asm *a, unsigned reg, size_t offset, bool load) {
    PUT(a, (uint8_t)(0x48 | (reg > 7 ? 4 : 0)), load ? 0x8b : 0x89, (uint8_t)(0x80 | ((reg & 7) << 3) | 7));
    put32(a, offset);
}

static void ymm_state(Asm *a, unsigned reg, size_t offset, bool load) {
    PUT(a, 0xc5, (uint8_t)(reg > 7 ? 0x7c : 0xfc), load ? 0x10 : 0x11, (uint8_t)(0x80 | ((reg & 7) << 3) | 7));
    put32(a, offset);
}

static size_t gpr_offset(unsigned i) { return i == Registers ? offsetof(State, r15) : offsetof(State, gpr) + 8 * i; }

/* Returns the 16-byte aligned place of the site, which `site_length` nops hold until the test writes it. */
static uint8_t *write_probe(uint8_t *at, unsigned site_length) {
    enum { In = offsetof(Probe, in), Out = offsetof(Probe, out) };
    Asm a = {at};
    PUT(&a, 0x53, 0x55, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xec, 0x18);
    PUT(&a, 0x48, 0x89, 0x3c, 0x24);                                     /* [rsp] = probe */
    PUT(&a, 0x48, 0xc7, 0x44, 0x24, 0x08, 0, 0, 0, 0);                  /* [rsp + 8] = 0: the site's side effect */
    PUT(&a, 0xff, 0xb7), put32(&a, In + offsetof(State, flags)), PUT(&a, 0x9d);
    for (unsigned i = 0; i < Vectors; ++i) ymm_state(&a, i, In + offsetof(State, ymm) + 32 * i, true);
    for (unsigned i = 0; i < RedSlots; ++i) {
        mov_state(&a, 0, In + offsetof(State, red) + 8 * i, true);
        PUT(&a, 0x48, 0x89, 0x44, 0x24, (uint8_t)(0x80 + 8 * i));
    }
    for (unsigned i = 0; i <= Registers; ++i)
        if (i != SlotRdi) mov_state(&a, machine[i], In + gpr_offset(i), true);
    mov_state(&a, 7, In + gpr_offset(SlotRdi), true);
    while (((uintptr_t)a.at & 15) != 0) PUT(&a, 0x90);
    uint8_t *site = a.at;
    for (unsigned i = 0; i < site_length; ++i) PUT(&a, 0x90);
    PUT(&a, 0x48, 0x87, 0x3c, 0x24); /* xchg [rsp], rdi */
    for (unsigned i = 0; i <= Registers; ++i)
        if (i != SlotRdi) mov_state(&a, machine[i], Out + gpr_offset(i), false);
    for (unsigned i = 0; i < Vectors; ++i) ymm_state(&a, i, Out + offsetof(State, ymm) + 32 * i, false);
    for (unsigned i = 0; i < RedSlots; ++i) {
        PUT(&a, 0x48, 0x8b, 0x44, 0x24, (uint8_t)(0x80 + 8 * i));
        mov_state(&a, 0, Out + offsetof(State, red) + 8 * i, false);
    }
    mov_state(&a, 4, Out + offsetof(State, rsp), false);
    PUT(&a, 0x9c, 0x58); /* pushfq; pop rax */
    mov_state(&a, 0, Out + offsetof(State, flags), false);
    PUT(&a, 0x48, 0x8b, 0x04, 0x24);
    mov_state(&a, 0, Out + gpr_offset(SlotRdi), false);
    PUT(&a, 0x48, 0x8b, 0x44, 0x24, 0x08);
    mov_state(&a, 0, Out + offsetof(State, executed), false);
    PUT(&a, 0xc5, 0xf8, 0x77, 0x48, 0x83, 0xc4, 0x18);
    PUT(&a, 0x41, 0x5f, 0x41, 0x5e, 0x41, 0x5d, 0x41, 0x5c, 0x5d, 0x5b, 0xc3);
    return site;
}

enum { ArithmeticFlags = 0x8d5, ZeroFlag = 0x40, AllFlags = 0x202 | ArithmeticFlags, OnlyCarry = 0x203 };

static void fill(Probe *p, uint64_t seed, uint64_t flags) {
    memset(p, 0, sizeof(*p));
    uint64_t x = seed;
    uint64_t *words[] = {p->in.gpr, p->in.red, (uint64_t *)(void *)p->in.ymm};
    const size_t counts[] = {Registers + 1, RedSlots, Vectors * 4};
    for (size_t g = 0; g < 3; ++g)
        for (size_t i = 0; i < counts[g]; ++i) words[g][i] = x = x * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    p->in.flags = flags;
}

/* ---- handlers ------------------------------------------------------------------------------------------------------ */

static const uint8_t *clobber; /* guest code that destroys every volatile register, the flags and all of ymm */
static unsigned runs, misaligned, wrong_context;
static int handler_result;
static bool handler_writes;
static const State *expected;
static uint64_t expected_rsp_shift, seen_rsp;

static int SOS_CHEAT_SYSV probe_handler(SosCheatContext *c, SosCheatVector *v) {
    ++runs;
    if (GUEST_STACK_MISALIGNED()) ++misaligned;
    const uint64_t got[] = {c->rax, c->rcx, c->rdx, c->rbx, c->rbp, c->rsi, c->rdi, c->r8,
                            c->r9,  c->r10, c->r11, c->r12, c->r13, c->r14, c->r15};
    if (memcmp(got, expected->gpr, sizeof(got)) || memcmp(v, expected->ymm, sizeof(expected->ymm)) ||
        (c->rflags & ArithmeticFlags) != (expected->flags & ArithmeticFlags)) ++wrong_context;
    seen_rsp = sos_cheat_guest_rsp(c) + expected_rsp_shift;
    sos_guest_call_ints(clobber, (const uint64_t[]){1, 2}, 2);
    if (handler_writes) {
        c->rax = 0x1234567890abcdef;
        v[3].f[5] = 42.0f;
    }
    return handler_result;
}

static bool install(SosCheatDetour *detour, uint8_t *code, const SosCheatSite *site, const uint8_t *stub, size_t built) {
    return built && built <= SOS_CHEAT_STUB_SIZE && sos_cheat_detour_prepare(detour, code, site, stub) &&
           sos_cheat_detour_write(detour, 1) == SOS_CHEAT_WRITE_DONE;
}

static SosCheatSite make_site(const uint8_t *code, const uint8_t *at, uint8_t length, uint8_t executed) {
    SosCheatSite site = {.rva = (uint32_t)(at - code), .length = length, .executed = executed, .rip_displacement = -1,
                         .method = {0, CodeBytes}};
    memcpy(site.original, at, length);
    return site;
}

static void same_state(const Probe *p, const char *name, unsigned red_slots) {
    CHECK(!memcmp(p->out.gpr, p->in.gpr, sizeof(p->in.gpr)) && p->out.r15 == p->in.r15, name);
    CHECK(!memcmp(p->out.ymm, p->in.ymm, sizeof(p->in.ymm)), name);
    CHECK(((p->out.flags ^ p->in.flags) & ArithmeticFlags) == 0, name);
    CHECK(!memcmp(p->out.red, p->in.red, red_slots * sizeof(p->in.red[0])), name);
    CHECK(seen_rsp == p->out.rsp, name);
}

static void run_probe(const uint8_t *code, Probe *p, int result, uint64_t flags, uint64_t rsp_shift) {
    fill(p, 77 + (unsigned)result + flags, flags);
    expected = &p->in;
    expected_rsp_shift = rsp_shift;
    handler_result = result;
    sos_guest_call_ints(code, (const uint64_t[]){SOS_GUEST_ARG(p)}, 1);
}

static const uint8_t mark_site[] = {0xc6, 0x44, 0x24, 0x08, 0x01};   /* mov byte [rsp + 8], 1 */
static const uint8_t mark_callee[] = {0xc6, 0x44, 0x24, 0x10, 0x01}; /* the same from a called function */
enum { Function = 2 * PageSize, Target = Function + 64, Clobber = Function + 128, Stub = 3 * PageSize };

static uint8_t *new_code(void) {
    uint8_t *code = map_code(NULL);
    if (!code) {
        CHECK(code != NULL, "code memory");
        return NULL;
    }
    memset(code, 0xcc, CodeBytes);
    const uint8_t destroy[] = {0xc5, 0xfc, 0x77, 0x31, 0xc0, 0x31, 0xc9, 0x31, 0xd2, 0x31, 0xf6, 0x31, 0xff, 0x45, 0x31, 0xc0,
                               0x45, 0x31, 0xc9, 0x45, 0x31, 0xd2, 0x45, 0x31, 0xdb, 0xc3};
    memcpy(code + Clobber, destroy, sizeof(destroy));
    clobber = code + Clobber;
    runs = misaligned = wrong_context = 0;
    handler_writes = false;
    return code;
}

static void test_plain_stub(void) {
    static const char *const name = "plain stub";
    uint8_t *code = new_code();
    if (!code) return;
    uint8_t *at = write_probe(code, sizeof(mark_site));
    memcpy(at, mark_site, sizeof(mark_site));
    const SosCheatSite site = make_site(code, at, sizeof(mark_site), sizeof(mark_site));
    sos_guest_code_changed(code, CodeBytes);
    Probe p;
    run_probe(code, &p, 0, AllFlags, 0);
    seen_rsp = p.out.rsp;
    same_state(&p, "probe without a hook", RedSlots);
    CHECK(runs == 0 && p.out.executed == 1, "probe without a hook");

    SosCheatDetour detour;
    const bool ready = install(&detour, code, &site, code + Stub,
                               sos_cheat_stub_build(code + Stub, SOS_CHEAT_STUB_SIZE, code, &site, probe_handler));
    CHECK(ready, name);
    if (ready) {
        for (int result = 0; result < 2; ++result) {
            for (int f = 0; f < 2; ++f) {
                run_probe(code, &p, result, f ? AllFlags : 0x202, 0);
                same_state(&p, name, RedSlots);
                CHECK(p.out.executed == (result ? 0u : 1u), name);
            }
        }
        CHECK(runs == 4 && misaligned == 0 && wrong_context == 0, name);
        handler_writes = true;
        run_probe(code, &p, 1, AllFlags, 0);
        float changed;
        memcpy(&changed, p.out.ymm[3] + 20, sizeof(changed));
        CHECK(p.out.gpr[0] == 0x1234567890abcdef && changed == 42.0f && p.out.gpr[1] == p.in.gpr[1], "a handler changes the guest's registers");
        handler_writes = false;
        CHECK(sos_cheat_detour_write(&detour, 0) == SOS_CHEAT_WRITE_DONE && !memcmp(at, mark_site, sizeof(mark_site)), name);
        run_probe(code, &p, 1, AllFlags, 0);
        CHECK(runs == 5 && p.out.executed == 1, "a removed hook no longer runs");
    }
    unmap_code(code);
}

static void test_return_stub(void) {
    static const char *const name = "return stub";
    uint8_t *code = new_code();
    if (!code) return;
    uint8_t *at = write_probe(code, 5);
    const int32_t distance = (int32_t)(code + Function - (at + 5));
    at[0] = 0xe8;
    memcpy(at + 1, &distance, sizeof(distance));
    memcpy(code + Function, mark_callee, sizeof(mark_callee));
    code[Function + sizeof(mark_callee)] = 0xc3;
    const SosCheatSite site = make_site(code, code + Function, sizeof(mark_callee), sizeof(mark_callee));
    SosCheatDetour detour;
    const bool ready = install(&detour, code, &site, code + Stub,
                               sos_cheat_stub_build_with_return(code + Stub, SOS_CHEAT_STUB_SIZE, code, &site, probe_handler));
    CHECK(ready, name);
    Probe p;
    for (int result = 0; ready && result < 2; ++result) {
        run_probe(code, &p, result, AllFlags, 8);
        same_state(&p, name, RedSlots - 1);
        CHECK(p.out.executed == (result ? 0u : 1u), name);
    }
    CHECK(!ready || (runs == 2 && misaligned == 0 && wrong_context == 0), name);
    unmap_code(code);
}

static void test_branch_stub(void) {
    static const char *const name = "branch stub";
    uint8_t *code = new_code();
    if (!code) return;
    /* jne over: mov byte [rsp + 8], 1 ; over: */
    uint8_t *at = write_probe(code, 16);
    memcpy(at, (const uint8_t[]){0x0f, 0x85, 5, 0, 0, 0}, 6);
    memcpy(at + 6, mark_site, sizeof(mark_site));
    SosCheatSite site = make_site(code, at, 6, 6);
    site.rip_displacement = 2;
    SosCheatDetour detour;
    const bool ready = install(&detour, code, &site, code + Stub,
                               sos_cheat_stub_build_with_branch(code + Stub, SOS_CHEAT_STUB_SIZE, code, &site, probe_handler));
    CHECK(ready, name);
    Probe p;
    for (int taken = 0; ready && taken < 2; ++taken) {
        for (int result = 0; result < 2; ++result) {
            run_probe(code, &p, result, taken ? OnlyCarry : 0x202 | ZeroFlag, 0);
            same_state(&p, name, RedSlots);
            CHECK(p.out.executed == (taken || result ? 0u : 1u), name);
        }
    }
    CHECK(!ready || (runs == 4 && misaligned == 0 && wrong_context == 0), name);
    unmap_code(code);
}

static void test_tail_stub(void) {
    static const char *const name = "tail stub";
    uint8_t *code = new_code();
    if (!code) return;
    uint8_t *at = write_probe(code, 5);
    const int32_t distance = (int32_t)(code + Function - (at + 5));
    at[0] = 0xe8;
    memcpy(at + 1, &distance, sizeof(distance));
    /* push rbp ; push rbx ; nops to the next block ; pop rbx ; pop rbp ; ret ; nop ; nop */
    memset(code + Function, 0x90, 32);
    code[Function] = 0x55;
    code[Function + 1] = 0x53;
    memcpy(code + Function + 16, (const uint8_t[]){0x5b, 0x5d, 0xc3}, 3);
    memcpy(code + Target, mark_callee, sizeof(mark_callee));
    code[Target + sizeof(mark_callee)] = 0xc3;
    const SosCheatSite site = make_site(code, code + Function + 16, 5, 3);
    SosCheatDetour detour;
    const bool ready = install(&detour, code, &site, code + Stub,
                               sos_cheat_stub_build_with_tail(code + Stub, SOS_CHEAT_STUB_SIZE, code, &site, probe_handler, code + Target));
    CHECK(ready, name);
    Probe p;
    for (int result = 0; ready && result < 2; ++result) {
        run_probe(code, &p, result, AllFlags, 24);
        same_state(&p, name, RedSlots - 3);
        CHECK(p.out.executed == (result ? 1u : 0u), name);
    }
    CHECK(!ready || (runs == 2 && misaligned == 0 && wrong_context == 0), name);
    unmap_code(code);
}

/* ---- several hooks and several threads ----------------------------------------------------------------------------- */

static uint32_t counted[2];

static int SOS_CHEAT_SYSV count_first(SosCheatContext *c, SosCheatVector *v) {
    (void)v;
    __atomic_add_fetch(&counted[0], 1, __ATOMIC_RELAXED);
    c->rax = 0x7777;
    return 1;
}

static int SOS_CHEAT_SYSV count_second(SosCheatContext *c, SosCheatVector *v) {
    (void)v;
    __atomic_add_fetch(&counted[1], 1, __ATOMIC_RELAXED);
    c->rdx = 0x2222;
    return 1;
}

static uint32_t call(const uint8_t *code) { return (uint32_t)sos_guest_call_ints(code, (const uint64_t[]){0}, 1); }

static void mov_eax(uint8_t *at, uint32_t value) {
    at[0] = 0xb8;
    memcpy(at + 1, &value, sizeof(value));
}

static void test_shared_block(void) {
    static const char *const name = "two hooks in one 16-byte block";
    uint8_t *code = new_code();
    if (!code) return;
    /* mov eax, 0x4444 ; mov edx, 1 ; add eax, edx ; ret */
    mov_eax(code, 0x4444);
    mov_eax(code + 5, 1);
    code[5] = 0xba;
    memcpy(code + 10, (const uint8_t[]){0x01, 0xd0, 0xc3}, 3);
    const SosCheatSite first = make_site(code, code, 5, 5), second = make_site(code, code + 5, 5, 5);
    sos_guest_code_changed(code, CodeBytes);
    CHECK(call(code) == 0x4445, name);
    SosCheatDetour a, b;
    counted[0] = counted[1] = 0;
    CHECK(install(&a, code, &first, code + Stub, sos_cheat_stub_build(code + Stub, SOS_CHEAT_STUB_SIZE, code, &first, count_first)), name);
    CHECK(call(code) == 0x7778, name);
    unseal_code(code);
    CHECK(install(&b, code, &second, code + Stub + SOS_CHEAT_STUB_SIZE,
                  sos_cheat_stub_build(code + Stub + SOS_CHEAT_STUB_SIZE, SOS_CHEAT_STUB_SIZE, code, &second, count_second)), name);
    CHECK(call(code) == 0x9999 && counted[0] == 2 && counted[1] == 1, name);
    CHECK(sos_cheat_detour_write(&a, 0) == SOS_CHEAT_WRITE_DONE && call(code) == 0x6666, name);
    CHECK(sos_cheat_detour_write(&b, 0) == SOS_CHEAT_WRITE_DONE && call(code) == 0x4445, name);
    CHECK(counted[0] == 2 && counted[1] == 2, name);
    unseal_code(code);
    code[0] = 0x90;
    CHECK(sos_cheat_detour_write(&a, 1) == SOS_CHEAT_WRITE_MISMATCH && code[0] == 0x90 && sos_cheat_detour_state(&b) == 0,
          "a hook over foreign bytes writes nothing");
    unmap_code(code);
}

static void test_address_reuse(void) {
    static const char *const name = "new code at a released address";
    uint8_t *first = map_code(NULL);
    CHECK(first != NULL, name);
    if (!first) return;
    mov_eax(first, 0x1111);
    first[5] = 0xc3;
    sos_guest_code_changed(first, CodeBytes);
    CHECK(call(first) == 0x1111, name);
    unmap_code(first);
    uint8_t *again = map_code(first);
    if (again != first) {
        printf("  %s: NOT RUN, the system gave another address\n", name);
        if (again) unmap_code(again);
        return;
    }
    mov_eax(again, 0x2222);
    again[5] = 0xc3;
    CHECK(call(again) == 0x2222, name);
    unmap_code(again);
}

enum { Threads = 3, Toggles = 400 };
typedef struct {
    const uint8_t *code;
    uint64_t original, hooked, foreign, stale;
    uint32_t settled; /* the last toggle whose result this thread has seen */
} Runner;
static int running;
static uint32_t toggled; /* 4n: the original is back, 4n + 2: the hook is in, odd: being written */

static void *run_code(void *argument) {
    Runner *r = argument;
    while (__atomic_load_n(&running, __ATOMIC_ACQUIRE)) {
        const uint32_t before = __atomic_load_n(&toggled, __ATOMIC_ACQUIRE);
        const uint32_t got = call(r->code);
        if (got == 0x4444) ++r->original;
        else if (got == 0x7777) ++r->hooked;
        else ++r->foreign;
        if ((before & 1) || before != __atomic_load_n(&toggled, __ATOMIC_ACQUIRE)) continue;
        if (got != ((before & 2) ? 0x7777u : 0x4444u)) ++r->stale;
        __atomic_store_n(&r->settled, before, __ATOMIC_RELEASE);
    }
#if !defined(__x86_64__)
    guest_cpu_thread_exit();
#endif
    return NULL;
}

static bool toggle(const SosCheatDetour *detour, int install, Runner *runners, unsigned count) {
    __atomic_add_fetch(&toggled, 1, __ATOMIC_ACQ_REL);
    const bool written = sos_cheat_detour_write(detour, install) == SOS_CHEAT_WRITE_DONE;
    const uint32_t now = __atomic_add_fetch(&toggled, 1, __ATOMIC_ACQ_REL);
    const time_t limit = time(NULL) + 10;
    for (unsigned i = 0; i < count; ++i)
        while (__atomic_load_n(&runners[i].settled, __ATOMIC_ACQUIRE) != now)
            if (time(NULL) > limit) return false;
    return written;
}

static void test_concurrent_toggle(void) {
    static const char *const name = "a hook toggled while three threads run its code";
    uint8_t *page = new_code();
    if (!page) return;
    /* Off the page start: there it can share its L1 lookup slot with the guest CPU's return address, which evicts it. */
    uint8_t *code = page + 64;
    mov_eax(code, 0x4444);
    code[5] = 0xc3;
    const SosCheatSite site = make_site(code, code, 5, 5);
    sos_guest_code_changed(page, CodeBytes);
    SosCheatDetour detour;
    const size_t built = sos_cheat_stub_build(code + Stub, SOS_CHEAT_STUB_SIZE, code, &site, count_first);
    const bool prepared = built && sos_cheat_detour_prepare(&detour, code, &site, code + Stub);
    CHECK(prepared, name);
    if (!prepared) return;
    counted[0] = 0;
    toggled = 0;
    __atomic_store_n(&running, 1, __ATOMIC_RELEASE);
    Runner runners[Threads];
    pthread_t threads[Threads];
    unsigned started = 0;
    for (; started < Threads; ++started) {
        runners[started] = (Runner){.code = code};
        if (pthread_create(&threads[started], NULL, run_code, &runners[started])) break;
    }
    unsigned refused = 0;
    for (int i = 0; i < Toggles; ++i) {
        refused += !toggle(&detour, 1, runners, started);
        if (call(code) != 0x7777) ++refused;
        refused += !toggle(&detour, 0, runners, started);
        if (call(code) != 0x4444) ++refused;
    }
    __atomic_store_n(&running, 0, __ATOMIC_RELEASE);
    uint64_t hooked = Toggles, original = 0, foreign = 0, stale = 0;
    for (unsigned i = 0; i < started; ++i) {
        pthread_join(threads[i], NULL);
        hooked += runners[i].hooked;
        original += runners[i].original;
        foreign += runners[i].foreign;
        stale += runners[i].stale;
    }
    printf("  %s: %u toggles, %llu hooked and %llu original calls\n", name, (unsigned)Toggles, (unsigned long long)hooked,
           (unsigned long long)original);
    CHECK(started == Threads && refused == 0 && foreign == 0 && original > 0 && hooked == counted[0], name);
    CHECK(sos_cheat_detour_state(&detour) == 0, name);
    CHECK(stale == 0, "a thread ran the old code after a toggle");
    unmap_code(page);
}

int main(void) {
    if (!guest_start("Hook engine")) return 1;
    if (!sos_guest_avx()) {
        printf("Hook engine: NOT RUN, no AVX\n");
        return 1;
    }
    test_plain_stub();
    test_return_stub();
    test_branch_stub();
    test_tail_stub();
    test_shared_block();
    test_address_reuse();
    test_concurrent_toggle();
    printf("Hook engine: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
