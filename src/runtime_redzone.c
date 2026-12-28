/* Red-zone safety for guest functions (Windows).
 *
 * Guest code follows the System V x86-64 ABI: a leaf function may keep data in the 128 bytes below
 * rsp (the red zone). GPU page tracking resolves its write faults on the faulting guest thread, and
 * Windows builds the exception frame on that thread's stack directly below rsp, over those bytes:
 * the function then carries on with corrupted locals.
 *
 * At load time, after every other change to guest code, the guest functions are found from the
 * image's .eh_frame_hdr tables and decoded; in each function that accesses memory below rsp, every
 * access that can fault (base register not rsp, not rip-relative) is moved into a stub:
 *     lea rsp, [rsp - 128]; <the access, with the instructions after it if it is short>;
 *     lea rsp, [rsp + 128]; jmp back
 * (lea leaves the flags alone), so an exception frame lands below the function's red zone. A site
 * needs 5 bytes for its jmp; instructions moved along never cross a branch target. Functions that a
 * patch changed (a branch out of the image or into the middle of another function) are left alone,
 * as are functions with an indirect jump that is not a bounded 32-bit jump table outside the code
 * (resolve_jump_tables): its targets would be unknown.
 *
 * A host without MOVBE, BMI1 or SSE4a raises #UD at those instructions, which loader.c emulates; the exception frame
 * lands the same way, so in a red-zone function they are moved into stubs like the faulting accesses. An INSERTQ with
 * immediates (the SSE4a instruction the game's code uses) is replaced by equivalent host code in a stub, in every
 * function that has one, instead of being emulated at run time.
 *
 * The read-only analysis runs on several threads (redzone_analysis.c) and is kept between runs (redzone_cache.c); the
 * code is rewritten by this thread alone, in image order, so the result does not depend on the threads.
 *
 * SOS_RED_ZONE=0: off. SOS_RED_ZONE=list: each rewritten function is printed. SOS_RED_ZONE_WORKERS=n: analysis threads.
 * SOS_RED_ZONE_SCRIBBLE=1 (test): after each GPU page-tracking fault the guest survives, the 128
 * bytes below the faulting rsp are filled with 0xcc, as a Windows build that leaves no slack there
 * does. A fault at an access of a red-zone function that could not be moved is reported once. */
#include "runtime.h"
#include "isa_emulate.h"
#include "redzone_analysis.h"
#include "redzone_cache.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#ifdef _WIN32
#include <windows.h>
#include <Zydis/Zydis.h>
#include <cpuid.h>

typedef struct { uint64_t begin, end; uint8_t red, hooked, bad, indirect, rewrite, tables; } RzFunction;
/* One decoded instruction of a function being rewritten. branch: a direct jcc (1) or jmp (2)
 * that a stub can repeat with a 32-bit displacement (cc: its condition), to image offset `to`. */
typedef struct { uint64_t at, to; uint8_t length, fault, move, target, moved, branch, cc, rewrite; } RzOp;

static unsigned char *rz_image;
static uint64_t rz_size, rz_code_end;
static uint8_t *rz_targets; /* one bit per image byte up to rz_code_end */
static ZydisDecoder rz_decoder;
/* Stub space: 64 KiB chunks within jump range of the image. */
#define RZ_CHUNK ((size_t)64 << 10)
#define RZ_MAX_CHUNKS 128
static unsigned char *rz_chunk[RZ_MAX_CHUNKS];
static size_t rz_chunks, rz_chunk_used, rz_stub_bytes;
static int rz_no_space;
static unsigned char *allocate_near(size_t bytes);
/* Faulting accesses in red-zone functions that stayed in place (sorted image offsets). */
static uint32_t *rz_skipped;
static volatile LONG *rz_warned;
static size_t rz_skipped_count, rz_skipped_cap;
static int rz_scribble, rz_ready, rz_protecting;
static unsigned rz_isa_needed;
static int rz_rewrite_insertq;
static uint64_t rz_rewritten;
/* Each stub's start and the site it replaces (sorted by stub); test mode diagnostics: the red-zone
 * functions (sorted ranges), first-fault flags, fault counts. */
typedef struct { uint32_t begin, end; } RzRange;
static RzRange *rz_red;
static size_t rz_red_count;
typedef struct { uintptr_t stub; uint32_t site; } RzStub;
static RzStub *rz_stubs;
static size_t rz_stub_count, rz_stub_cap;
static volatile LONG *rz_red_seen, *rz_stub_seen;
static volatile LONG rz_scribbles, rz_in_red, rz_in_stub, rz_prints;
static volatile LONG64 rz_last_report;

static int bit_get(const uint8_t *map, uint64_t at) { return at < rz_code_end && ((map[at >> 3] >> (at & 7)) & 1); }
/* From the fault handler: no stdio, whose lock the faulting thread may hold. Standard output is
 * the log (runtime_log.c redirects it). */
static void write_log(const char *line) {
    DWORD written;
    if (*line) WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, (DWORD)strlen(line), &written, NULL);
}

static int decode(uint64_t at, uint64_t end, ZydisDecodedInstruction *in, ZydisDecodedOperand *ops) {
    return ZYAN_SUCCESS(ZydisDecoderDecodeFull(&rz_decoder, rz_image + at, (ZyanUSize)(end - at), in, ops));
}
static int stack_register(ZydisRegister r) {
    return r == ZYDIS_REGISTER_RSP || r == ZYDIS_REGISTER_ESP || r == ZYDIS_REGISTER_SP || r == ZYDIS_REGISTER_SPL;
}
static int control_flow(const ZydisDecodedInstruction *in) {
    switch (in->meta.category) {
    case ZYDIS_CATEGORY_COND_BR: case ZYDIS_CATEGORY_UNCOND_BR: case ZYDIS_CATEGORY_CALL:
    case ZYDIS_CATEGORY_RET: case ZYDIS_CATEGORY_INTERRUPT: case ZYDIS_CATEGORY_SYSCALL:
    case ZYDIS_CATEGORY_SYSRET: case ZYDIS_CATEGORY_SYSTEM:
        return 1;
    default:
        return 0;
    }
}
/* 1 for a relative branch; *target = its image offset, or UINT64_MAX outside the image. */
static int branch_target(const ZydisDecodedInstruction *in, const ZydisDecodedOperand *ops, uint64_t at, uint64_t *target) {
    for (unsigned k = 0; k < in->operand_count_visible; ++k) {
        if (ops[k].type != ZYDIS_OPERAND_TYPE_IMMEDIATE || !ops[k].imm.is_relative) continue;
        ZyanU64 address = 0;
        if (ZYAN_FAILED(ZydisCalcAbsoluteAddress(in, &ops[k], (ZyanU64)(uintptr_t)(rz_image + at), &address))) return 0;
        const uint64_t offset = (uint64_t)address - (uint64_t)(uintptr_t)rz_image;
        *target = offset < rz_size ? offset : UINT64_MAX;
        return 1;
    }
    return 0;
}
static int rewritable(uint64_t at, ZydisMnemonic m) {
    unsigned char scratch[ISA_INSERTQ_REWRITE_MAX];
    return rz_rewrite_insertq && m == ZYDIS_MNEMONIC_INSERTQ && isa_insertq_rewrite(rz_image + at, scratch);
}
static int prefetch(ZydisMnemonic m) {
    return m == ZYDIS_MNEMONIC_PREFETCHNTA || m == ZYDIS_MNEMONIC_PREFETCHT0 || m == ZYDIS_MNEMONIC_PREFETCHT1 ||
           m == ZYDIS_MNEMONIC_PREFETCHT2 || m == ZYDIS_MNEMONIC_PREFETCHW || m == ZYDIS_MNEMONIC_PREFETCH;
}
static int emulated_isa(ZydisMnemonic m) {
    if (rz_isa_needed & ISA_EMULATE_MOVBE && m == ZYDIS_MNEMONIC_MOVBE) return 1;
    if (rz_isa_needed & ISA_EMULATE_SSE4A &&
        (m == ZYDIS_MNEMONIC_EXTRQ || m == ZYDIS_MNEMONIC_INSERTQ || m == ZYDIS_MNEMONIC_MOVNTSD ||
         m == ZYDIS_MNEMONIC_MOVNTSS))
        return 1;
    return rz_isa_needed & ISA_EMULATE_BMI1 &&
           (m == ZYDIS_MNEMONIC_ANDN || m == ZYDIS_MNEMONIC_BEXTR || m == ZYDIS_MNEMONIC_BLSI ||
            m == ZYDIS_MNEMONIC_BLSMSK || m == ZYDIS_MNEMONIC_BLSR);
}
/* fault: the instruction reads or writes memory that can be a GPU-tracked page, or traps for emulation.
 * move: it can run from a stub (no control flow, rsp only as a memory base with a SIB byte,
 * rip-relative only with a 32-bit displacement, no EVEX compressed displacement). */
static void classify(const ZydisDecodedInstruction *in, const ZydisDecodedOperand *ops, RzOp *op) {
    int move = !control_flow(in) && !(in->attributes & (ZYDIS_ATTRIB_HAS_EVEX | ZYDIS_ATTRIB_HAS_MVEX));
    int fault = emulated_isa(in->mnemonic), rsp = 0, rip = 0;
    for (unsigned k = 0; k < in->operand_count; ++k) {
        const ZydisDecodedOperand *o = &ops[k];
        if (o->type == ZYDIS_OPERAND_TYPE_REGISTER && stack_register(o->reg.value)) move = 0;
        if (o->type != ZYDIS_OPERAND_TYPE_MEMORY) continue;
        if (stack_register(o->mem.index)) move = 0;
        if (o->mem.base == ZYDIS_REGISTER_RSP) {
            if (o->visibility != ZYDIS_OPERAND_VISIBILITY_EXPLICIT) move = 0; else rsp = 1;
            continue;
        }
        if (o->mem.base == ZYDIS_REGISTER_RIP) { rip = 1; continue; }
        if (o->mem.type != ZYDIS_MEMOP_TYPE_MEM && o->mem.type != ZYDIS_MEMOP_TYPE_VSIB) continue;
        if (o->mem.segment == ZYDIS_REGISTER_FS || o->mem.segment == ZYDIS_REGISTER_GS) continue; /* TEB */
        if (o->mem.base == ZYDIS_REGISTER_NONE && o->mem.index == ZYDIS_REGISTER_NONE) continue; /* image */
        if (in->mnemonic == ZYDIS_MNEMONIC_NOP || prefetch(in->mnemonic)) continue;
        fault = 1;
    }
    if (rsp && (!(in->attributes & ZYDIS_ATTRIB_HAS_MODRM) || !(in->attributes & ZYDIS_ATTRIB_HAS_SIB) ||
                (in->raw.disp.size && in->raw.disp.offset != in->raw.sib.offset + 1))) move = 0;
    if (rip && in->raw.disp.size != 32) move = 0;
    if (rsp && rip) move = 0;
    op->fault = (uint8_t)fault;
    op->move = (uint8_t)move;
    op->rewrite = (uint8_t)rewritable(op->at, in->mnemonic);
}
/* Copies the instruction at image offset `at` to `out` (its address), fixing an rsp-based
 * displacement (+128: rsp is 128 lower in the stub) or a rip-relative one. Returns the new length,
 * 0 if it cannot be expressed. */
static unsigned relocate(uint64_t at, uint64_t end, unsigned char *out) {
    ZydisDecodedInstruction in;
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
    if (!decode(at, end, &in, ops)) return 0;
    const unsigned char *src = rz_image + at;
    int rsp = 0, rip = 0;
    for (unsigned k = 0; k < in.operand_count_visible; ++k)
        if (ops[k].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            if (ops[k].mem.base == ZYDIS_REGISTER_RSP) rsp = 1;
            if (ops[k].mem.base == ZYDIS_REGISTER_RIP) rip = 1;
        }
    if (rsp) {
        const unsigned modrm = in.raw.modrm.offset, place = in.raw.sib.offset + 1u, old = in.raw.disp.size / 8u;
        const int64_t disp = (old ? in.raw.disp.value : 0) + 128;
        unsigned n = place;
        memcpy(out, src, place);
        if (disp >= -128 && disp <= 127) {
            out[modrm] = (unsigned char)((src[modrm] & 0x3f) | 0x40);
            out[n++] = (unsigned char)(int8_t)disp;
        } else if (disp >= INT32_MIN && disp <= INT32_MAX) {
            const int32_t d = (int32_t)disp;
            out[modrm] = (unsigned char)((src[modrm] & 0x3f) | 0x80);
            memcpy(out + n, &d, 4);
            n += 4;
        } else {
            return 0;
        }
        memcpy(out + n, src + place + old, in.length - place - old);
        return n + (unsigned)(in.length - place - old);
    }
    memcpy(out, src, in.length);
    if (rip) {
        const int64_t target = (int64_t)(uintptr_t)(src + in.length) + in.raw.disp.value;
        const int64_t disp = target - (int64_t)(uintptr_t)(out + in.length);
        if (disp < INT32_MIN || disp > INT32_MAX) return 0;
        const int32_t d = (int32_t)disp;
        memcpy(out + in.raw.disp.offset, &d, 4);
    }
    return in.length;
}
static int jump_fits(const unsigned char *from_end, const unsigned char *to) {
    const int64_t delta = (int64_t)(uintptr_t)to - (int64_t)(uintptr_t)from_end;
    return delta >= INT32_MIN && delta <= INT32_MAX;
}
/* Moves ops[k..j) into a stub and writes the jump to it. 0 if the stub cannot be built. Moved
 * branches run with rsp as it was (their targets see the normal stack), the other instructions
 * between lea rsp,[rsp-128] and lea rsp,[rsp+128]; a stub that does not end in a jmp goes back
 * to the instruction after the group. */
static int emit_group(const RzFunction *f, RzOp *ops, size_t k, size_t j) {
    static const unsigned char down[] = {0x48, 0x8d, 0x64, 0x24, 0x80};                 /* lea rsp,[rsp-128] */
    static const unsigned char up[] = {0x48, 0x8d, 0xa4, 0x24, 0x80, 0x00, 0x00, 0x00}; /* lea rsp,[rsp+128] */
    const uint64_t site = ops[k].at, resume = ops[j - 1].at + ops[j - 1].length;
    size_t worst = 5;
    for (size_t m = k; m < j; ++m) worst += ops[m].length + 4u + sizeof(down) + sizeof(up) + 6u + ISA_INSERTQ_REWRITE_MAX;
    if (worst > RZ_CHUNK) return 0;
    if (!rz_chunks || rz_chunk_used + worst > RZ_CHUNK) {
        unsigned char *chunk = rz_no_space || rz_chunks == RZ_MAX_CHUNKS ? NULL : allocate_near(RZ_CHUNK);
        if (!chunk) { rz_no_space = 1; return 0; }
        rz_chunk[rz_chunks++] = chunk;
        rz_chunk_used = 0;
    }
    unsigned char *const base = rz_chunk[rz_chunks - 1];
    unsigned char *stub = base + rz_chunk_used, *p = stub;
    if (!jump_fits(rz_image + site + 5, stub)) return 0;
    int low = 0;
    for (size_t m = k; m < j; ++m) {
        if (ops[m].branch) {
            if (low) { memcpy(p, up, sizeof(up)); p += sizeof(up); low = 0; }
            const unsigned size = ops[m].branch == 1 ? 6u : 5u;
            if (!jump_fits(p + size, rz_image + ops[m].to)) return 0;
            const int32_t rel = (int32_t)((int64_t)(uintptr_t)(rz_image + ops[m].to) - (int64_t)(uintptr_t)(p + size));
            if (ops[m].branch == 1) { *p++ = 0x0f; *p++ = (unsigned char)(0x80 | ops[m].cc); } /* jcc rel32 */
            else *p++ = 0xe9;                                                                  /* jmp rel32 */
            memcpy(p, &rel, 4);
            p += 4;
            continue;
        }
        if (!low) { memcpy(p, down, sizeof(down)); p += sizeof(down); low = 1; }
        const unsigned n = ops[m].rewrite ? (unsigned)isa_insertq_rewrite(rz_image + ops[m].at, p)
                                          : relocate(ops[m].at, f->end, p);
        if (!n) return 0;
        p += n;
    }
    if (low) { memcpy(p, up, sizeof(up)); p += sizeof(up); }
    if (ops[j - 1].branch != 2) {
        if (!jump_fits(p + 5, rz_image + resume)) return 0;
        const int32_t back = (int32_t)((int64_t)(uintptr_t)(rz_image + resume) - (int64_t)(uintptr_t)(p + 5));
        *p++ = 0xe9; memcpy(p, &back, 4); p += 4;
    }
    const int32_t there = (int32_t)((int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(rz_image + site + 5));
    rz_image[site] = 0xe9;
    memcpy(rz_image + site + 1, &there, 4);
    /* The rest of the replaced bytes: int3 (nothing branches there; anything that did would stop
     * with a report instead of skipping the moved instructions). */
    memset(rz_image + site + 5, 0xcc, (size_t)(resume - site - 5));
    if (rz_stub_count == rz_stub_cap) {
        const size_t cap = rz_stub_cap ? rz_stub_cap * 2 : 4096;
        RzStub *grown = realloc(rz_stubs, cap * sizeof(*grown));
        if (grown) { rz_stubs = grown; rz_stub_cap = cap; }
    }
    if (rz_stub_count < rz_stub_cap) rz_stubs[rz_stub_count++] = (RzStub){(uintptr_t)stub, (uint32_t)site};
    const size_t used = (size_t)(p - base + 15) & ~(size_t)15;
    rz_stub_bytes += used - rz_chunk_used;
    rz_chunk_used = used;
    for (size_t m = k; m < j; ++m) {
        ops[m].moved = 1;
        rz_rewritten += ops[m].rewrite;
    }
    return 1;
}
static void note_skipped(uint64_t at) {
    if (rz_skipped_count == rz_skipped_cap) {
        const size_t cap = rz_skipped_cap ? rz_skipped_cap * 2 : 256;
        uint32_t *grown = realloc(rz_skipped, cap * sizeof(*grown));
        if (!grown) return;
        rz_skipped = grown;
        rz_skipped_cap = cap;
    }
    rz_skipped[rz_skipped_count++] = (uint32_t)at;
}
/* The instructions of a function to protect; NULL when one does not decode. Reads only, from any thread. */
static RzOp *decode_function(const RzFunction *f, size_t *count) {
    size_t cap = (size_t)(f->end - f->begin), n = 0;
    RzOp *ops = calloc(cap ? cap : 1, sizeof(*ops));
    if (!ops) return NULL;
    for (uint64_t at = f->begin; at < f->end && n < cap;) {
        ZydisDecodedInstruction in;
        ZydisDecodedOperand dec[ZYDIS_MAX_OPERAND_COUNT];
        if (!decode(at, f->end, &in, dec)) { free(ops); return NULL; }
        ops[n].at = at;
        ops[n].length = in.length;
        ops[n].target = (uint8_t)bit_get(rz_targets, at);
        classify(&in, dec, &ops[n]);
        uint64_t to;
        if ((in.meta.category == ZYDIS_CATEGORY_COND_BR || in.meta.category == ZYDIS_CATEGORY_UNCOND_BR) &&
            branch_target(&in, dec, at, &to) && to != UINT64_MAX) {
            if ((in.opcode_map == ZYDIS_OPCODE_MAP_DEFAULT && in.opcode >= 0x70 && in.opcode <= 0x7f) ||
                (in.opcode_map == ZYDIS_OPCODE_MAP_0F && in.opcode >= 0x80 && in.opcode <= 0x8f)) {
                ops[n].branch = 1;
                ops[n].cc = (uint8_t)(in.opcode & 15);
            } else if (in.opcode_map == ZYDIS_OPCODE_MAP_DEFAULT && (in.opcode == 0xeb || in.opcode == 0xe9)) {
                ops[n].branch = 2;
            }
            ops[n].to = to;
        }
        ++n;
        at += in.length;
    }
    RzOp *fitted = realloc(ops, (n ? n : 1) * sizeof(*ops));
    *count = n;
    return fitted ? fitted : ops;
}
static int inner_target(const RzOp *op) {
    for (uint64_t at = op->at + 1; at < op->at + op->length; ++at)
        if (bit_get(rz_targets, at)) return 1;
    return 0;
}
/* Pass 2 for one red-zone function: groups of instructions around each faulting access, each at
 * least 5 bytes, no branch target inside (its first instruction may be one), moved to stubs. A patched function or one
 * with an unresolved indirect jump keeps its code, but each INSERTQ is replaced on its own: no other instruction moves,
 * so unknown branch targets cannot land in what was moved. */
static void protect_function(const RzFunction *f, RzOp *ops, size_t n, int list, uint64_t *moved, uint64_t *skipped,
                             uint64_t *groups) {
    uint64_t here_moved = 0, here_skipped = 0, here_groups = 0;
    size_t next_free = 0; /* instructions before it are already in a stub */
    if (!f->hooked && !f->indirect)
        for (size_t i = 0; i < n; ++i) {
            if (i < next_free || !(ops[i].rewrite || (f->red && ops[i].fault)) || !ops[i].move) continue;
            /* The access first, then up to four instructions before it if the ones after it run
             * out. Direct jcc/jmp may be part of a group; nothing follows a jmp in one. */
            for (size_t back = 0; back <= 4 && back <= i && i - back >= next_free; ++back) {
                const size_t k = i - back;
                if (back && ((!ops[k].move && !ops[k].branch) || ops[k].branch == 2 || ops[k + 1].target)) break;
                unsigned length = 0;
                for (size_t m = k; m <= i; ++m) length += ops[m].length;
                size_t j = i + 1;
                int ok = 1;
                while (length < 5) {
                    if (j >= n || ops[j].target || (!ops[j].move && !ops[j].branch) || ops[j - 1].branch == 2) { ok = 0; break; }
                    length += ops[j].length;
                    ++j;
                }
                if (ok && emit_group(f, ops, k, j)) {
                    ++here_groups;
                    next_free = j;
                    break;
                }
            }
        }
    else
        for (size_t i = 0; i < n; ++i)
            if (ops[i].rewrite && ops[i].move && ops[i].length >= 5 && !inner_target(&ops[i]) && emit_group(f, ops, i, i + 1))
                ++here_groups;
    for (size_t i = 0; i < n; ++i) {
        if (!f->red || !ops[i].fault) continue;
        if (ops[i].moved) { ++here_moved; continue; }
        ++here_skipped;
        note_skipped(ops[i].at);
        if (list && !f->hooked && !f->indirect) printf("Red zone:   access left in place at %#" PRIx64 "\n", ops[i].at);
    }
    if (list)
        printf("Red zone: function %#" PRIx64 " (+%#" PRIx64 ")%s: %" PRIu64 " accesses moved in %" PRIu64 " stubs, %" PRIu64 " left\n",
               f->begin, f->end - f->begin, f->hooked ? " patched, left as it is" : f->indirect ? " indirect jump, left as it is" : "",
               here_moved, here_groups, here_skipped);
    *moved += here_moved;
    *skipped += here_skipped;
    *groups += here_groups;
}
static int resolve_jump_tables(const RzFunction *f, RzOp *ops, size_t n);
typedef struct { RzFunction f; RzOp *ops; size_t count; } RzPlan;
static void decode_task(void *context, size_t task) {
    RzPlan *plan = (RzPlan *)context + task;
    plan->ops = decode_function(&plan->f, &plan->count);
    if (plan->ops && plan->f.red && plan->f.indirect && !plan->f.hooked &&
        resolve_jump_tables(&plan->f, plan->ops, plan->count)) {
        plan->f.indirect = 0;
        plan->f.tables = 1;
    }
}
/* Stub space within relative-jump range of the image: free regions within 1.5 GiB of it. */
static unsigned char *allocate_near(size_t bytes) {
    const uintptr_t base = (uintptr_t)rz_image;
    const uintptr_t lo = base > UINT64_C(0x60000000) ? base - UINT64_C(0x60000000) : 0x10000;
    const uintptr_t hi = base + (uintptr_t)rz_size + UINT64_C(0x60000000);
    MEMORY_BASIC_INFORMATION info;
    for (uintptr_t address = lo; address < hi && VirtualQuery((void *)address, &info, sizeof(info));
         address = (uintptr_t)info.BaseAddress + info.RegionSize) {
        if (info.State != MEM_FREE) continue;
        const uintptr_t start = ((uintptr_t)info.BaseAddress + 0xffff) & ~(uintptr_t)0xffff;
        if (start + bytes > (uintptr_t)info.BaseAddress + info.RegionSize) continue;
        void *p = VirtualAlloc((void *)start, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p) return p;
    }
    return NULL;
}
static int compare_stubs(const void *a, const void *b) {
    const RzStub *x = a, *y = b;
    return x->stub < y->stub ? -1 : x->stub > y->stub;
}
static int in_stubs(uintptr_t rip) {
    for (size_t i = 0; i < rz_chunks; ++i)
        if (rip - (uintptr_t)rz_chunk[i] < RZ_CHUNK) return 1;
    return 0;
}
int runtime_redzone_contains(uintptr_t address) { return in_stubs(address); }
static int compare_u32(const void *a, const void *b) {
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static char rz_cache_directory[4200];
static RzaRange *rz_volatile;
static size_t rz_volatile_count, rz_volatile_cap;
static uint64_t rz_own_begin, rz_own_end;

void runtime_redzone_allow_branches(uint64_t begin, uint64_t end) {
    rz_own_begin = begin;
    rz_own_end = end;
}

void runtime_redzone_set_cache(const char *directory) {
    snprintf(rz_cache_directory, sizeof(rz_cache_directory), "%s", directory ? directory : "");
}
void runtime_redzone_add_volatile(uint64_t offset, uint64_t length) {
    if (!length || offset > UINT32_MAX || length > UINT32_MAX - offset) return;
    if (rz_volatile_count == rz_volatile_cap) {
        const size_t cap = rz_volatile_cap ? rz_volatile_cap * 2 : 1024;
        RzaRange *grown = realloc(rz_volatile, cap * sizeof(*grown));
        if (!grown) { rz_cache_directory[0] = 0; return; }
        rz_volatile = grown;
        rz_volatile_cap = cap;
    }
    rz_volatile[rz_volatile_count++] = (RzaRange){(uint32_t)offset, (uint32_t)length};
}
static int compare_ranges(const void *a, const void *b) {
    const RzaRange *x = a, *y = b;
    if (x->offset != y->offset) return x->offset < y->offset ? -1 : 1;
    return x->length < y->length ? -1 : x->length > y->length;
}
/* Sorted, overlaps merged; adjacent ranges stay apart, each having to fit one instruction field. */
static void normalize_volatile(void) {
    if (!rz_volatile_count) return;
    qsort(rz_volatile, rz_volatile_count, sizeof(*rz_volatile), compare_ranges);
    size_t n = 0;
    for (size_t i = 0; i < rz_volatile_count; ++i) {
        RzaRange *last = n ? &rz_volatile[n - 1] : NULL;
        const uint64_t end = (uint64_t)rz_volatile[i].offset + rz_volatile[i].length;
        if (last && rz_volatile[i].offset < (uint64_t)last->offset + last->length) {
            if (end > (uint64_t)last->offset + last->length) last->length = (uint32_t)(end - last->offset);
        } else {
            rz_volatile[n++] = rz_volatile[i];
        }
    }
    rz_volatile_count = n;
}

/* The analysis' functions while an install decodes them; reach[i]: the furthest end among functions 0..i. */
static const RzaFunction *rz_functions;
static uint32_t *rz_reach;
static size_t rz_function_count;

static int overlaps_code_or_values(uint64_t begin, uint64_t end) {
    if (!rz_reach) return 1;
    size_t lo = 0, hi = rz_function_count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (rz_functions[mid].begin < end) lo = mid + 1; else hi = mid;
    }
    if (lo && rz_reach[lo - 1] > begin) return 1;
    lo = 0, hi = rz_volatile_count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if ((uint64_t)rz_volatile[mid].offset + rz_volatile[mid].length <= begin) lo = mid + 1; else hi = mid;
    }
    return lo < rz_volatile_count && rz_volatile[lo].offset < end;
}

typedef struct { ZydisDecodedInstruction in; ZydisDecodedOperand op[ZYDIS_MAX_OPERAND_COUNT]; } RzInsn;

static ZydisRegister full_register(ZydisRegister r) {
    return r == ZYDIS_REGISTER_NONE ? r : ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, r);
}
static int writes_register(const RzInsn *x, ZydisRegister r) {
    if (x->in.meta.category == ZYDIS_CATEGORY_CALL || x->in.meta.category == ZYDIS_CATEGORY_SYSCALL)
        switch (r) {
        case ZYDIS_REGISTER_RAX: case ZYDIS_REGISTER_RCX: case ZYDIS_REGISTER_RDX: case ZYDIS_REGISTER_RSI:
        case ZYDIS_REGISTER_RDI: case ZYDIS_REGISTER_R8: case ZYDIS_REGISTER_R9: case ZYDIS_REGISTER_R10:
        case ZYDIS_REGISTER_R11:
            return 1;
        default:
            break;
        }
    for (unsigned k = 0; k < x->in.operand_count; ++k)
        if (x->op[k].type == ZYDIS_OPERAND_TYPE_REGISTER && (x->op[k].actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) &&
            full_register(x->op[k].reg.value) == r)
            return 1;
    return 0;
}
static int terminator(const ZydisDecodedInstruction *in) {
    return in->meta.category == ZYDIS_CATEGORY_UNCOND_BR || in->meta.category == ZYDIS_CATEGORY_RET ||
           in->meta.category == ZYDIS_CATEGORY_INTERRUPT || in->meta.category == ZYDIS_CATEGORY_SYSRET ||
           in->mnemonic == ZYDIS_MNEMONIC_UD2;
}
static int decode_op(const RzFunction *f, const RzOp *ops, size_t i, RzInsn *x) { return decode(ops[i].at, f->end, &x->in, x->op); }
static size_t op_index(const RzOp *ops, size_t n, uint64_t at) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (ops[mid].at < at) lo = mid + 1; else hi = mid;
    }
    return lo < n && ops[lo].at == at ? lo : n;
}
/* A pop of a callee-saved register on the way out: only pops until a ret or a tail jump out of the function. */
static int epilogue_pop(const RzFunction *f, const RzOp *ops, size_t n, size_t i) {
    for (size_t k = i + 1; k < n && k <= i + 16; ++k) {
        RzInsn x;
        if (!decode_op(f, ops, k, &x)) return 0;
        if (x.in.meta.category == ZYDIS_CATEGORY_RET) return 1;
        if (x.in.mnemonic == ZYDIS_MNEMONIC_POP) continue;
        uint64_t to;
        return x.in.meta.category == ZYDIS_CATEGORY_UNCOND_BR && branch_target(&x.in, x.op, ops[k].at, &to) &&
               (to < f->begin || to >= f->end);
    }
    return 0;
}
static int lea_table(const RzInsn *x, uint64_t at, ZydisRegister base, uint64_t *table) {
    ZyanU64 address;
    if (x->in.mnemonic != ZYDIS_MNEMONIC_LEA || x->op[0].reg.value != base || x->op[1].mem.base != ZYDIS_REGISTER_RIP ||
        x->op[1].mem.index != ZYDIS_REGISTER_NONE ||
        ZYAN_FAILED(ZydisCalcAbsoluteAddress(&x->in, &x->op[1], (ZyanU64)(uintptr_t)(rz_image + at), &address)))
        return 0;
    *table = (uint64_t)address - (uint64_t)(uintptr_t)rz_image;
    return 1;
}
/* The table register's one value: every write of it in the function is lea reg,[rip+table] or an epilogue pop. */
static int table_address(const RzFunction *f, const RzOp *ops, size_t n, ZydisRegister base, uint64_t *table) {
    int found = 0;
    for (size_t i = 0; i < n; ++i) {
        RzInsn x;
        uint64_t here;
        if (!decode_op(f, ops, i, &x)) return 0;
        if (!writes_register(&x, base)) continue;
        if (lea_table(&x, ops[i].at, base, &here)) {
            if (found && here != *table) return 0;
            *table = here;
            found = 1;
        } else if (x.in.mnemonic != ZYDIS_MNEMONIC_POP || !epilogue_pop(f, ops, n, i)) {
            return 0;
        }
    }
    return found;
}
/* shadPS4's ResolveBoundedJumpTable (src/core/cpu_patches.cpp) for the jmp at ops[j]:
 *     cmp I, n; ja/jae; ...; movsxd R, dword [B + I*4]; ...; add R, B; ...; jmp R
 * Marks each entry's target in `mark` and returns where the bounded path starts (no other path may enter it), or 0. */
static size_t jump_table(const RzFunction *f, const RzOp *ops, size_t n, size_t j, const RzInsn *jump, uint8_t *mark) {
    enum { BETWEEN = 4, SEARCH = 64, MAX_ENTRIES = 4096 };
    if (jump->op[0].type != ZYDIS_OPERAND_TYPE_REGISTER || jump->op[0].reg.value != full_register(jump->op[0].reg.value))
        return 0;
    const ZydisRegister r = jump->op[0].reg.value;
    RzInsn x;
    size_t add = 0;
    for (size_t k = j; k-- > 0 && j - k <= BETWEEN + 1;) {
        if (!decode_op(f, ops, k, &x)) return 0;
        if (x.in.mnemonic == ZYDIS_MNEMONIC_ADD && x.op[0].type == ZYDIS_OPERAND_TYPE_REGISTER && x.op[0].reg.value == r &&
            x.op[1].type == ZYDIS_OPERAND_TYPE_REGISTER) {
            add = k;
            break;
        }
        if (writes_register(&x, r) || terminator(&x.in)) return 0;
    }
    if (!add) return 0;
    const ZydisRegister base = x.op[1].reg.value;
    if (base == r || base != full_register(base) || base == ZYDIS_REGISTER_RSP) return 0;
    size_t load = 0;
    ZydisRegister index = ZYDIS_REGISTER_NONE;
    for (size_t k = add; k-- > 0 && add - k <= BETWEEN + 1;) {
        if (!decode_op(f, ops, k, &x)) return 0;
        if (x.in.mnemonic == ZYDIS_MNEMONIC_MOVSXD && x.op[0].type == ZYDIS_OPERAND_TYPE_REGISTER && x.op[0].reg.value == r &&
            x.op[1].type == ZYDIS_OPERAND_TYPE_MEMORY && x.op[1].mem.base == base && x.op[1].mem.index != ZYDIS_REGISTER_NONE &&
            x.op[1].mem.scale == 4 && x.op[1].mem.disp.value == 0 && x.op[1].mem.segment != ZYDIS_REGISTER_FS &&
            x.op[1].mem.segment != ZYDIS_REGISTER_GS) {
            load = k;
            index = full_register(x.op[1].mem.index);
            break;
        }
        if (writes_register(&x, r) || writes_register(&x, base) || terminator(&x.in)) return 0;
    }
    if (!load) return 0;
    uint64_t entries = 0;
    size_t guarded = 0;
    for (size_t k = load; k-- > 0 && load - k <= SEARCH;) {
        if (!decode_op(f, ops, k, &x)) return 0;
        if (x.in.mnemonic == ZYDIS_MNEMONIC_CMP && x.op[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
            full_register(x.op[0].reg.value) == index && x.op[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
            const int64_t bound = x.op[1].imm.is_signed ? x.op[1].imm.value.s : (int64_t)x.op[1].imm.value.u;
            if (bound < 0 || k + 1 >= load || !decode_op(f, ops, k + 1, &x)) return 0;
            if (x.in.mnemonic == ZYDIS_MNEMONIC_JNBE) entries = (uint64_t)bound + 1;
            else if (x.in.mnemonic == ZYDIS_MNEMONIC_JNB) entries = (uint64_t)bound;
            else return 0;
            guarded = k + 2;
            break;
        }
        if (writes_register(&x, index)) return 0;
    }
    if (!entries || entries > MAX_ENTRIES) return 0;
    /* The table: set by a lea that only straight-line code separates from the load, else the register's one value. */
    uint64_t table = 0;
    size_t start = guarded, def = n;
    for (size_t k = load; k-- > 0 && load - k <= SEARCH;) {
        if (!decode_op(f, ops, k, &x)) return 0;
        if (writes_register(&x, base)) { def = k; break; }
    }
    int local = def < n && lea_table(&x, ops[def].at, base, &table);
    if (local) {
        const size_t from = def + 1 < guarded ? def + 1 : guarded;
        for (size_t k = from; k <= j && local; ++k) local = !ops[k].target;
        if (local) start = from;
    }
    if (!local && !table_address(f, ops, n, base, &table)) return 0;
    for (size_t k = start; k <= j; ++k)
        if (ops[k].target) return 0;
    if (table > rz_size || entries * 4 > rz_size - table || overlaps_code_or_values(table, table + entries * 4)) return 0;
    for (uint64_t e = 0; e < entries; ++e) {
        int32_t relative;
        memcpy(&relative, rz_image + table + 4 * e, 4);
        const uint64_t to = table + (uint64_t)(int64_t)relative;
        const size_t at = to >= f->begin && to < f->end ? op_index(ops, n, to) : n;
        if (at == n) return 0;
        mark[at] = 1;
    }
    return start;
}
/* 1 when every indirect jump of the function is a jump table: their entries become branch targets. Reads only. */
static int resolve_jump_tables(const RzFunction *f, RzOp *ops, size_t n) {
    uint8_t *mark = calloc(n ? n : 1, 1);
    size_t *paths = calloc(2 * (n ? n : 1), sizeof(*paths)), path_count = 0;
    int ok = mark && paths, any = 0;
    for (size_t j = 0; ok && j < n; ++j) {
        RzInsn x;
        uint64_t to;
        if (!decode_op(f, ops, j, &x)) { ok = 0; break; }
        if (x.in.meta.category != ZYDIS_CATEGORY_UNCOND_BR || branch_target(&x.in, x.op, ops[j].at, &to) ||
            (x.op[0].type == ZYDIS_OPERAND_TYPE_MEMORY && x.op[0].mem.base == ZYDIS_REGISTER_RIP &&
             x.op[0].mem.index == ZYDIS_REGISTER_NONE))
            continue;
        const size_t guarded = jump_table(f, ops, n, j, &x, mark);
        if (!guarded) { ok = 0; break; }
        paths[2 * path_count] = guarded;
        paths[2 * path_count++ + 1] = j;
        any = 1;
    }
    for (size_t p = 0; ok && p < path_count; ++p)
        for (size_t k = paths[2 * p]; k <= paths[2 * p + 1]; ++k)
            if (mark[k]) ok = 0;
    for (size_t k = 0; ok && any && k < n; ++k)
        if (mark[k]) ops[k].target = 1;
    free(mark);
    free(paths);
    return ok && any;
}

static unsigned worker_count(uint64_t bytes) {
    const char *forced = getenv("SOS_RED_ZONE_WORKERS");
    const int n = forced ? atoi(forced) : 0;
    return n > 0 && n <= 64 ? (unsigned)n : rza_workers(bytes);
}
static double elapsed_ms(LARGE_INTEGER from) {
    LARGE_INTEGER now, hz;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&hz);
    return (double)(now.QuadPart - from.QuadPart) * 1000.0 / (double)hz.QuadPart;
}

static uint32_t *rz_starts;
static unsigned char *rz_start_red;
static size_t rz_start_count;
static void keep_function_starts(const RzaImage *analysis) {
    free(rz_starts);
    free(rz_start_red);
    rz_start_count = 0;
    rz_starts = malloc((analysis->count ? analysis->count : 1) * sizeof(*rz_starts));
    rz_start_red = malloc(analysis->count ? analysis->count : 1);
    for (size_t i = 0; rz_starts && rz_start_red && i < analysis->count; ++i) {
        rz_start_red[rz_start_count] = (analysis->functions[i].flags & RZA_RED) != 0;
        rz_starts[rz_start_count++] = analysis->functions[i].begin;
    }
}
static size_t functions_up_to(uint64_t offset) {
    size_t lo = 0, hi = rz_start_count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (rz_starts[mid] <= offset) lo = mid + 1; else hi = mid;
    }
    return lo;
}
int runtime_redzone_function(uint64_t offset, uint64_t *begin) {
    const size_t n = functions_up_to(offset);
    if (!n) return 0;
    *begin = rz_starts[n - 1];
    return 1;
}
/* Windows writes the frame of an interruption (a user APC) directly below rsp too, at any instruction. */
int runtime_redzone_in_use(uintptr_t rip) {
    if (in_stubs(rip)) return 1;
    if (!rz_image || rip - (uintptr_t)rz_image >= rz_size) return 0;
    const size_t n = functions_up_to(rip - (uintptr_t)rz_image);
    return n && rz_start_red[n - 1];
}

uint64_t runtime_redzone_install(unsigned char *image, uint64_t size, const uint64_t *segs, uint64_t nseg) {
    const char *env = getenv("SOS_RED_ZONE");
    const char *scribble = getenv("SOS_RED_ZONE_SCRIBBLE");
    rz_image = image;
    rz_size = size;
    const IsaHostFeatures host = isa_host_features();
    rz_isa_needed = isa_emulation_needed(host);
    rz_rewrite_insertq = (rz_isa_needed & ISA_EMULATE_SSE4A) && (host.leaf1_ecx & bit_AVX);
    rz_scribble = scribble && scribble[0] == '1';
    if (rz_scribble) puts("Red zone: test mode, the 128 bytes below rsp are overwritten after each handled fault");
    rz_ready = 1;
    /* Off: nothing changes; the test mode still lists the red-zone functions (for its counts). */
    rz_protecting = !(env && env[0] == '0');
    if (!rz_protecting && !rz_scribble) { puts("Red zone: protection off (SOS_RED_ZONE=0)"); return 0; }
    const int list = env && !strcmp(env, "list");
    LARGE_INTEGER t0;
    QueryPerformanceCounter(&t0);
    if (ZYAN_FAILED(ZydisDecoderInit(&rz_decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64))) {
        puts("Red zone: protection unavailable (decoder)");
        return 0;
    }
    /* The functions: every .eh_frame_hdr table in the image (the eboot's and the linked modules'). */
    RzaImage analysis;
    if (!rza_enumerate(image, size, segs, nseg, &analysis)) {
        puts("Red zone: protection unavailable (no .eh_frame_hdr function table found, or no memory)");
        return 0;
    }
    analysis.own_begin = rz_own_begin;
    analysis.own_end = rz_own_end;
    uint64_t code_bytes = 0;
    for (size_t i = 0; i < analysis.count; ++i) code_bytes += analysis.functions[i].end - analysis.functions[i].begin;
    const unsigned workers = worker_count(code_bytes);
    normalize_volatile();
    const int cached = rz_cache_directory[0] != 0;
    const RzcKey key = cached ? rzc_fingerprint(image, &analysis, rz_volatile, rz_volatile_count, workers) : (RzcKey){0, 0};
    const char *cache = "analysis cache off";
    if (cached && (key.lo || key.hi) && rzc_load(rz_cache_directory, key, &analysis)) {
        cache = "analysis cache hit";
    } else {
        const int stable = rza_scan(image, size, &analysis, workers, rz_volatile, rz_volatile_count);
        if (stable < 0) {
            rza_free(&analysis);
            puts("Red zone: protection unavailable (decoder or memory)");
            return 0;
        }
        if (cached)
            cache = !stable ? "analysis cache unavailable (a run-dependent value changes the analysis)"
                  : (key.lo || key.hi) && rzc_save(rz_cache_directory, key, &analysis) ? "analysis cache miss, saved"
                  : "analysis cache miss, not saved";
    }
    const double analysis_ms = elapsed_ms(t0);
    rz_targets = analysis.targets;
    rz_code_end = analysis.code_end;
    const size_t count = analysis.count;
    uint64_t red = 0, hooked = 0, bad = 0, indirect = 0;
    for (size_t i = 0; i < count; ++i) {
        const uint32_t flags = analysis.functions[i].flags;
        if (!(flags & RZA_RED)) continue;
        ++red;
        if (flags & RZA_BAD) ++bad;
        else if (flags & RZA_HOOKED) ++hooked;
        else if (flags & RZA_INDIRECT) ++indirect;
    }
    if (rz_scribble && red) {
        rz_red = calloc((size_t)red, sizeof(*rz_red));
        rz_red_seen = calloc((size_t)red, sizeof(*rz_red_seen));
        for (size_t i = 0; rz_red && rz_red_seen && i < count; ++i)
            if (analysis.functions[i].flags & RZA_RED)
                rz_red[rz_red_count++] = (RzRange){analysis.functions[i].begin, analysis.functions[i].end};
    }
    if (!rz_protecting) {
        printf("Red zone: protection off (SOS_RED_ZONE=0); %" PRIu64 " of %zu functions keep data below rsp\n", red, count);
        rz_targets = NULL;
        rza_free(&analysis);
        return 0;
    }
    /* Decoded in parallel, rewritten in image order by this thread alone. */
    size_t planned = 0;
    for (size_t i = 0; i < count; ++i) planned += (analysis.functions[i].flags & (RZA_RED | RZA_INSERTQ)) != 0;
    RzPlan *plans = calloc(planned ? planned : 1, sizeof(*plans));
    if (!plans) puts("Red zone: protection unavailable (memory)");
    planned = 0;
    for (size_t i = 0; plans && i < count; ++i) {
        const uint32_t flags = analysis.functions[i].flags;
        const RzFunction f = {analysis.functions[i].begin, analysis.functions[i].end, (flags & RZA_RED) != 0,
                              (flags & RZA_HOOKED) != 0, (flags & RZA_BAD) != 0, (flags & RZA_INDIRECT) != 0,
                              rz_rewrite_insertq && (flags & RZA_INSERTQ), 0};
        if (!f.red && !f.rewrite) continue;
        if (f.bad) {
            if (list) printf("Red zone: function %#" PRIx64 " (+%#" PRIx64 ") undecodable, left as it is\n", f.begin, f.end - f.begin);
            continue;
        }
        plans[planned++].f = f;
    }
    rz_functions = analysis.functions;
    rz_function_count = count;
    rz_reach = malloc((count ? count : 1) * sizeof(*rz_reach));
    for (size_t i = 0; rz_reach && i < count; ++i)
        rz_reach[i] = i && rz_reach[i - 1] > analysis.functions[i].end ? rz_reach[i - 1] : analysis.functions[i].end;
    rza_parallel(workers, planned, decode_task, plans);
    free(rz_reach);
    rz_reach = NULL;
    rz_functions = NULL;
    uint64_t moved = 0, skipped = 0, groups = 0, protected_functions = 0, resolved = 0;
    for (size_t i = 0; i < planned; ++i) {
        if (!plans[i].ops) continue;
        const uint64_t before = groups;
        protect_function(&plans[i].f, plans[i].ops, plans[i].count, list, &moved, &skipped, &groups);
        if (groups != before) ++protected_functions;
        resolved += plans[i].f.tables;
        free(plans[i].ops);
    }
    free(plans);
    for (size_t i = 0; i < rz_chunks; ++i) {
        DWORD old;
        VirtualProtect(rz_chunk[i], RZ_CHUNK, PAGE_EXECUTE_READ, &old);
        FlushInstructionCache(GetCurrentProcess(), rz_chunk[i], RZ_CHUNK);
    }
    if (rz_no_space) puts("Red zone: stub space within jump range of the image ran out (the rest stays in place)");
    if (rz_skipped_count) {
        qsort(rz_skipped, rz_skipped_count, sizeof(*rz_skipped), compare_u32);
        rz_warned = calloc(rz_skipped_count, sizeof(*rz_warned));
    }
    if (rz_stub_count) {
        qsort(rz_stubs, rz_stub_count, sizeof(*rz_stubs), compare_stubs);
        rz_stub_seen = calloc(rz_stub_count, sizeof(*rz_stub_seen));
    }
    rz_targets = NULL;
    keep_function_starts(&analysis);
    const unsigned tables = analysis.tables;
    rza_free(&analysis);
    printf("Red zone: %u tables, %zu functions scanned, %" PRIu64 " keep data below rsp, %" PRIu64 " protected, %" PRIu64
           " with jump tables resolved (left alone: %" PRIu64 " patched, %" PRIu64 " with an indirect jump, %" PRIu64
           " undecodable); %" PRIu64 " accesses moved in %" PRIu64 " stubs (%zu KiB in %zu blocks), %" PRIu64
           " left in place, %" PRIu64 " SSE4a instructions rewritten; %s, %u workers, %.0f ms analysis; %.0f ms\n",
           tables, count, red, protected_functions, resolved, hooked, indirect - resolved, bad, moved, groups,
           rz_stub_bytes / 1024, rz_chunks, skipped, rz_rewritten, cache, workers, analysis_ms, elapsed_ms(t0));
    return moved;
}

/* The stub holding rip: 1 and the guest offset of the access it replaces in *site. */
int runtime_redzone_site(uintptr_t rip, uint64_t *site) {
    if (!rz_stub_count || !in_stubs(rip)) return 0;
    size_t lo = 0, hi = rz_stub_count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (rz_stubs[mid].stub <= rip) lo = mid + 1; else hi = mid;
    }
    if (!lo) return 0;
    if (site) *site = rz_stubs[lo - 1].site;
    return 1;
}

void runtime_redzone_after_fault(void *context) {
    if (!rz_ready) return;
    CONTEXT *c = context;
    const uintptr_t rip = (uintptr_t)c->Rip;
    const int guest = rip - (uintptr_t)rz_image < rz_size;
    const int stub = !guest && in_stubs(rip);
    if (guest && rz_warned) {
        const uint64_t offset = rip - (uintptr_t)rz_image;
        size_t lo = 0, hi = rz_skipped_count;
        while (lo < hi) {
            const size_t mid = lo + (hi - lo) / 2;
            if (rz_skipped[mid] < offset) lo = mid + 1; else hi = mid;
        }
        if (lo < rz_skipped_count && rz_skipped[lo] == offset && !InterlockedExchange(&rz_warned[lo], 1)) {
            char line[128];
            snprintf(line, sizeof(line), "Red zone: fault at an access left in place, guest offset %#llx\n",
                     (unsigned long long)offset);
            write_log(line);
        }
    }
    if (rz_scribble && (guest || stub)) {
        unsigned char *below = (unsigned char *)(uintptr_t)(c->Rsp - 128);
        const uintptr_t frame = (uintptr_t)c;
        /* Not over the exception's own context, should it lie there. */
        if (frame + sizeof(*c) <= (uintptr_t)below || frame >= (uintptr_t)below + 128) memset(below, 0xcc, 128);
        /* Counts, and the first fault in each stub / red-zone function (at most 100 lines). */
        const LONG total = InterlockedIncrement(&rz_scribbles);
        char line[192] = "";
        if (stub) {
            InterlockedIncrement(&rz_in_stub);
            size_t lo = 0, hi = rz_stub_count;
            while (lo < hi) {
                const size_t mid = lo + (hi - lo) / 2;
                if (rz_stubs[mid].stub <= rip) lo = mid + 1; else hi = mid;
            }
            if (lo && rz_stub_seen && !InterlockedExchange(&rz_stub_seen[lo - 1], 1) && InterlockedIncrement(&rz_prints) <= 100)
                snprintf(line, sizeof(line), "Red zone test: fault in the stub for guest offset %#x (access moved, red zone kept)\n",
                         (unsigned)rz_stubs[lo - 1].site);
        } else if (rz_red_count) {
            const uint32_t at = (uint32_t)(rip - (uintptr_t)rz_image);
            size_t lo = 0, hi = rz_red_count;
            while (lo < hi) {
                const size_t mid = lo + (hi - lo) / 2;
                if (rz_red[mid].begin <= at) lo = mid + 1; else hi = mid;
            }
            if (lo && at < rz_red[lo - 1].end) {
                InterlockedIncrement(&rz_in_red);
                if (!InterlockedExchange(&rz_red_seen[lo - 1], 1) && InterlockedIncrement(&rz_prints) <= 100)
                    snprintf(line, sizeof(line), "Red zone test: fault inside red-zone function %#x at guest offset %#x (%s)\n",
                             (unsigned)rz_red[lo - 1].begin, (unsigned)at, rz_protecting ? "access not moved" : "protection off");
            }
        }
        write_log(line);
        const LONG64 now = (LONG64)GetTickCount64(), last = rz_last_report;
        if (now - last >= 30000 && InterlockedCompareExchange64(&rz_last_report, now, last) == last) {
            snprintf(line, sizeof(line), "Red zone test: %ld faults scribbled, %ld in red-zone functions, %ld in stubs\n",
                     (long)total, (long)rz_in_red, (long)rz_in_stub);
            write_log(line);
        }
    }
}
#else
/* Linux signal frames skip the 128-byte red zone: nothing to do. */
uint64_t runtime_redzone_install(unsigned char *image, uint64_t size, const uint64_t *segments, uint64_t count) {
    (void)image; (void)size; (void)segments; (void)count;
    return 0;
}
void runtime_redzone_after_fault(void *context) { (void)context; }
int runtime_redzone_site(uintptr_t rip, uint64_t *site) { (void)rip; (void)site; return 0; }
int runtime_redzone_contains(uintptr_t address) { (void)address; return 0; }
int runtime_redzone_function(uint64_t offset, uint64_t *begin) { (void)offset; (void)begin; return 0; }
void runtime_redzone_set_cache(const char *directory) { (void)directory; }
void runtime_redzone_add_volatile(uint64_t offset, uint64_t length) { (void)offset; (void)length; }
void runtime_redzone_allow_branches(uint64_t begin, uint64_t end) { (void)begin; (void)end; }
#endif
