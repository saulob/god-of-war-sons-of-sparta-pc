// SPDX-License-Identifier: GPL-2.0-or-later
// guest_cpu.h on ARM64 hosts: guest code runs on an embedded FEXCore.
// Adapted from uncharted-android's src/guest_cpu_fex.cpp (GPL-2.0-or-later), itself modeled on Bachata S4's
// src/core/fex/fex_guest_engine.cpp (MIT, github.com/zenithblue-oss/shadps4-arm64).
//
// Guest -> host: every host function gets a 16-byte x86 veneer
//     mov r10, rcx ; mov eax, <id> ; syscall ; ret
// FEX leaves the JIT on the syscall (Syscalls::HandleSyscall), the host function runs with the SysV arguments
// moved to AAPCS64 registers (x0..x7 <- rdi rsi rdx rcx r8 r9 [rsp+8] [rsp+16], d0..d7 <- xmm0..7), and its
// x0/x1/d0/d1 become rax/rdx/xmm0/xmm1.
// Host -> guest: ExecuteThread up to a hlt (outermost call on a host thread) or HandleCallback (nested).
#include "guest_block_list.h"
#include "guest_cpu.h"
#include "guest_cpu_stop.h"
#include "guest_host_return.h"
#include "guest_interrupt.h"

#include "Common/Config.h"
#include "Common/HostFeatures.h"
#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/CodeCache.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Core/SignalDelegator.h>
#include <FEXCore/Core/X86Enums.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/Utils/ArchHelpers/Arm64.h>
#include <FEXCore/Utils/SHMStats.h>
#include <FEXCore/Utils/SignalScopeGuards.h>

#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

extern char** environ;

namespace {

using FEXCore::X86State::REG_RAX;
using FEXCore::X86State::REG_RCX;
using FEXCore::X86State::REG_RDX;
using FEXCore::X86State::REG_RSI;
using FEXCore::X86State::REG_RDI;
using FEXCore::X86State::REG_RSP;
using FEXCore::X86State::REG_R8;
using FEXCore::X86State::REG_R9;
using FEXCore::X86State::REG_R10;

constexpr size_t kVeneerSize = 16;
constexpr size_t kVeneerRetOffset = 10; // the ret after `syscall`
constexpr size_t kChunk = 64 * 1024;
constexpr size_t kVeneerSpace = 64ull << 20;
constexpr size_t kTempStack = 1 << 20;
constexpr size_t kCallRetSize = FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE;
constexpr size_t kCallRetGuard = 4096;
constexpr int kCallRetSpRegister = 25; // FEX REG_CALLRET_SP on non-EC ARM64
constexpr uint64_t kEnosys = static_cast<uint64_t>(-ENOSYS);

struct HostFunction {
  const void* fn;
  const char* name;
  uintptr_t veneer;
};

// Every guest call to a host function reads this table, so readers take no lock: an entry is complete before the count
// that covers it, and never moves.
constexpr size_t kFunctionChunk = 1024;
constexpr size_t kFunctionChunks = kVeneerSpace / kVeneerSize / kFunctionChunk;
std::mutex g_functions_mutex; // writers
std::array<std::atomic<HostFunction*>, kFunctionChunks> g_function_chunks {};
std::atomic<uint32_t> g_function_count {0};

const HostFunction* FindFunction(uint32_t id) {
  if (id >= g_function_count.load(std::memory_order_acquire)) return nullptr;
  return &g_function_chunks[id / kFunctionChunk].load(std::memory_order_relaxed)[id % kFunctionChunk];
}
uint8_t* g_veneer_space = nullptr;
size_t g_veneer_space_used = 0;
uint8_t* g_chunk = nullptr;
size_t g_chunk_used = kChunk;

FEXCore::Context::Context* g_context = nullptr;
FEXCore::HostFeatures g_features {};
uintptr_t g_exit_hlt = 0;        // the outermost guest_call returns to this hlt
uintptr_t g_callback_return = 0; // FEX CALLBACKRET: nested calls return here

uintptr_t AllocateVeneer(uint32_t id) {
  if (g_chunk_used + kVeneerSize > kChunk) {
    if (g_veneer_space_used + kChunk > kVeneerSpace) return 0;
    g_chunk = g_veneer_space + g_veneer_space_used;
    g_veneer_space_used += kChunk;
    g_chunk_used = 0;
    if (mprotect(g_chunk, kChunk, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return 0;
  }
  uint8_t* code = g_chunk + g_chunk_used;
  g_chunk_used += kVeneerSize;
  const uint8_t bytes[kVeneerSize] = {0x49, 0x89, 0xca,                                         // mov r10, rcx
                                      0xb8, uint8_t(id), uint8_t(id >> 8), uint8_t(id >> 16), uint8_t(id >> 24), // mov eax, id
                                      0x0f, 0x05,                                               // syscall
                                      0xc3,                                                     // ret
                                      0xcc, 0xcc, 0xcc, 0xcc, 0xcc};
  std::memcpy(code, bytes, sizeof(bytes));
  __builtin___clear_cache(reinterpret_cast<char*>(code), reinterpret_cast<char*>(code + kVeneerSize));
  return reinterpret_cast<uintptr_t>(code);
}

} // namespace

// dcp_call_host(fn, x[8], d[8], out[4], stack[8]): x0..x7 = x[], d0..d7 = d[], out = {x0, x1, d0, d1};
// stack[] = integer arguments past the eighth, which AAPCS64 passes on the stack.
extern "C" void dcp_call_host(const void* fn, const uint64_t* x, const uint64_t* d, uint64_t* out, const uint64_t* stack);
asm(R"(
  .text
  .globl dcp_call_host
  .type dcp_call_host, %function
dcp_call_host:
  stp x29, x30, [sp, #-32]!
  mov x29, sp
  str x19, [sp, #16]
  sub sp, sp, #64
  ldp x9, x10, [x4]
  stp x9, x10, [sp]
  ldp x9, x10, [x4, #16]
  stp x9, x10, [sp, #16]
  ldp x9, x10, [x4, #32]
  stp x9, x10, [sp, #32]
  ldp x9, x10, [x4, #48]
  stp x9, x10, [sp, #48]
  mov x16, x0
  mov x19, x3
  ldp d0, d1, [x2]
  ldp d2, d3, [x2, #16]
  ldp d4, d5, [x2, #32]
  ldp d6, d7, [x2, #48]
  mov x17, x1
  ldp x0, x1, [x17]
  ldp x2, x3, [x17, #16]
  ldp x4, x5, [x17, #32]
  ldp x6, x7, [x17, #48]
  blr x16
  stp x0, x1, [x19]
  stp d0, d1, [x19, #16]
  add sp, sp, #64
  ldr x19, [sp, #16]
  ldp x29, x30, [sp], #32
  ret
  .size dcp_call_host, .-dcp_call_host
)");

namespace {

class GuestSegments {
public:
  void Initialize(FEXCore::Core::CPUState& state) {
    state.segment_arrays[FEXCore::Core::CPUState::SEGMENT_ARRAY_INDEX_GDT] = gdt.data();
    state.segment_arrays[FEXCore::Core::CPUState::SEGMENT_ARRAY_INDEX_LDT] = gdt.data();
    state.cs_idx = FEXCore::Core::CPUState::DEFAULT_USER_CS << 3;
    auto* cs = FEXCore::Core::CPUState::GetSegmentFromIndex(state, state.cs_idx);
    FEXCore::Core::CPUState::SetGDTBase(cs, 0);
    FEXCore::Core::CPUState::SetGDTLimit(cs, 0xF'FFFFU);
    state.cs_cached = FEXCore::Core::CPUState::CalculateGDTBase(*cs);
    cs->L = 1;
    cs->D = 0;
  }

private:
  std::array<FEXCore::Core::CPUState::gdt_segment, 32> gdt {};
};

struct HostThread {
  FEXCore::Core::InternalThreadState* fex = nullptr;
  GuestSegments* segments = nullptr;
  FEXCore::SHMStats::ThreadStats* stats = nullptr;
  uint8_t* callret = nullptr; // usable call-return stack, a guard page on each side
  void* own_stack = nullptr;
  uint64_t gs_base = 0;
  uint8_t* stack_top = nullptr;
  int depth = 0;                                     // guest code running below this host frame
  uint64_t outer_exit_rsp = 0;                       // expected RSP when the outermost call returns to g_exit_hlt
  uint64_t callback_rsp = 0;                         // innermost nested call: where FEX stored its callback return
  FEXCore::Core::CpuStateFrame* hle_frame = nullptr; // inside a host function the guest called
  uint32_t hle_id = 0;
  bool hle_replaced = false;
  uint64_t interrupted_rip = 0; // hle_frame is a thread stopped in translated code there, not a host call
  guest_interrupt::Thread interrupt;
  GuestCpuActivity* activity = nullptr;
  bool left_early = false; // guest_cpu_return_now abandoned the guest frames of this outermost call
  bool has_fault = false;
  GuestFault fault {};
  GuestContext fault_ctx {};
};
thread_local HostThread t_host;
// Every live FEX thread: each keeps private L1/L2 block caches that a code change must clear (FEX ThreadManager).
std::mutex g_threads_mutex;
std::vector<FEXCore::Core::InternalThreadState*> g_threads;
// Under g_threads_mutex: what exited threads translated, and the main thread's live counters.
uint64_t g_ended_blocks = 0, g_ended_ticks = 0, g_ended_main_ticks = 0;
const FEXCore::SHMStats::ThreadStats* g_main_stats = nullptr;
thread_local bool t_is_main_thread = false;
std::atomic<bool> g_halted {false};
std::atomic<uint64_t> g_contexts_created {0}, g_contexts_destroyed {0}, g_callret_unbalanced {0}, g_callret_recentred {0};

// The call-return stack only predicts returns: FEX pops an entry on every guest ret and checks it against the real return
// address. Each host entry pushes the empty entry its final ret pops, as FEX's ExecuteJITCallback does for nested calls,
// so balanced guest code leaves it where it started. The guard pages catch guest code that is not balanced.
uint64_t CallRetHome(const HostThread& t) { return reinterpret_cast<uint64_t>(t.callret) + kCallRetSize / 4; }

uint64_t PushEmptyCallRet(uint64_t callret_sp) {
  const uint64_t top = callret_sp - 16;
  std::memset(reinterpret_cast<void*>(top), 0, 16);
  return top;
}

uint64_t TranslationTicks(const FEXCore::SHMStats::ThreadStats& stats) {
  return __atomic_load_n(&stats.AccumulatedJITTime, __ATOMIC_RELAXED);
}
uint64_t TranslatedBlocks(const FEXCore::SHMStats::ThreadStats& stats) {
  return __atomic_load_n(&stats.AccumulatedJITCount, __ATOMIC_RELAXED);
}
// FEX counts in ticks of the generic timer.
uint64_t TicksToNs(uint64_t ticks) {
  uint64_t frequency = 0;
  __asm volatile("mrs %0, CNTFRQ_EL0" : "=r"(frequency));
  return frequency ? static_cast<uint64_t>(static_cast<double>(ticks) * 1e9 / static_cast<double>(frequency)) : 0;
}

void KeepEndedTranslation(const FEXCore::SHMStats::ThreadStats* stats) {
  g_ended_blocks += TranslatedBlocks(*stats);
  g_ended_ticks += TranslationTicks(*stats);
  if (g_main_stats != stats) return;
  g_ended_main_ticks += TranslationTicks(*stats);
  g_main_stats = nullptr;
}

uint8_t* MapCallRetStack() {
  void* region = mmap(nullptr, kCallRetSize + 2 * kCallRetGuard, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (region == MAP_FAILED) return nullptr;
  uint8_t* stack = static_cast<uint8_t*>(region) + kCallRetGuard;
  if (mprotect(stack, kCallRetSize, PROT_READ | PROT_WRITE) != 0) {
    munmap(region, kCallRetSize + 2 * kCallRetGuard);
    return nullptr;
  }
  return stack;
}

void UnmapCallRetStack(uint8_t* stack) {
  if (stack) munmap(stack - kCallRetGuard, kCallRetSize + 2 * kCallRetGuard);
}

bool InCallRetGuard(const HostThread& t, uintptr_t address) {
  if (!t.callret) return false;
  const auto base = reinterpret_cast<uintptr_t>(t.callret);
  return (address >= base - kCallRetGuard && address < base) ||
         (address >= base + kCallRetSize && address < base + kCallRetSize + kCallRetGuard);
}

// The JIT reaches the stack only through 64-bit LDP/STP with x25 as base; any other access to a guard page is a real fault.
bool IsCallRetAccess(uint32_t instruction) {
  return (instruction & 0xfc000000u) == 0xa8000000u && ((instruction >> 5) & 31u) == kCallRetSpRegister;
}

// Makes the veneer's ret leave the current guest level: a nested callback returns to its host caller through FEX's
// CALLBACKRET, the outermost call reaches the exit stub.
bool LeaveGuestLevel(HostThread& t, FEXCore::Core::CPUState& st, uint64_t retval) {
  uint64_t slot;
  uintptr_t target;
  if (t.depth > 1 && t.callback_rsp) {
    slot = t.callback_rsp;
    target = g_callback_return;
  } else if (t.outer_exit_rsp) {
    slot = t.outer_exit_rsp - 8;
    target = g_exit_hlt;
  } else {
    return false;
  }
  st.gregs[REG_RAX] = retval;
  st.gregs[REG_RSP] = slot;
  std::memcpy(reinterpret_cast<void*>(slot), &target, 8);
  return true;
}

void NoteHostCall(GuestCpuActivity* a, const char* name, uint64_t rsp) {
  if (!a) return;
  __atomic_store_n(&a->name, name, __ATOMIC_RELAXED);
  __atomic_store_n(&a->caller, *reinterpret_cast<const uint64_t*>(rsp), __ATOMIC_RELAXED);
  __atomic_store_n(&a->rsp, rsp, __ATOMIC_RELAXED);
  __atomic_store_n(&a->inside, 1u, __ATOMIC_RELAXED);
  __atomic_store_n(&a->calls, a->calls + 1, __ATOMIC_RELEASE);
}

struct BlockHistory {
  uint64_t code = 0, size = 0, identity = 0;
  std::string file;
  std::vector<uint32_t> kept; // constant once the translating thread runs
  std::array<std::atomic<uint32_t>, guest_blocks::kMaxBlocks> recorded {}; // offset + 1; 0 not written yet
  std::atomic<uint32_t> count {0};
  std::atomic<bool> recording {false};
  std::mutex mutex; // the file
  uint32_t written = 0;
};
BlockHistory g_blocks;
thread_local bool t_translating_ahead = false;

void RecordBlock(uint64_t rip) {
  if (t_translating_ahead || !g_blocks.recording.load(std::memory_order_acquire)) return;
  const uint64_t offset = rip - g_blocks.code;
  if (offset >= g_blocks.size || g_blocks.count.load(std::memory_order_relaxed) >= guest_blocks::kMaxBlocks) return;
  const uint32_t index = g_blocks.count.fetch_add(1, std::memory_order_relaxed);
  if (index < guest_blocks::kMaxBlocks)
    g_blocks.recorded[index].store(static_cast<uint32_t>(offset) + 1, std::memory_order_relaxed);
}

// FEX asks LookupExecutableFileSection for each block it translated only while it has a code map writer; the answer
// (none) keeps this one from ever opening its file.
struct NoCodeMap final : FEXCore::CodeMapOpener {
  int OpenCodeMapFile() override { return -1; }
};
NoCodeMap g_no_code_map;

class Syscalls final : public FEXCore::HLE::SyscallHandler {
public:
  Syscalls() { OSABI = FEXCore::HLE::SyscallOSABI::OS_GENERIC; }

  uint64_t HandleSyscall(FEXCore::Core::CpuStateFrame* frame, FEXCore::HLE::SyscallArguments*) override {
    auto& st = frame->State;
    const guest_interrupt::HostCall host_call(t_host.interrupt);
    if (g_halted.load(std::memory_order_acquire) && LeaveGuestLevel(t_host, st, 0)) return 0;
    const uint32_t id = static_cast<uint32_t>(st.gregs[REG_RAX]);
    const HostFunction* const f = FindFunction(id);
    if (!f) {
      // A raw syscall outside a veneer: PS4 services are imports, never Linux syscalls.
      std::fprintf(stderr, "Guest CPU (FEX): raw syscall %u at guest rip %#llx refused\n", id,
                   static_cast<unsigned long long>(st.rip));
      st.gregs[REG_RAX] = kEnosys;
      return kEnosys;
    }
    uint64_t x[8], d[8], out[4], stack[8];
    const uint64_t rsp = st.gregs[REG_RSP]; // [rsp] = the veneer call's return address
    x[0] = st.gregs[REG_RDI]; x[1] = st.gregs[REG_RSI]; x[2] = st.gregs[REG_RDX]; x[3] = st.gregs[REG_R10];
    x[4] = st.gregs[REG_R8]; x[5] = st.gregs[REG_R9];
    std::memcpy(&x[6], reinterpret_cast<const void*>(rsp + 8), 2 * sizeof(uint64_t));
    std::memcpy(stack, reinterpret_cast<const void*>(rsp + 8 + 16), sizeof(stack));
    for (int i = 0; i < 8; ++i) d[i] = st.xmm.sse.data[i][0];

    HostThread& t = t_host;
    auto* const saved_frame = t.hle_frame;
    const uint32_t saved_id = t.hle_id;
    const bool saved_replaced = t.hle_replaced;
    const uint64_t saved_rip = t.interrupted_rip;
    t.hle_frame = frame; t.hle_id = id; t.hle_replaced = false; t.interrupted_rip = 0;
    NoteHostCall(t.activity, f->name, rsp);
    dcp_call_host(f->fn, x, d, out, stack);
    if (!t.hle_replaced) guest_host_return::Finish(st, out); // else guest_context_set wrote the whole state
    if (t.activity) __atomic_store_n(&t.activity->inside, saved_frame ? 1u : 0u, __ATOMIC_RELAXED);
    t.hle_frame = saved_frame; t.hle_id = saved_id; t.hle_replaced = saved_replaced; t.interrupted_rip = saved_rip;
    // Halted during the call: the guest must not consume its result.
    if (g_halted.load(std::memory_order_acquire) && LeaveGuestLevel(t, st, 0)) return 0;
    return st.gregs[REG_RAX];
  }

  FEXCore::HLE::ExecutableRangeInfo QueryGuestExecutableRange(FEXCore::Core::InternalThreadState*, uint64_t) override {
    // The whole address space: the image, veneers, hook stubs. Code is patched before it first runs;
    // later changes go through guest_cpu_invalidate_code.
    return {0, std::numeric_limits<uint64_t>::max(), true};
  }

  std::optional<FEXCore::ExecutableFileSectionInfo> LookupExecutableFileSection(FEXCore::Core::InternalThreadState*,
                                                                                uint64_t rip) override {
    // No guest address is backed by an executable file the translator may cache or name.
    RecordBlock(rip);
    return std::nullopt;
  }
};

class Signals final : public FEXCore::SignalDelegator {
public:
  uintptr_t GetThunkCallbackRET() const override { return g_callback_return; }
};

Syscalls* g_syscalls = nullptr;
Signals* g_signals = nullptr;
std::atomic<int> g_init_state {0}; // 0 not tried, 1 ready, -1 failed
std::mutex g_init_mutex;
char g_init_error[256] = "";

bool EnsureThread() {
  HostThread& t = t_host;
  if (t.fex) return true;
  if (!t.stack_top) {
    // A host thread the guest did not create: a private guest stack.
    void* stack = mmap(nullptr, kTempStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (stack == MAP_FAILED) return false;
    t.own_stack = stack;
    t.stack_top = static_cast<uint8_t*>(stack) + kTempStack;
  }
  // Mapped before the FEX thread exists: a thread without its call-return stack must not run guest code.
  if (!t.callret && !(t.callret = MapCallRetStack())) return false;
  t.fex = g_context->CreateThread(0, reinterpret_cast<uint64_t>(t.stack_top) - 16);
  if (!t.fex) return false;
  g_contexts_created.fetch_add(1, std::memory_order_relaxed);
  t.fex->CallRetStackBase = t.callret;
  t.interrupt.page = &t.fex->InterruptFaultPage;
  t.stats = new FEXCore::SHMStats::ThreadStats {};
  t.fex->ThreadStats = t.stats;
  {
    std::scoped_lock lock {g_threads_mutex};
    g_threads.push_back(t.fex);
    if (t_is_main_thread) g_main_stats = t.stats;
  }
  auto& state = t.fex->CurrentFrame->State;
  state.callret_sp = CallRetHome(t);
  t.segments = new GuestSegments;
  t.segments->Initialize(state);
  // The eboot reads its TCB through gs (boot image fs:[0] loads rewritten to gs:[0]); modules may still use fs.
  state.gs_cached = state.fs_cached = t.gs_base;
  state.mxcsr = 0x9fc0; // PS4 default: flush to zero, denormals are zero
  state.FCW = 0x037f;
  return true;
}

// ExecuteThread returns through FEX's fault path for the exit stub's hlt and for every guest trap; a trap in nested
// guest code also unwinds straight to here (ExecuteJITCallback keeps the outermost ReturningStackLocation).
bool NoteGuestStop(HostThread& t, uint64_t exit_rsp) {
  auto& data = t.fex->CurrentFrame->SynchronousFaultData;
  const auto& st = t.fex->CurrentFrame->State;
  GuestStop stop {};
  stop.exception = data.FaultToTopAndGeneratedException;
  stop.trap = data.TrapNo;
  stop.error = data.err_code;
  stop.rip = st.rip;
  stop.rsp = st.gregs[REG_RSP];
  // FEX decoded the instruction at rip just before the trap, so it is readable.
  stop.opcode = stop.exception ? *reinterpret_cast<const volatile uint8_t*>(st.rip) : -1;
  data.FaultToTopAndGeneratedException = false;
  t.depth = 0;
  t.outer_exit_rsp = 0;
  t.callback_rsp = 0;
  t.hle_frame = nullptr;
  t.hle_id = 0;
  t.hle_replaced = false;
  t.interrupted_rip = 0;
  if (guest_stop_is_return(&stop, g_exit_hlt, exit_rsp)) return true;
  if (!t.has_fault) {
    t.has_fault = true;
    t.fault = guest_stop_fault(&stop, g_exit_hlt);
    std::memcpy(t.fault_ctx.gpr, st.gregs, sizeof(t.fault_ctx.gpr));
    t.fault_ctx.rip = st.rip;
    t.fault_ctx.mxcsr = st.mxcsr;
    t.fault_ctx.fcw = st.FCW;
  }
  std::fprintf(stderr, "Guest CPU (FEX): guest stop %#x (error %#x) at guest rip %#llx, rsp %#llx (exit %#llx)\n",
               t.fault.trap, t.fault.error, static_cast<unsigned long long>(st.rip),
               static_cast<unsigned long long>(stop.rsp), static_cast<unsigned long long>(exit_rsp));
  return false;
}

struct CallArgs {
  const uint64_t* args;
  unsigned count;
  const uint64_t* xmm;
  unsigned xmm_count;
};

// SysV: six integer arguments in registers, the rest at [entry rsp + 8] upwards; floats in xmm0.. by bit pattern.
void SetArguments(FEXCore::Core::CPUState& state, const CallArgs& call, uint64_t entry_rsp) {
  static constexpr int regs[6] = {REG_RDI, REG_RSI, REG_RDX, REG_RCX, REG_R8, REG_R9};
  for (unsigned i = 0; i < call.count && i < 6; ++i) state.gregs[regs[i]] = call.args[i];
  for (unsigned i = 6; i < call.count; ++i)
    std::memcpy(reinterpret_cast<void*>(entry_rsp + 8 * (i - 5)), &call.args[i], 8);
  for (unsigned i = 0; i < call.xmm_count; ++i) {
    state.xmm.sse.data[i][0] = call.xmm[i];
    state.xmm.sse.data[i][1] = 0;
  }
}

bool ValidCall(const CallArgs& call) {
  return call.count <= GUEST_CALL_MAX_ARGS && call.xmm_count <= GUEST_CALL_MAX_XMM && (call.args || !call.count) &&
         (call.xmm || !call.xmm_count);
}

uint64_t CallOutermost(uintptr_t entry, const CallArgs& call, uint64_t rsp_top, uint64_t* xmm_out) {
  HostThread& t = t_host;
  auto& state = t.fex->CurrentFrame->State;
  // Leave 256 bytes below rsp_top: room for the stack arguments, and HandleSyscall's 80-byte stack-argument read stays
  // inside mapped stack memory.
  uint64_t rsp = ((rsp_top - 256) & ~uint64_t(15)) - 8;
  t.outer_exit_rsp = rsp + 8;
  std::memcpy(reinterpret_cast<void*>(rsp), &g_exit_hlt, 8); // return address: hlt
  SetArguments(state, call, rsp);
  state.gregs[REG_RSP] = rsp;
  state.rip = entry;
  // No guest frame of this thread is live, so earlier entries are stale.
  state.callret_sp = PushEmptyCallRet(CallRetHome(t));
  t.depth = 1;
  t.left_early = false;
  t.interrupt.translated = true;
  g_context->ExecuteThread(t.fex);
  t.interrupt.translated = false;
  if (NoteGuestStop(t, rsp + 8) && !t.left_early && state.callret_sp != CallRetHome(t))
    g_callret_unbalanced.fetch_add(1, std::memory_order_relaxed);
  if (xmm_out) {
    xmm_out[0] = state.xmm.sse.data[0][0];
    xmm_out[1] = state.xmm.sse.data[1][0];
  }
  return state.gregs[REG_RAX];
}

bool TranslateAheadWanted() {
  const char* wanted = std::getenv("SOS_TRANSLATE_AHEAD");
#ifdef __ANDROID__
  char property[PROP_VALUE_MAX] = "";
  if (!wanted && __system_property_get("debug.sos.translate_ahead", property) > 0) wanted = property;
#endif
  return !wanted || std::strcmp(wanted, "0") != 0;
}

std::vector<uint8_t> ReadBlockFile(const char* path) {
  std::vector<uint8_t> bytes(sizeof(guest_blocks::Header) + guest_blocks::kMaxBlocks * sizeof(uint32_t) + 1);
  std::FILE* file = std::fopen(path, "rb");
  bytes.resize(file ? std::fread(bytes.data(), 1, bytes.size(), file) : 0);
  if (file) std::fclose(file);
  return bytes;
}

bool WriteBlockFile(const std::string& path, const std::vector<uint8_t>& bytes) {
  const std::string temporary = path + ".tmp";
  std::FILE* file = std::fopen(temporary.c_str(), "wb");
  if (!file) return false;
  const bool written = std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
  if (std::fclose(file) == 0 && written && std::rename(temporary.c_str(), path.c_str()) == 0) return true;
  std::remove(temporary.c_str());
  return false;
}

void* TranslateKeptBlocks(void*) {
  pthread_setname_np(pthread_self(), "sos-translate");
  t_translating_ahead = true;
  if (!EnsureThread()) return nullptr;
  const auto start = std::chrono::steady_clock::now();
  size_t done = 0;
  for (const uint32_t block : g_blocks.kept) {
    if (g_halted.load(std::memory_order_acquire)) break;
    g_context->CompileRIP(t_host.fex, g_blocks.code + block);
    ++done;
  }
  const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
  std::fprintf(stderr, "Guest CPU (FEX): %zu of %zu blocks of earlier sessions translated ahead of use in %.0f ms\n", done,
               g_blocks.kept.size(), elapsed.count());
  guest_cpu_thread_exit();
  return nullptr;
}

size_t AppendLiteral(char* out, size_t size, size_t used, const char* text) {
  while (*text && used + 1 < size) out[used++] = *text++;
  return used;
}

size_t AppendHex(char* out, size_t size, size_t used, uint64_t value) {
  static constexpr char kHex[] = "0123456789abcdef";
  char tmp[16];
  size_t n = 0;
  do {
    tmp[n++] = kHex[value & 15];
    value >>= 4;
  } while (value);
  used = AppendLiteral(out, size, used, "0x");
  while (n && used + 1 < size) out[used++] = tmp[--n];
  return used;
}

} // namespace

extern "C" size_t runtime_signal_describe_guest_address(uintptr_t address, char* out, size_t size, size_t used);

extern "C" {

GuestCpuBackend guest_cpu_backend(void) { return GUEST_CPU_FEX; }
const char* guest_cpu_backend_name(void) { return "FEXCore JIT (ARM64)"; }

int guest_cpu_init(char* error, size_t error_size) {
  std::scoped_lock lock {g_init_mutex};
  if (g_init_state.load() == 0) {
    const long page = sysconf(_SC_PAGESIZE);
    if (page != 4096) {
      std::snprintf(g_init_error, sizeof(g_init_error), "FEXCore needs 4 KiB pages; this kernel uses %ld-byte pages", page);
    } else {
      FEX::Config::InitializeConfigs(FEX::Config::PortableInformation {});
      FEXCore::Config::Initialize();
      FEXCore::Config::AddLayer(FEX::Config::CreateEnvironmentLayer(environ));
      FEXCore::Config::Load();
      FEXCore::Config::Set(FEXCore::Config::CONFIG_IS64BIT_MODE, "1");
      FEXCore::Config::Set(FEXCore::Config::CONFIG_DISABLETELEMETRY, "1");
      // Guest rdtsc reads the bare virtual counter, as the runtime's sceKernelReadTsc must on ARM64.
      FEXCore::Config::Set(FEXCore::Config::CONFIG_SMALLTSCSCALE, "0");
      // Only its effect on the code buffer is used: it starts at its largest size (pages are committed as code fills
      // them) instead of 16 MiB, whose every doubling discards all translations.
      FEXCore::Config::Set(FEXCore::Config::CONFIG_ENABLECODECACHINGWIP, "1");
      // FEXCore's only use of it is to emit the checks guest_cpu_interrupt stops at (guest_interrupt.h).
      FEXCore::Config::Set(FEXCore::Config::CONFIG_GDBSERVER, "1");
      g_features = FEX::FetchHostFeatures();
      g_context = FEXCore::Context::Context::CreateNewContext(g_features).release();
      void* space = g_context ? mmap(nullptr, kVeneerSpace, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0)
                              : MAP_FAILED;
      if (!g_context) {
        std::snprintf(g_init_error, sizeof(g_init_error), "FEXCore context creation failed");
      } else if (space == MAP_FAILED) {
        std::snprintf(g_init_error, sizeof(g_init_error), "cannot reserve the host-call veneer space (errno %d)", errno);
      } else {
        g_veneer_space = static_cast<uint8_t*>(space);
        g_chunk = g_veneer_space;
        g_veneer_space_used = kChunk;
        if (mprotect(g_chunk, kChunk, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
          std::snprintf(g_init_error, sizeof(g_init_error), "cannot make the veneer page executable (errno %d)", errno);
        } else {
          g_chunk[0] = 0xf4;                      // hlt: the outermost return
          g_chunk[16] = 0x0f; g_chunk[17] = 0x3e; // FEX CALLBACKRET
          __builtin___clear_cache(reinterpret_cast<char*>(g_chunk), reinterpret_cast<char*>(g_chunk + 32));
          g_exit_hlt = reinterpret_cast<uintptr_t>(g_chunk);
          g_callback_return = reinterpret_cast<uintptr_t>(g_chunk + 16);
          g_chunk_used = 32;
          g_syscalls = new Syscalls;
          g_signals = new Signals;
          g_context->SetSignalDelegator(g_signals);
          g_context->SetSyscallHandler(g_syscalls);
          g_context->EnableExitOnHLT();
          if (g_context->InitCore()) {
            g_init_state = 1;
          } else {
            std::snprintf(g_init_error, sizeof(g_init_error), "FEXCore InitCore failed");
          }
        }
      }
    }
    if (g_init_state.load() != 1) g_init_state = -1;
  }
  if (g_init_state.load() == 1) return 0;
  if (error && error_size) std::snprintf(error, error_size, "%s", g_init_error);
  return -1;
}

int guest_cpu_feature(GuestFeature feature) {
  if (g_init_state.load() != 1) return 0;
  switch (feature) {
  case GUEST_FEATURE_AVX:
    return g_features.SupportsAVX ? 1 : 0;
  case GUEST_FEATURE_BMI1:
  case GUEST_FEATURE_LZCNT:
  case GUEST_FEATURE_MOVBE:
  case GUEST_FEATURE_SSE41:
  case GUEST_FEATURE_CONTAINED_FAULTS:
    return 1;
  }
  return 0;
}

uintptr_t guest_host_function(const void* fn, const char* name) {
  if (!fn || g_init_state.load() != 1) return 0;
  std::scoped_lock lock {g_functions_mutex};
  const uint32_t id = g_function_count.load(std::memory_order_relaxed);
  for (uint32_t i = 0; i < id; ++i)
    if (const HostFunction* f = FindFunction(i); f->fn == fn) return f->veneer;
  if (id / kFunctionChunk >= kFunctionChunks) return 0;
  auto& chunk = g_function_chunks[id / kFunctionChunk];
  if (!chunk.load(std::memory_order_relaxed)) chunk.store(new HostFunction[kFunctionChunk] {}, std::memory_order_relaxed);
  const uintptr_t veneer = AllocateVeneer(id);
  if (!veneer) return 0;
  chunk.load(std::memory_order_relaxed)[id % kFunctionChunk] = {fn, name, veneer};
  g_function_count.store(id + 1, std::memory_order_release);
  return veneer;
}

uint64_t guest_call_full(uintptr_t entry, const uint64_t* args, unsigned count, const uint64_t* xmm, unsigned xmm_count,
                         uint64_t xmm_out[2]) {
  const CallArgs call {args, count, xmm, xmm_count};
  if (xmm_out) xmm_out[0] = xmm_out[1] = 0;
  if (g_halted.load() || g_init_state.load() != 1 || !ValidCall(call) || !EnsureThread()) return 0;
  HostThread& t = t_host;
  auto& state = t.fex->CurrentFrame->State;
  // 4 KiB above the guest rsp: natively such calls have the caller's frames above them.
  if (t.depth == 0) return CallOutermost(entry, call, reinterpret_cast<uint64_t>(t.stack_top) - 4096, xmm_out);
  // Nested: a host function the guest called calls guest code. Keep the interrupted state.
  uint64_t saved_gregs[16];
  std::memcpy(saved_gregs, state.gregs, sizeof(saved_gregs));
  const uint64_t saved_rip = state.rip;
  auto saved_xmm = state.xmm;
  // HandleCallback pushes the empty entry the callee's final ret pops. Restoring also covers a callee that left it
  // unbalanced; only that callee's own entries lie below this point.
  const uint64_t saved_callret_sp = state.callret_sp;
  // Below the caller's frame. ExecuteJITCallback pushes its return address 16 bytes lower, so an rsp 8 past a 16-byte
  // boundary gives the callee the SysV entry alignment (rsp + 8 a multiple of 16).
  const uint64_t rsp = ((state.gregs[REG_RSP] - 256) & ~uint64_t(15)) - 8;
  SetArguments(state, call, rsp - 16);
  state.gregs[REG_RSP] = rsp;
  const uint64_t saved_callback_rsp = t.callback_rsp;
  t.callback_rsp = rsp - 16; // ExecuteJITCallback stores its return address there
  ++t.depth;
  t.interrupt.translated = true;
  g_context->HandleCallback(t.fex, entry);
  t.interrupt.translated = false;
  --t.depth;
  t.callback_rsp = saved_callback_rsp;
  const uint64_t result = state.gregs[REG_RAX];
  if (xmm_out) {
    xmm_out[0] = state.xmm.sse.data[0][0];
    xmm_out[1] = state.xmm.sse.data[1][0];
  }
  std::memcpy(state.gregs, saved_gregs, sizeof(saved_gregs));
  state.rip = saved_rip;
  state.xmm = saved_xmm;
  if (state.callret_sp != saved_callret_sp) g_callret_unbalanced.fetch_add(1, std::memory_order_relaxed);
  state.callret_sp = saved_callret_sp;
  return result;
}

uint64_t guest_call_xmm(uintptr_t entry, const uint64_t* args, unsigned count, const uint64_t* xmm, unsigned xmm_count) {
  return guest_call_full(entry, args, count, xmm, xmm_count, nullptr);
}

uint64_t guest_call(uintptr_t entry, const uint64_t* args, unsigned count) {
  return guest_call_full(entry, args, count, nullptr, 0, nullptr);
}

uint64_t guest_call_on_stack(uintptr_t entry, const uint64_t* args, unsigned count, void* stack_top) {
  const CallArgs call {args, count, nullptr, 0};
  if (g_halted.load() || g_init_state.load() != 1 || !ValidCall(call)) return 0;
  if (t_host.depth) {
    // A second ExecuteThread would replace FEX's ReturningStackLocation for the running outer call.
    std::fprintf(stderr, "Guest CPU (FEX): guest_call_on_stack refused inside a running guest call\n");
    return 0;
  }
  t_host.stack_top = static_cast<uint8_t*>(stack_top);
  if (!EnsureThread()) return 0;
  return CallOutermost(entry, call, reinterpret_cast<uint64_t>(stack_top), nullptr);
}

void guest_set_gs_base(uint64_t base) {
  t_host.gs_base = base;
  if (t_host.fex) {
    auto& state = t_host.fex->CurrentFrame->State;
    state.gs_cached = state.fs_cached = base;
  }
}

void guest_set_stack(void* stack_top) { t_host.stack_top = static_cast<uint8_t*>(stack_top); }
void guest_cpu_watch_activity(GuestCpuActivity* slot) { t_host.activity = slot; }

void guest_cpu_thread_exit(void) {
  HostThread& t = t_host;
  if (t.depth) return;
  if (t.fex) {
    {
      std::scoped_lock lock {g_threads_mutex};
      KeepEndedTranslation(t.stats);
      std::erase(g_threads, t.fex);
    }
    g_context->DestroyThread(t.fex);
    g_contexts_destroyed.fetch_add(1, std::memory_order_relaxed);
    delete t.stats;
  }
  UnmapCallRetStack(t.callret);
  if (t.own_stack) munmap(t.own_stack, kTempStack);
  delete t.segments;
  t = HostThread {};
}

void guest_cpu_call_info(uint64_t* stack_low, uint64_t* stack_high, uint64_t* return_address) {
  const HostThread& t = t_host;
  *stack_high = reinterpret_cast<uint64_t>(t.stack_top);
  *stack_low = t.own_stack ? reinterpret_cast<uint64_t>(t.own_stack) : 0;
  *return_address = g_exit_hlt;
}

void guest_cpu_invalidate_code(uint64_t address, uint64_t size) {
  if (g_init_state.load() != 1 || !size) return;
  // Both calls require the caller to hold the invalidation mutex exclusively (as FEX's own frontends do). Their
  // lock check is a try_lock even in release builds: called without the mutex, it takes it and never releases it,
  // and every later block compile then waits forever on the shared lock.
  // The shared block map alone is not enough: each thread's L1/L2 caches still name the old translation, so a thread
  // other than the caller would keep running it.
  std::scoped_lock threads {g_threads_mutex};
  auto lock = FEXCore::GuardSignalDeferringSectionWithFallback(g_context->GetCodeInvalidationMutex(), nullptr);
  g_context->InvalidateCodeBuffersCodeRange(address, size);
  for (auto* thread : g_threads) g_context->InvalidateThreadCachedCodeRange(thread, address, size);
}

// Runs `deliver` as if the guest had called it here, then puts every register back. `machine` stands at a check, where each
// x86 register is in its fixed ARM64 register.
static void DeliverTranslated(HostThread& t, const mcontext_t& machine, void (*deliver)(void)) {
  // The translator's scalar float modes (FPCR.NEP, AH, FIZ) are not the host ABI's; the kernel restores them.
  uint64_t fpcr = 0;
  __asm volatile("mrs %0, fpcr" : "=r"(fpcr));
  __asm volatile("msr fpcr, %0" : : "r"(fpcr & ~uint64_t(7)));

  auto* const frame = t.fex->CurrentFrame;
  auto& state = frame->State;
  alignas(FEXCore::Core::CPUState) std::byte saved[sizeof(state)];
  std::memcpy(saved, &state, sizeof(state));
  const uint64_t saved_syscall = frame->InSyscallInfo;
  const auto& registers = g_signals->GetConfig();
  for (size_t i = 0; i < registers.SRAGPRCount; ++i) state.gregs[i] = machine.regs[registers.SRAGPRMapping[i]];
  state.callret_sp = machine.regs[kCallRetSpRegister];
  state.rip = g_context->RestoreRIPFromHostPC(t.fex, machine.pc);
  state.flags[FEXCore::X86State::RFLAG_DF_RAW_LOC] = 1; // forward, as a called function expects it

  auto* const saved_frame = t.hle_frame;
  const uint32_t saved_id = t.hle_id;
  const bool saved_replaced = t.hle_replaced;
  const uint64_t saved_rip = t.interrupted_rip;
  t.hle_frame = frame; t.hle_replaced = false; t.interrupted_rip = state.rip;
  {
    const guest_interrupt::HostCall host_call(t.interrupt);
    deliver();
  }
  t.hle_frame = saved_frame; t.hle_id = saved_id; t.hle_replaced = saved_replaced; t.interrupted_rip = saved_rip;

  const uint64_t l1_pointer = state.L1Pointer, l1_mask = state.L1Mask; // the handler's translations may have grown it
  std::memcpy(static_cast<void*>(&state), saved, sizeof(state));
  state.L1Pointer = l1_pointer;
  state.L1Mask = l1_mask;
  frame->InSyscallInfo = saved_syscall;
}

// Translated code, with FEXCore not in a section that defers signals.
static bool InTranslatedCode(const HostThread& t, uint64_t pc) {
  return t.interrupt.translated && !t.fex->CurrentFrame->State.DeferredSignalRefCount.Load() &&
         g_context->IsAddressInCodeBuffer(t.fex, pc);
}

int guest_cpu_interrupt(int sig, void* context_, void (*deliver)(void)) {
  HostThread& t = t_host;
  if (!t.fex || !context_) return 0;
  const auto& machine = static_cast<ucontext_t*>(context_)->uc_mcontext;
  if (t.activity && InTranslatedCode(t, machine.pc))
    __atomic_store_n(&t.activity->rip, g_context->RestoreRIPFromHostPC(t.fex, machine.pc), __ATOMIC_RELAXED);
  if (!guest_interrupt::AtCheck(t.interrupt, sig, machine.pc)) return 0;
  DeliverTranslated(t, machine, deliver);
  return 1;
}

int guest_cpu_signal(int sig, void* info_, void* context_) {
  auto* info = static_cast<siginfo_t*>(info_);
  auto* context = static_cast<ucontext_t*>(context_);
  HostThread& t = t_host;
  if (!info || !context || !t.fex) return 0;
  const auto pc = static_cast<uintptr_t>(context->uc_mcontext.pc);
  if (sig == SIGSEGV && t.interrupt.armed) {
    uint64_t next = pc;
    if (guest_interrupt::OnFault(t.interrupt, reinterpret_cast<uintptr_t>(info->si_addr), next, InTranslatedCode(t, pc))) {
      context->uc_mcontext.pc = next;
      return 1;
    }
  }
  // Re-centring loses only predictions; every pop is still checked against the real return address.
  if (sig == SIGSEGV && InCallRetGuard(t, reinterpret_cast<uintptr_t>(info->si_addr)) &&
      g_context->IsAddressInCodeBuffer(t.fex, pc) && IsCallRetAccess(*reinterpret_cast<const uint32_t*>(pc))) {
    context->uc_mcontext.regs[kCallRetSpRegister] = CallRetHome(t);
    g_callret_recentred.fetch_add(1, std::memory_order_relaxed);
    return 1;
  }
  // Misaligned guest atomics in translated code raise SIGBUS with BUS_ADRALN; FEX fixes them up.
  if (sig != SIGBUS || info->si_code != BUS_ADRALN) return 0;
  if (!g_context->IsAddressInCodeBuffer(t.fex, pc)) return 0;
  auto* registers = reinterpret_cast<uint64_t*>(context->uc_mcontext.regs);
  const auto adjustment = FEXCore::ArchHelpers::Arm64::HandleUnalignedAccess(
    t.fex, FEXCore::ArchHelpers::Arm64::UnalignedHandlerType::HalfBarrier, pc, registers);
  if (!adjustment) return 0;
  context->uc_mcontext.pc = pc + *adjustment;
  return 1;
}

int guest_context_get(GuestContext* out) {
  HostThread& t = t_host;
  if (!t.hle_frame) return 0;
  const auto& st = t.hle_frame->State;
  std::memcpy(out->gpr, st.gregs, sizeof(out->gpr));
  // A host call resumes at the veneer's ret.
  out->rip = t.interrupted_rip ? t.interrupted_rip : FindFunction(t.hle_id)->veneer + kVeneerRetOffset;
  out->mxcsr = st.mxcsr;
  out->fcw = st.FCW;
  return 1;
}

int guest_context_set(const GuestContext* in) {
  HostThread& t = t_host;
  if (!t.hle_frame || t.interrupted_rip) return 0;
  auto& st = t.hle_frame->State;
  std::memcpy(st.gregs, in->gpr, sizeof(in->gpr));
  // The JIT continues with the veneer's ret: a state that resumes elsewhere gets its rip pushed for that ret.
  const uint64_t r = in->rip;
  const auto begin = reinterpret_cast<uint64_t>(g_veneer_space);
  const bool veneer_ret = r >= begin && r < begin + kVeneerSpace && (r & (kVeneerSize - 1)) == kVeneerRetOffset;
  if (!veneer_ret) {
    st.gregs[REG_RSP] -= 8;
    std::memcpy(reinterpret_cast<void*>(st.gregs[REG_RSP]), &in->rip, 8);
  }
  st.mxcsr = in->mxcsr;
  st.FCW = in->fcw;
  t.hle_replaced = true;
  return 1;
}

int guest_cpu_return_now(uint64_t retval) {
  HostThread& t = t_host;
  if (!t.hle_frame || !t.outer_exit_rsp) return 0;
  auto& st = t.hle_frame->State;
  if (g_halted.load()) {
    if (!LeaveGuestLevel(t, st, retval)) return 0;
  } else {
    // Thread exit abandons nested levels on purpose.
    t.left_early = true;
    st.gregs[REG_RAX] = retval;
    st.gregs[REG_RSP] = t.outer_exit_rsp - 8;
    std::memcpy(reinterpret_cast<void*>(st.gregs[REG_RSP]), &g_exit_hlt, 8);
  }
  t.hle_replaced = true;
  return 1;
}

void guest_cpu_stats(GuestCpuStats* out) {
  out->contexts_created = g_contexts_created.load(std::memory_order_relaxed);
  out->contexts_destroyed = g_contexts_destroyed.load(std::memory_order_relaxed);
  out->callret_unbalanced = g_callret_unbalanced.load(std::memory_order_relaxed);
  out->callret_recentred = g_callret_recentred.load(std::memory_order_relaxed);
  std::scoped_lock lock {g_threads_mutex};
  uint64_t blocks = g_ended_blocks, ticks = g_ended_ticks;
  for (const auto* thread : g_threads) {
    blocks += TranslatedBlocks(*thread->ThreadStats);
    ticks += TranslationTicks(*thread->ThreadStats);
  }
  out->translated_blocks = blocks;
  out->translation_ns = TicksToNs(ticks);
  out->main_translation_ns = TicksToNs(g_ended_main_ticks + (g_main_stats ? TranslationTicks(*g_main_stats) : 0));
}

void guest_cpu_translate_ahead(const char* file, const char* build, uint64_t code, uint64_t size) {
  if (g_init_state.load() != 1 || g_blocks.recording.load() || !file || !build || !build[0] || !size) return;
  if (!TranslateAheadWanted()) {
    std::fprintf(stderr, "Guest CPU (FEX): translation ahead of use is off\n");
    return;
  }
  g_blocks.file = file;
  g_blocks.code = code;
  g_blocks.size = size;
  g_blocks.identity = guest_blocks::Identity(build, size);
  const std::vector<uint8_t> bytes = ReadBlockFile(file);
  if (auto blocks = guest_blocks::Decode(bytes, g_blocks.identity, size)) g_blocks.kept = std::move(*blocks);
  g_context->SetCodeMapWriter(fextl::make_unique<FEXCore::CodeMapWriter>(g_no_code_map));
  g_blocks.recording.store(true, std::memory_order_release);
  if (g_blocks.kept.empty()) {
    std::fprintf(stderr, "Guest CPU (FEX): %s\n", bytes.empty() ? "no session of this installation has kept translated blocks yet"
                                                                  : "the kept list of translated blocks does not fit this game build");
    return;
  }
  pthread_t thread;
  if (pthread_create(&thread, nullptr, TranslateKeptBlocks, nullptr) == 0) pthread_detach(thread);
}

void guest_cpu_keep_translated(int finished) {
  if (!g_blocks.recording.load(std::memory_order_acquire)) return;
  std::scoped_lock lock {g_blocks.mutex};
  const uint32_t count = std::min<uint32_t>(g_blocks.count.load(std::memory_order_relaxed), guest_blocks::kMaxBlocks);
  if (count == g_blocks.written || (!finished && count - g_blocks.written < 256)) return;
  std::vector<uint32_t> recorded;
  recorded.reserve(count);
  for (uint32_t i = 0; i < count; ++i)
    if (const uint32_t entry = g_blocks.recorded[i].load(std::memory_order_relaxed)) recorded.push_back(entry - 1);
  const auto blocks = guest_blocks::Merge(g_blocks.kept, recorded);
  if (blocks.size() == g_blocks.kept.size() || WriteBlockFile(g_blocks.file, guest_blocks::Encode(g_blocks.identity, blocks)))
    g_blocks.written = count;
}

void guest_cpu_watch_main_thread(void) {
  t_is_main_thread = true;
  std::scoped_lock lock {g_threads_mutex};
  if (t_host.stats) g_main_stats = t_host.stats;
}

void guest_cpu_halt(void) { g_halted.store(true, std::memory_order_release); }
int guest_cpu_halted(void) { return g_halted.load(std::memory_order_acquire) ? 1 : 0; }
void guest_cpu_halt_reset(void) { g_halted.store(false, std::memory_order_release); }

int guest_cpu_take_fault_context(GuestFault* out, GuestContext* ctx) {
  HostThread& t = t_host;
  if (!t.has_fault) return 0;
  if (out) *out = t.fault;
  if (ctx) *ctx = t.fault_ctx;
  t.has_fault = false;
  return 1;
}

int guest_cpu_take_fault(GuestFault* out) { return guest_cpu_take_fault_context(out, nullptr); }

size_t guest_cpu_signal_describe(int sig, void* info_, void* context_, char* out, size_t size) {
  (void)sig;
  (void)info_;
  if (!out || size < 2 || g_init_state.load() != 1 || !g_context || !context_) return 0;
  HostThread& t = t_host;
  if (!t.fex || !t.depth) return 0;
  auto* context = static_cast<ucontext_t*>(context_);
  const auto host_pc = static_cast<uintptr_t>(context->uc_mcontext.pc);
  if (!g_context->IsAddressInCodeBuffer(t.fex, host_pc)) return 0;
  const uint64_t guest_rip = g_context->RestoreRIPFromHostPC(t.fex, host_pc);
  const auto& st = t.fex->CurrentFrame->State;
  size_t n = 0;
  n = AppendLiteral(out, size, n, "FEX guest fault: rip ");
  n = AppendHex(out, size, n, guest_rip);
  n = runtime_signal_describe_guest_address(static_cast<uintptr_t>(guest_rip), out, size, n);
  n = AppendLiteral(out, size, n, " rsp ");
  n = AppendHex(out, size, n, st.gregs[REG_RSP]);
  n = AppendLiteral(out, size, n, " rbp ");
  n = AppendHex(out, size, n, st.gregs[FEXCore::X86State::REG_RBP]);
  n = AppendLiteral(out, size, n, " rax ");
  n = AppendHex(out, size, n, st.gregs[REG_RAX]);
  n = AppendLiteral(out, size, n, " rdi ");
  n = AppendHex(out, size, n, st.gregs[REG_RDI]);
  n = AppendLiteral(out, size, n, "\n");
  out[n] = 0;
  return n;
}

} // extern "C"
