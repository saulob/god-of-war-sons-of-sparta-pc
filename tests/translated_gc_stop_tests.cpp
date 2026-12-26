// The IL2CPP collector's stop-the-world handshake over a translating backend, on the production thread, signal and wait
// layers and the production halves of the FEX backend that any host can run (guest_interrupt.h, guest_host_return.h). The
// translator is a model: "translated code" is the sos_translated section, whose loop makes the store FEXCore emits before
// a backward jump. The eleven threads, their waits and the missing acknowledgement are those of the Odin2 Portal report.
// Linux x86-64 only; tests/translated_gc_stop_build.sh builds it.
#include "guest_host_return.h"
#include "guest_interrupt.h"
#include "runtime.h"
#include "startup_profile.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <initializer_list>
#include <pthread.h>
#include <sched.h>
#include <string>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

extern "C" {
// The production loops of src/runtime.c and src/runtime_kernel.c, which the build script extracts.
int test_guard_acquire(uint64_t* guard);
void test_guard_release(uint64_t* guard);
int32_t test_once(int32_t* once, void (*routine)(void));

extern const unsigned char __start_sos_translated[], __stop_sos_translated[];
// Counts in rax until `*stop` or `limit`; 0 when a register did not survive a stop.
uint64_t translated_spin(void* page, const volatile uint32_t* stop, volatile uint64_t* progress, uint64_t limit);
// The same store made by the translator itself.
void translator_store(void* page);
}
#define SPIN_MARK "0x5350415254413031"
constexpr uint64_t kSpinMark = 0x5350415254413031;
__asm__(".pushsection sos_translated,\"ax\",@progbits\n"
        ".globl translated_spin\n"
        ".type translated_spin,@function\n"
        "translated_spin:\n"
        "movq %rcx, %r10\n"
        "movabsq $" SPIN_MARK ", %r8\n"
        "movq %r8, %xmm1\n"
        "xorl %eax, %eax\n"
        "xorl %ecx, %ecx\n"
        "1:\n"
        ".byte 0xc6, 0x47, 0x00, 0x00\n" // movb $0, 0(%rdi)
        "incq %rax\n"
        "incq %rcx\n"
        "movq %rax, (%rdx)\n"
        "movq %xmm1, %r9\n"
        "cmpq %rax, %rcx\n"
        "jne 2f\n"
        "cmpq %r8, %r9\n"
        "jne 2f\n"
        "cmpq %r10, %rax\n"
        "jae 3f\n"
        "cmpl $0, (%rsi)\n"
        "je 1b\n"
        "3:\n"
        "retq\n"
        "2:\n"
        "xorl %eax, %eax\n"
        "retq\n"
        ".size translated_spin, .-translated_spin\n"
        ".popsection\n"
        ".pushsection .text\n"
        ".globl translator_store\n"
        ".type translator_store,@function\n"
        "translator_store:\n"
        ".byte 0xc6, 0x47, 0x00, 0x00\n"
        "retq\n"
        ".size translator_store, .-translator_store\n"
        ".popsection\n");

namespace {

bool InTranslatedCode(uint64_t pc) {
  return pc >= reinterpret_cast<uint64_t>(__start_sos_translated) && pc < reinterpret_cast<uint64_t>(__stop_sos_translated);
}
uint64_t NowMs() {
  timespec now {};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return static_cast<uint64_t>(now.tv_sec) * 1000 + static_cast<uint64_t>(now.tv_nsec) / 1000000;
}
void Pause(uint64_t usec) {
  timespec left {static_cast<time_t>(usec / 1000000), static_cast<long>(usec % 1000000) * 1000};
  while (nanosleep(&left, &left) && errno == EINTR) {}
}

// ---- The translator model ----

struct State {
  uint64_t gregs[16];
  struct {
    struct { uint64_t data[16][2]; } sse;
  } xmm;
};
struct Host {
  State state {};
  uint64_t rip = 0, code = 0;
  bool visible = false; // guest_context_get answers
  guest_interrupt::Thread interrupt;
  GuestCpuActivity* activity = nullptr;
  uint64_t* stack = nullptr;
  uint64_t spare_stack[256] {};
};
thread_local Host t_host;
std::atomic<bool> g_interrupts {true}; // false: guest_cpu_interrupt never stops translated code, as in v0.3.0

// Around a function that stands for translated guest code, as guest_call_full enters and leaves it.
class GuestCode {
public:
  explicit GuestCode(uint64_t code)
      : state_(t_host.state), rip_(t_host.rip), code_(t_host.code), visible_(t_host.visible), stack_(t_host.stack) {
    Host& t = t_host;
    if (!t.interrupt.page) {
      void* const page = mmap(nullptr, guest_interrupt::kPageSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
      if (page == MAP_FAILED) _exit(1);
      t.interrupt.page = page;
    }
    t.stack = (t.stack ? t.stack : t.spare_stack + 256) - 32;
    t.code = code;
    t.visible = false;
    t.interrupt.translated = true;
  }
  ~GuestCode() {
    Host& t = t_host;
    t.interrupt.translated = false;
    t.state = state_;
    t.rip = rip_;
    t.code = code_;
    t.visible = visible_;
    t.stack = stack_;
  }
  GuestCode(const GuestCode&) = delete;
  GuestCode& operator=(const GuestCode&) = delete;

private:
  State state_;
  uint64_t rip_, code_;
  bool visible_;
  uint64_t* stack_;
};

// A host function the guest calls, as HandleSyscall of guest_cpu_fex.cpp makes it.
uint64_t Call(const char* name, uintptr_t fn, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0, uint64_t e = 0,
              uint64_t f = 0) {
  Host& t = t_host;
  const guest_interrupt::HostCall host_call(t.interrupt);
  const uint64_t saved_rip = t.rip;
  const bool saved_visible = t.visible;
  uint64_t* const frame = t.stack - 16;
  frame[0] = t.code;
  t.state.gregs[GUEST_RSP] = reinterpret_cast<uint64_t>(frame);
  t.state.gregs[GUEST_RAX] = 0;
  t.rip = t.code;
  t.visible = true;
  if (GuestCpuActivity* const activity = t.activity) {
    __atomic_store_n(&activity->name, name, __ATOMIC_RELAXED);
    __atomic_store_n(&activity->caller, frame[0], __ATOMIC_RELAXED);
    __atomic_store_n(&activity->rsp, reinterpret_cast<uint64_t>(frame), __ATOMIC_RELAXED);
    __atomic_store_n(&activity->inside, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&activity->calls, activity->calls + 1, __ATOMIC_RELEASE);
  }
  using Function = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
  const uint64_t out[4] = {reinterpret_cast<Function>(fn)(a, b, c, d, e, f), 0, 0, 0};
  guest_host_return::Finish(t.state, out);
  if (t.activity) __atomic_store_n(&t.activity->inside, saved_visible ? 1u : 0u, __ATOMIC_RELAXED);
  t.rip = saved_rip;
  t.visible = saved_visible;
  return t.state.gregs[GUEST_RAX];
}
int32_t Call32(const char* name, uintptr_t fn, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0, uint64_t e = 0) {
  return static_cast<int32_t>(Call(name, fn, a, b, c, d, e));
}
template<typename T>
uint64_t Address(T* pointer) { return reinterpret_cast<uint64_t>(pointer); }

void OnFault(int, siginfo_t* info, void* context) {
  Host& t = t_host;
  auto& machine = static_cast<ucontext_t*>(context)->uc_mcontext;
  uint64_t pc = static_cast<uint64_t>(machine.gregs[REG_RIP]);
  if (guest_interrupt::OnFault(t.interrupt, reinterpret_cast<uintptr_t>(info->si_addr), pc,
                               t.interrupt.translated && InTranslatedCode(pc))) {
    machine.gregs[REG_RIP] = static_cast<greg_t>(pc);
    return;
  }
  static const char text[] = "  [fail] an access fault outside the translator's page\n";
  if (write(STDOUT_FILENO, text, sizeof(text) - 1) < 0) {}
  _exit(1);
}

} // namespace

extern "C" {
GuestCpuBackend guest_cpu_backend(void) { return GUEST_CPU_FEX; }
void guest_set_gs_base(uint64_t) {}
void guest_cpu_watch_activity(GuestCpuActivity* slot) { t_host.activity = slot; }
int guest_cpu_return_now(uint64_t) { return 0; }
int guest_cpu_take_fault_context(GuestFault*, GuestContext*) { return 0; }
void guest_cpu_call_info(uint64_t* low, uint64_t* high, uint64_t* return_address) { *low = *high = *return_address = 0; }
int guest_context_set(const GuestContext*) { return 0; }
int guest_context_get(GuestContext* out) {
  const Host& t = t_host;
  if (!t.visible) return 0;
  memset(out, 0, sizeof(*out));
  memcpy(out->gpr, t.state.gregs, sizeof(out->gpr));
  out->rip = t.rip;
  return 1;
}
uint64_t guest_call(uintptr_t entry, const uint64_t* args, unsigned count) {
  const GuestCode code(entry);
  return reinterpret_cast<uint64_t (*)(uint64_t, uint64_t)>(entry)(count > 0 ? args[0] : 0, count > 1 ? args[1] : 0);
}
uint64_t guest_call_on_stack(uintptr_t entry, const uint64_t* args, unsigned count, void* stack_top) {
  t_host.stack = static_cast<uint64_t*>(stack_top);
  const uint64_t result = guest_call(entry, args, count);
  t_host.stack = nullptr;
  return result;
}
void guest_cpu_thread_exit(void) {
  Host& t = t_host;
  if (t.interrupt.page) munmap(t.interrupt.page, guest_interrupt::kPageSize);
  t.interrupt.page = nullptr;
  t.interrupt.armed = false;
}
int guest_cpu_interrupt(int sig, void* context, void (*deliver)(void)) {
  Host& t = t_host;
  if (!context || !t.interrupt.page) return 0;
  const auto& machine = static_cast<ucontext_t*>(context)->uc_mcontext;
  const uint64_t pc = static_cast<uint64_t>(machine.gregs[REG_RIP]);
  if (t.activity && t.interrupt.translated && InTranslatedCode(pc)) __atomic_store_n(&t.activity->rip, pc, __ATOMIC_RELAXED);
  if (!g_interrupts.load() || !guest_interrupt::AtCheck(t.interrupt, sig, pc)) return 0;

  static const int kRegisters[16] = {REG_RAX, REG_RCX, REG_RDX, REG_RBX, REG_RSP, REG_RBP, REG_RSI, REG_RDI,
                                     REG_R8,  REG_R9,  REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15};
  const State saved = t.state;
  const uint64_t saved_rip = t.rip;
  const bool saved_visible = t.visible;
  for (int i = 0; i < 16; ++i) t.state.gregs[i] = static_cast<uint64_t>(machine.gregs[kRegisters[i]]);
  t.rip = pc;
  t.visible = true;
  {
    const guest_interrupt::HostCall host_call(t.interrupt);
    deliver();
  }
  t.state = saved;
  t.rip = saved_rip;
  t.visible = saved_visible;
  return 1;
}

static std::atomic<int> g_cancelled {0};
int runtime_is_cancelled(void) { return g_cancelled.load(); }
void runtime_log_exit_request(const char* api, int status, uintptr_t) {
  printf("  [fail] the runtime ended the process (%s, status %d)\n", api, status);
  fflush(stdout);
  _Exit(status ? status : 1);
}
void sos_thread_label_set(const char*) {}
void runtime_thread_keys_cleanup(void) {}
void runtime_module_tls_release(void) {}
int32_t runtime_guest_errno(int host_errno) { return host_errno; }
int runtime_is_guest_code(uintptr_t) { return 0; }
void runtime_describe_guest_address(uintptr_t address, char* out, size_t size) {
  snprintf(out, size, "0x%llx", static_cast<unsigned long long>(address));
}
int64_t sos_cost_begin(void) { return 0; }
void sos_cost_end(SosCost, int64_t, uint64_t) {}
void* runtime_stack_acquire(size_t size) {
  void* const stack = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  return stack == MAP_FAILED ? nullptr : stack;
}
void runtime_stack_release(void* stack, size_t size) {
  if (stack) munmap(stack, size);
}
uintptr_t runtime_lookup(const RuntimeExport* table, size_t count, const char* name) {
  for (size_t i = 0; i < count; ++i)
    if (!strcmp(table[i].name, name)) return reinterpret_cast<uintptr_t>(table[i].function);
  return 0;
}
}

namespace {

// ---- Results ----

pthread_mutex_t g_print = PTHREAD_MUTEX_INITIALIZER;
int g_checks, g_failures;
void Check(const char* name, bool ok) {
  pthread_mutex_lock(&g_print);
  ++g_checks;
  if (!ok) ++g_failures;
  printf("  [%s] %s\n", ok ? "ok" : "fail", name);
  fflush(stdout);
  pthread_mutex_unlock(&g_print);
}

// ---- The kernel functions the game calls ----

constexpr int32_t Error(uint32_t code) { return static_cast<int32_t>(0x80020000u | code); }
constexpr uint64_t kSigusr1 = 30;

struct Api {
  uintptr_t self, create, join, yield, sema_create, sema_wait, sema_signal, sema_poll, mutex_init, mutex_lock, mutex_unlock,
      cond_init, cond_wait, cond_timedwait, cond_broadcast, rw_init, rw_read, rw_write, rw_unlock, flag_create, flag_set,
      flag_clear, flag_wait, psem_init, psem_wait, psem_timedwait, psem_post, install, raise, sigmask;
} api;

bool ResolveApi() {
  const auto lib = [](uintptr_t (*resolve)(const char*), const char* nid) { return resolve((std::string(nid) + "#libkernel").c_str()); };
  api.self = lib(runtime_thread_resolve, "aI+OeCz8xrQ");
  api.create = lib(runtime_thread_resolve, "6UgtwV+0zb4");
  api.join = lib(runtime_thread_resolve, "onNY9Byn-W8");
  api.yield = lib(runtime_thread_resolve, "T72hz6ffq08");
  api.sema_create = lib(runtime_sema_resolve, "188x57JYp0g");
  api.sema_wait = lib(runtime_sema_resolve, "Zxa0VhQVTsk");
  api.sema_signal = lib(runtime_sema_resolve, "4czppHBiriw");
  api.sema_poll = lib(runtime_sema_resolve, "12wOHk8ywb0");
  api.mutex_init = lib(runtime_mutex_resolve, "cmo1RIYva9o");
  api.mutex_lock = lib(runtime_mutex_resolve, "9UK1vLZQft4");
  api.mutex_unlock = lib(runtime_mutex_resolve, "tn3VlD0hG60");
  api.cond_init = lib(runtime_mutex_resolve, "2Tb92quprl0");
  api.cond_wait = lib(runtime_mutex_resolve, "WKAXJ4XBPQ4");
  api.cond_timedwait = lib(runtime_mutex_resolve, "BmMjYxmew1w");
  api.cond_broadcast = lib(runtime_mutex_resolve, "JGgj7Uvrl+A");
  api.rw_init = lib(runtime_rwlock_resolve, "6ULAa0fq4jA");
  api.rw_read = lib(runtime_rwlock_resolve, "Ox9i0c7L5w0");
  api.rw_write = lib(runtime_rwlock_resolve, "mqdNorrB+gI");
  api.rw_unlock = lib(runtime_rwlock_resolve, "+L98PIbGttk");
  api.flag_create = runtime_eventflag_resolve("sceKernelCreateEventFlag");
  api.flag_set = runtime_eventflag_resolve("sceKernelSetEventFlag");
  api.flag_clear = runtime_eventflag_resolve("sceKernelClearEventFlag");
  api.flag_wait = runtime_eventflag_resolve("sceKernelWaitEventFlag");
  api.psem_init = runtime_umtx_resolve("scePthreadSemInit");
  api.psem_wait = runtime_umtx_resolve("scePthreadSemWait");
  api.psem_timedwait = runtime_umtx_resolve("scePthreadSemTimedwait");
  api.psem_post = runtime_umtx_resolve("scePthreadSemPost");
  api.install = runtime_signal_resolve("sceKernelInstallExceptionHandler");
  api.raise = runtime_signal_resolve("sceKernelRaiseException");
  api.sigmask = runtime_signal_resolve("pthread_sigmask");
  const auto* const all = reinterpret_cast<const uintptr_t*>(&api);
  for (size_t i = 0; i < sizeof(api) / sizeof(uintptr_t); ++i)
    if (!all[i]) return false;
  return true;
}

using GuestEntry = void* (*)(void*);
void* Start(GuestEntry entry, void* argument, const char* name) {
  void* handle = nullptr;
  const int32_t error = Call32("scePthreadCreate", api.create, Address(&handle), 0, reinterpret_cast<uint64_t>(entry),
                               Address(argument), Address(name));
  return error ? nullptr : handle;
}
bool Join(void* handle) { return Call32("scePthreadJoin", api.join, Address(handle), 0) == 0; }
void Lock(void** mutex) { Call("scePthreadMutexLock", api.mutex_lock, Address(mutex)); }
void Unlock(void** mutex) { Call("scePthreadMutexUnlock", api.mutex_unlock, Address(mutex)); }
int32_t SemaWait(uint32_t id, uint32_t usec = 0) {
  return Call32("sceKernelWaitSema", api.sema_wait, id, 1, usec ? Address(&usec) : 0);
}
void SemaSignal(uint32_t id, uint32_t count) { Call("sceKernelSignalSema", api.sema_signal, id, count); }
uint64_t HostSleep(uint64_t usec) {
  runtime_thread_sleep_ns(usec * 1000);
  return 0;
}
void Sleep(uint64_t usec) { Call("sceKernelUsleep", reinterpret_cast<uintptr_t>(&HostSleep), usec); }

// ---- The collector ----

constexpr int kRoles = 11, kMaxParticipants = 32;
enum Role { kTimer, kNotifications, kDispatch, kProcess, kRequests, kNp, kPreload, kWorker3, kWorker1, kFinalizer, kWorker0 };
const char* const kNames[kRoles] = {"Timer-Scheduler", "SaveDataNotifications", "SaveDataDispatchQueue", "SaveDataProcessQueue",
                                    "Requests Thread", "Sony Np", "Loading.PreloadManager", "Job.Worker 3", "Job.Worker 1",
                                    "GC Finalizer", "Job.Worker 0"};

void* g_gc_lock = nullptr;                  // the collector's allocation lock, held while the world is stopped
void* g_participants[kMaxParticipants];     // under g_gc_lock
int g_participant_count = 0;
uint32_t g_suspend = 0, g_resume = 0;
void* g_resume_event = nullptr;

std::atomic<int> g_expected {0}, g_acks {0};
std::atomic<bool> g_collecting {false};
std::atomic<int> g_acked[kRoles];
std::atomic<uint64_t> g_raised {0}, g_handled {0}, g_wrong_thread {0}, g_stopped_at_check {0}, g_lost_results {0}, g_lost_registers {0};

thread_local int t_role = -1;
thread_local void* t_self = nullptr;
thread_local bool t_handled = false;
thread_local uint64_t t_handled_rax = 0;

// The suspend handler of the game's collector: acknowledge, wait for the resume event, acknowledge the resume.
void SuspendHandler(int32_t, void* context) {
  const GuestCode code(reinterpret_cast<uint64_t>(&SuspendHandler));
  const auto field = [context](size_t offset) {
    uint64_t value = 0;
    memcpy(&value, static_cast<const unsigned char*>(context) + offset, sizeof(value));
    return value;
  };
  const uint64_t rcx = field(0x60), r8 = field(0x68), rax = field(0x78), rip = field(0xe0);
  t_handled = true;
  t_handled_rax = rax;
  if (InTranslatedCode(rip)) {
    ++g_stopped_at_check;
    if (rax != rcx || r8 != kSpinMark) ++g_lost_registers;
  }
  void* const self = reinterpret_cast<void*>(Call("scePthreadSelf", api.self));
  if (t_self && self != t_self) ++g_wrong_thread;
  if (t_role >= 0) g_acked[t_role] = 1;
  ++g_handled;
  ++g_acks;
  SemaSignal(g_suspend, 1);
  uint64_t bits = 0;
  Call("sceKernelWaitEventFlag", api.flag_wait, Address(g_resume_event), 1, 1, Address(&bits), 0);
  SemaSignal(g_resume, 1);
}
// A thread that no longer exists is not counted, and the wait has no timeout. The number of stopped threads, -1 on an error.
int StopWorld() {
  g_collecting = true;
  g_acks = 0;
  for (auto& acked : g_acked) acked = 0;
  int raised = 0;
  for (int i = 0; i < g_participant_count; ++i)
    if (!Call32("sceKernelRaiseException", api.raise, Address(g_participants[i]), kSigusr1)) ++raised;
  g_raised += static_cast<uint64_t>(raised);
  g_expected = raised;
  const int32_t error =
    raised ? Call32("sceKernelWaitSema", api.sema_wait, g_suspend, static_cast<uint64_t>(raised), 0) : 0;
  g_collecting = false;
  return error ? -1 : raised;
}
bool ResumeWorld(int stopped) {
  Call("sceKernelSetEventFlag", api.flag_set, Address(g_resume_event), 1);
  const int32_t error =
    stopped ? Call32("sceKernelWaitSema", api.sema_wait, g_resume, static_cast<uint64_t>(stopped), 0) : 0;
  Call("sceKernelClearEventFlag", api.flag_clear, Address(g_resume_event), 0);
  return !error;
}
void Register(void* handle) { g_participants[g_participant_count++] = handle; }
void Unregister(const void* handle) {
  for (int i = 0; i < g_participant_count; ++i)
    if (g_participants[i] == handle) {
      g_participants[i] = g_participants[--g_participant_count];
      return;
    }
}

// ---- The game's threads ----

std::atomic<bool> g_hold {true}, g_quit {false};
std::atomic<int> g_held[kRoles];
std::atomic<int> g_dispatch_waits {0}, g_spin_lock {0};
std::atomic<uint64_t> g_progress[kRoles];
volatile uint32_t g_spin_stop = 0;
volatile uint64_t g_spin_count = 0;
void *g_queue_lock = nullptr, *g_queue_cond = nullptr, *g_rwlock = nullptr, *g_np_sem = nullptr, *g_notify_flag = nullptr;
uint32_t g_timer_work = 0, g_child_work = 0;
std::atomic<void*> g_ended_child {nullptr};
std::atomic<bool> g_park {false}, g_linger {false}, g_lingering {false};
std::atomic<bool> g_parked[kRoles];
constexpr uint64_t kBoundedSpin = 1000000;

// Holds a lock others spin on and the mutex of a condition another thread waits for, as it blocks.
void Timer(bool hold) {
  while (hold && !g_dispatch_waits && !g_quit) Sleep(1000);
  Lock(&g_queue_lock);
  g_spin_lock = 1;
  g_held[kTimer] = 1;
  SemaWait(g_timer_work, hold ? 0 : 1000);
  g_spin_lock = 0;
  Unlock(&g_queue_lock);
  Sleep(200);
}
void Notifications(bool hold) {
  uint32_t usec = 1000;
  uint64_t bits = 0;
  g_held[kNotifications] = 1;
  Call("sceKernelWaitEventFlag", api.flag_wait, Address(g_notify_flag), 1, 0x21, Address(&bits), hold ? 0 : Address(&usec));
}
void Dispatch(bool hold) {
  Lock(&g_queue_lock);
  g_dispatch_waits = 1;
  g_held[kDispatch] = 1;
  if (!hold) Call("scePthreadCondTimedwait", api.cond_timedwait, Address(&g_queue_cond), Address(&g_queue_lock), 1000);
  while (hold && g_hold && !g_quit) Call("scePthreadCondWait", api.cond_wait, Address(&g_queue_cond), Address(&g_queue_lock));
  Unlock(&g_queue_lock);
}
void Process(bool) {
  g_held[kProcess] = 1;
  Lock(&g_gc_lock);
  Unlock(&g_gc_lock);
  Sleep(100);
}
void Requests(bool) {
  g_held[kRequests] = 1;
  if (!Call32("scePthreadRwlockWrlock", api.rw_write, Address(&g_rwlock))) Call("scePthreadRwlockUnlock", api.rw_unlock, Address(&g_rwlock));
  Sleep(100);
}
void Np(bool hold) {
  g_held[kNp] = 1;
  if (hold) Call("scePthreadSemWait", api.psem_wait, Address(&g_np_sem));
  else Call("scePthreadSemTimedwait", api.psem_timedwait, Address(&g_np_sem), 1000);
}
// Registers with the collector and leaves it, as threads that attach to IL2CPP do.
void* PreloadChild(void* hold) {
  if (hold) {
    SemaWait(g_child_work);
    return nullptr;
  }
  t_self = reinterpret_cast<void*>(Call("scePthreadSelf", api.self));
  Lock(&g_gc_lock);
  Register(t_self);
  Unlock(&g_gc_lock);
  for (int i = 0; i < 20; ++i) Call("scePthreadYield", api.yield);
  Lock(&g_gc_lock);
  Unregister(t_self);
  Unlock(&g_gc_lock);
  return nullptr;
}
void Preload(bool hold) {
  void* const child = Start(PreloadChild, hold ? &g_hold : nullptr, "Preload child");
  g_held[kPreload] = 1;
  if (child && Join(child)) g_ended_child = child;
}
void Worker3(bool hold) {
  g_held[kWorker3] = 1;
  Sleep(hold ? 50000 : 1000);
}
constexpr uint64_t kResult = 0x7e57000000000000;
uint64_t HostUnrecorded(uint64_t usec, uint64_t number) {
  Pause(usec);
  return kResult + number;
}
// The collector's handler scans the registers: the result of the call it interrupts must already be there.
void Worker1(bool) {
  static thread_local uint64_t number = 0;
  g_held[kWorker1] = 1;
  t_handled = false;
  const uint64_t result = Call("sceSomethingNative", reinterpret_cast<uintptr_t>(&HostUnrecorded), 1000, ++number);
  if (result != kResult + number || (t_handled && t_handled_rax != result)) ++g_lost_results;
}
void Finalizer(bool hold) {
  g_held[kFinalizer] = 1;
  if (!hold && g_linger) {
    g_lingering = true;
    while (!g_park && !g_quit) Call("scePthreadYield", api.yield);
  }
  while ((g_spin_lock || (hold && g_hold)) && !g_quit) Call("scePthreadYield", api.yield);
  Sleep(100);
}
// The missing participant: translated code that calls nothing.
void Worker0(bool hold) {
  g_held[kWorker0] = 1;
  if (!translated_spin(t_host.interrupt.page, &g_spin_stop, &g_spin_count, hold ? UINT64_MAX : kBoundedSpin)) ++g_lost_registers;
  Call("scePthreadSelf", api.self);
}

void* RoleMain(void* argument) {
  static void (*const kBodies[kRoles])(bool) = {Timer, Notifications, Dispatch, Process, Requests, Np,
                                                Preload, Worker3, Worker1, Finalizer, Worker0};
  const int role = static_cast<int>(reinterpret_cast<intptr_t>(argument));
  t_self = reinterpret_cast<void*>(Call("scePthreadSelf", api.self));
  t_role = role;
  while (!g_quit) {
    if (g_park) {
      g_parked[role] = true;
      while (g_park && !g_quit) Sleep(1000);
    }
    kBodies[role](g_hold);
    ++g_progress[role];
  }
  return nullptr;
}

// ---- The test ----

std::atomic<const char*> g_step {"start"};
std::atomic<uint64_t> g_deadline {0};
void Step(const char* name, uint64_t limit_ms) {
  g_step = name;
  g_deadline = NowMs() + limit_ms;
}
void PrintAcknowledgements() {
  printf("%d of %d threads acknowledged the stop; missing:", g_acks.load(), g_expected.load());
  for (int i = 0; i < kRoles; ++i)
    if (!g_acked[i]) printf(" '%s'", kNames[i]);
  if (!g_collecting) printf(" (no stop is waiting: counts of the last one)");
  printf("\n");
}

// ---- Where each role is while the game's threads are held ----

bool ThreadRow(int role, RuntimeWaitingThread& found) {
  RuntimeWaitingThread rows[32];
  uintptr_t words[32];
  const size_t count = runtime_thread_waiting(rows, 32, 0, words, 1);
  for (size_t i = 0; i < count; ++i)
    if (!strcmp(rows[i].name, kNames[role])) {
      found = rows[i];
      return true;
    }
  return false;
}
bool WaitsAt(int role, const char* point) {
  RuntimeWaitingThread row {};
  return ThreadRow(role, row) && row.point && !strcmp(row.point, point);
}

// The wait a role cannot leave until the test releases it; the others keep running in their held pass.
const char* const kHeldWait[kRoles] = {"semaphore wait", "event flag wait", "condition wait", nullptr, nullptr,
                                       "POSIX semaphore wait", "join", nullptr, nullptr, nullptr, nullptr};

struct Stage {
  const char* name;
  bool (*ready)(int role);
  const char* (*expects)(int role);
};

const Stage kPassesEnded {"the earlier passes end", [](int role) -> bool { return g_parked[role]; },
                          [](int) -> const char* { return "the end of its pass"; }};

const Stage kHeldPositions {
  "the held positions",
  [](int role) -> bool {
    if (!g_held[role]) return false;
    if (role == kWorker0) return g_spin_count > kBoundedSpin;
    // A mutated wait slice wakes the condition waiter early, to the mutex the timer thread keeps.
    if (role == kDispatch && WaitsAt(role, "mutex lock")) return true;
    return !kHeldWait[role] || WaitsAt(role, kHeldWait[role]);
  },
  [](int role) -> const char* {
    if (role == kWorker0) return "spinning in translated code";
    return kHeldWait[role] ? kHeldWait[role] : "its held pass";
  }};

const Stage kBehindMain {
  "the waits behind the main thread's locks",
  [](int role) -> bool {
    if (role == kProcess) return WaitsAt(role, "mutex lock");
    return role != kRequests || WaitsAt(role, "rwlock write lock");
  },
  [](int role) -> const char* {
    if (role == kProcess) return "mutex lock";
    return role == kRequests ? "rwlock write lock" : "nothing more";
  }};

std::atomic<const Stage*> g_stage {nullptr};
std::atomic<int> g_hold_cycle {0};

void PrintReadiness(const Stage& stage) {
  bool ready[kRoles];
  int count = 0;
  for (int i = 0; i < kRoles; ++i) {
    ready[i] = stage.ready(i);
    count += ready[i];
  }
  printf("hold %d, %s: %d of %d threads ready; not ready:", g_hold_cycle.load(), stage.name, count, kRoles);
  for (int i = 0; i < kRoles; ++i) {
    if (ready[i]) continue;
    RuntimeWaitingThread row {};
    const bool listed = ThreadRow(i, row);
    printf(" '%s' (expected %s, observed %s, %s, %llu passes ended, signals: %s)", kNames[i], stage.expects(i),
           listed && row.point ? row.point : "no wait", g_held[i] ? "counted" : "not counted",
           static_cast<unsigned long long>(g_progress[i].load()), listed && row.signals[0] ? row.signals : "none");
  }
  printf("\n");
}
// Ends the process with a verdict when a step hangs, which is how a broken handshake shows.
void* Watchdog(void*) {
  for (;;) {
    Pause(5000);
    if (NowMs() < g_deadline) continue;
    pthread_mutex_lock(&g_print);
    printf("  [fail] %s: ", g_step.load());
    if (const Stage* const stage = g_stage) PrintReadiness(*stage);
    else PrintAcknowledgements();
    runtime_thread_diag_dump();
    runtime_sema_diag_dump();
    fflush(stdout);
    _Exit(1);
  }
}

struct Snapshot {
  uint64_t values[kRoles + 1];
  Snapshot() {
    for (int i = 0; i < kRoles; ++i) values[i] = g_progress[i];
    values[kRoles] = g_spin_count;
  }
  bool operator==(const Snapshot& other) const { return !memcmp(values, other.values, sizeof(values)); }
};
bool Frozen(uint64_t usec) {
  const Snapshot before;
  Pause(usec);
  return before == Snapshot();
}
template<typename Condition>
bool Within(uint64_t limit_ms, Condition condition) {
  const uint64_t end = NowMs() + limit_ms;
  while (!condition()) {
    if (NowMs() >= end) return false;
    Pause(1000);
  }
  return true;
}
std::string Captured(void (*print)(void)) {
  char* text = nullptr;
  size_t size = 0;
  FILE* const memory = open_memstream(&text, &size);
  pthread_mutex_lock(&g_print);
  fflush(stdout);
  FILE* const screen = stdout;
  stdout = memory;
  print();
  stdout = screen;
  pthread_mutex_unlock(&g_print);
  fclose(memory);
  std::string result(text ? text : "", size);
  free(text);
  return result;
}

std::atomic<uint64_t> g_released_ms {0};
uint64_t g_main_code = 0;

// While the main thread waits for eleven acknowledgements and ten threads gave theirs. Only the interruption of translated
// code is off here; each other delivery point has a mutated copy of its own.
void* ObserveHeldStop(void*) {
  Within(2000, [] { return g_acks >= kRoles - 1; });
  Pause(1200000);
  bool others = true;
  for (int i = 0; i < kRoles; ++i) others = others && (i == kWorker0 || g_acked[i]);
  const bool reproduced = g_expected == kRoles && g_acks == kRoles - 1 && others && !g_acked[kWorker0];
  Check("without the interruption: 11 threads are signalled, 10 acknowledge and the one in translated code without a host call does not",
        reproduced);
  if (!reproduced) PrintAcknowledgements();
  Check("the collector keeps waiting at 10 of 11: nothing releases it early", !g_released_ms);
  const uint64_t spinning = g_spin_count;
  Pause(20000);
  Check("the missing thread keeps running while the main thread waits", g_spin_count != spinning);

  static RuntimeWaitingThread rows[16];
  static uintptr_t words[16 * 64];
  const size_t count = runtime_thread_waiting(rows, 16, 500, words, 64);
  Check("the stall report lists the main thread, the missing thread and the ten stopped ones", count >= 12);
  const RuntimeWaitingThread &collector = rows[0], &missing = rows[1];
  Check("the main thread is the first row, with the semaphore's name and what it needs",
        !strcmp(collector.name, "main") && collector.point && !strcmp(collector.point, "semaphore wait") &&
          !strcmp(collector.object_name, "SuspendSemaphore") && collector.need == kRoles);
  Check("the main thread's guest stack is copied from its guest stack pointer, the caller first",
        collector.stack_words > 0 && !collector.no_stack && words[0] == g_main_code);
  Check("the thread that did not take the signal is the second row, outside a host call",
        !strcmp(missing.name, kNames[kWorker0]) && !missing.point && strstr(missing.signals, "signal 30 not taken") &&
          missing.host_calls > 0 && !missing.in_host_call);
  int handling = 0;
  for (size_t i = 2; i < count; ++i)
    handling += strstr(rows[i].signals, "in the handler of signal 30") && !strcmp(rows[i].object_name, "resumeEvent");
  Check("the ten stopped threads are shown in the handler, waiting for the resume event", handling == kRoles - 1);
  uintptr_t address = 0;
  Check("a thread in translated code is located without stopping it", Within(1000, [&] {
          runtime_thread_locate(missing.id);
          Pause(2000);
          runtime_thread_host_calls(missing.id, &address);
          return InTranslatedCode(address);
        }));
  const std::string semaphores = Captured(runtime_sema_diag_dump);
  Check("the semaphore report names the semaphore, its counts and who signalled it",
        semaphores.find("'SuspendSemaphore': count 10/256, 1 waiting, first needs 11") != std::string::npos &&
          semaphores.find("signalled by '") != std::string::npos && semaphores.find("'GC Finalizer'") != std::string::npos);
  const std::string threads = Captured(runtime_thread_diag_dump);
  Check("the thread report counts the handlers and the signal not taken",
        threads.find("10 threads in a handler, 1 have not taken one") != std::string::npos);

  Step("the held stop with the fix", 5000);
  const uint64_t start = NowMs();
  g_interrupts = true;
  Check("with the fix the eleventh thread stops at a check and the collector goes on",
        Within(2000, [] { return g_released_ms != 0; }) && g_released_ms - start < 1000);
  return nullptr;
}

void Await(const Stage& stage) {
  g_stage = &stage;
  for (;;) {
    int ready = 0;
    for (int i = 0; i < kRoles; ++i) ready += stage.ready(i);
    if (ready == kRoles) break;
    Pause(1000);
  }
  g_stage = nullptr;
}
void EnterHold() {
  ++g_hold_cycle;
  for (auto& held : g_held) held = 0;
  g_dispatch_waits = 0;
  g_hold = true;
}
// A pass begun before the switch could count itself and then wait for the lock a held thread keeps, so every
// role ends its pass first.
void RestartHold() {
  g_linger = true;
  Check("a thread is still in its earlier pass when the next hold is asked for",
        Within(2000, [] { return g_lingering.load(); }));
  for (auto& parked : g_parked) parked = false;
  g_park = true;
  Await(kPassesEnded);
  g_linger = false;
  EnterHold();
  g_park = false;
}
void AwaitHeld() {
  Await(kHeldPositions);
  // The condition waiter wakes to a mutex whose owner is blocked.
  Call("scePthreadCondBroadcast", api.cond_broadcast, Address(&g_queue_cond));
  Lock(&g_gc_lock);
  Call("scePthreadRwlockRdlock", api.rw_read, Address(&g_rwlock));
  Await(kBehindMain);
  // A mutated waiter takes that mutex without recording the wait, or never wakes: the stop that follows judges it.
  Within(1000, [] { return WaitsAt(kDispatch, "mutex lock"); });
}
bool AllProgress(uint64_t limit_ms) {
  const Snapshot before;
  return Within(limit_ms, [&before] {
    for (int i = 0; i < kRoles; ++i)
      if (g_progress[i] < before.values[i] + 3) return false;
    return true;
  });
}

void TestHeldStop() {
  g_interrupts = false;
  Step("the held stop without the fix", 8000);
  pthread_t observer;
  pthread_create(&observer, nullptr, ObserveHeldStop, nullptr);
  int stopped = StopWorld();
  g_released_ms = NowMs();
  Check("the eleventh acknowledgement releases the collector", stopped == kRoles && g_acks == kRoles && g_acked[kWorker0]);
  Check("no thread runs while the world is stopped", Frozen(50000));
  Check("every stopped thread acknowledges the resume", ResumeWorld(stopped));
  pthread_join(observer, nullptr);

  // The woken condition waiter still waits for its mutex, whose owner stays blocked and gets stopped too.
  bool ok = true;
  for (int i = 0; i < 2; ++i) {
    Pause(30000);
    Step("a stop while a woken condition waiter cannot take its mutex back", 5000);
    stopped = StopWorld();
    ok = ok && stopped == kRoles && Frozen(5000) && ResumeWorld(stopped);
  }
  Check("the held threads stop and resume again, a condition waiter whose mutex is held included", ok);

  Step("the held threads are released", 15000);
  g_hold = false;
  SemaSignal(g_timer_work, 1);
  SemaSignal(g_child_work, 1);
  Call("sceKernelSetEventFlag", api.flag_set, Address(g_notify_flag), 1);
  Call("scePthreadCondBroadcast", api.cond_broadcast, Address(&g_queue_cond));
  Call("scePthreadSemPost", api.psem_post, Address(&g_np_sem));
  Call("scePthreadRwlockUnlock", api.rw_unlock, Address(&g_rwlock));
  Unlock(&g_gc_lock);
  g_spin_stop = 1;
  Within(5000, [] { return g_progress[kWorker0] > 0; });
  g_spin_stop = 0;
  Call("sceKernelClearEventFlag", api.flag_clear, Address(g_notify_flag), 0);
  Check("every thread makes progress again after the stops", AllProgress(10000));
}

void TestCycles() {
  bool stopped_all = true, frozen = true, resumed = true;
  unsigned seed = 7;
  for (int i = 0; i < 200; ++i) {
    Step("repeated stops", 10000);
    Lock(&g_gc_lock);
    const int stopped = StopWorld();
    stopped_all = stopped_all && stopped == g_participant_count && g_acks == stopped;
    frozen = frozen && Frozen(200);
    resumed = resumed && ResumeWorld(stopped);
    Unlock(&g_gc_lock);
    Pause(static_cast<uint64_t>(rand_r(&seed) % 1500));
  }
  Check("200 stops with threads waiting, running, being created and ending: every registered thread stops", stopped_all);
  Check("no thread runs in any of them", frozen);
  Check("every one of them resumes", resumed);
  Check("a thread was stopped inside translated code with its registers intact", g_stopped_at_check > 0 && !g_lost_registers);
  Check("a call's result is in the registers the handler scans and survives it", !g_lost_results);
  Check("every thread still makes progress", AllProgress(10000));
}

struct Extra {
  std::atomic<int> ready {0}, go {0}, done {0}, quit {0};
  int32_t result = 0;
  uint64_t elapsed_ms = 0;
};
void AwaitQuit(const Extra& extra) {
  while (!extra.quit && !g_quit) Call("scePthreadYield", api.yield);
}
void* MaskedThread(void* argument) {
  auto& extra = *static_cast<Extra*>(argument);
  const uint32_t set[4] = {1u << (kSigusr1 - 1), 0, 0, 0};
  Call("pthread_sigmask", api.sigmask, 1, Address(set), 0);
  extra.ready = 1;
  while (!extra.go) Pause(1000);
  Pause(100000);
  extra.done = 1;
  Call("pthread_sigmask", api.sigmask, 2, Address(set), 0);
  AwaitQuit(extra);
  return nullptr;
}
uint64_t HostLongCall(Extra* extra) {
  extra->ready = 1;
  while (!extra->go) Pause(1000);
  Pause(300000);
  extra->done = 1;
  return 0;
}
void* NativeThread(void* argument) {
  Call("sceSomethingLong", reinterpret_cast<uintptr_t>(&HostLongCall), Address(argument));
  AwaitQuit(*static_cast<Extra*>(argument));
  return nullptr;
}
uint32_t g_never = 0;
void* DeadlineThread(void* argument) {
  auto& extra = *static_cast<Extra*>(argument);
  extra.ready = 1;
  const uint64_t start = NowMs();
  extra.result = SemaWait(g_never, 200000);
  extra.elapsed_ms = NowMs() - start;
  extra.done = 1;
  AwaitQuit(extra);
  return nullptr;
}
void *g_timed_lock = nullptr, *g_timed_cond = nullptr;
// One call, as the game makes it: a wait that returns early would start its relative timeout again.
void* ConditionThread(void* argument) {
  auto& extra = *static_cast<Extra*>(argument);
  Lock(&g_timed_lock);
  extra.ready = 1;
  const uint64_t start = NowMs();
  extra.result = Call32("scePthreadCondTimedwait", api.cond_timedwait, Address(&g_timed_cond), Address(&g_timed_lock),
                        extra.go ? 5000000 : 200000);
  extra.elapsed_ms = NowMs() - start;
  Unlock(&g_timed_lock);
  extra.done = 1;
  AwaitQuit(extra);
  return nullptr;
}
void* QuickThread(void* argument) {
  AwaitQuit(*static_cast<Extra*>(argument));
  return nullptr;
}

// The stop that must wait for `entry` to become able to take its signal.
bool StopWaitsFor(GuestEntry entry, const char* name, uint64_t least_ms) {
  Extra extra;
  void* const thread = Start(entry, &extra, name);
  if (!thread || !Within(2000, [&extra] { return extra.ready != 0; })) return false;
  Lock(&g_gc_lock);
  Register(thread);
  const uint64_t start = NowMs();
  extra.go = 1;
  const int stopped = StopWorld();
  const bool ok = stopped == g_participant_count && extra.done && NowMs() - start >= least_ms && ResumeWorld(stopped);
  Unregister(thread);
  Unlock(&g_gc_lock);
  extra.quit = 1;
  return Join(thread) && ok;
}

// A 200 ms wait under one stop after another.
bool EndsAtDeadline(GuestEntry entry) {
  Extra extra;
  void* const waiter = Start(entry, &extra, "deadline");
  if (!waiter) return false;
  Lock(&g_gc_lock);
  Register(waiter);
  Unlock(&g_gc_lock);
  while (!extra.done) {
    Lock(&g_gc_lock);
    ResumeWorld(StopWorld());
    Unlock(&g_gc_lock);
    Pause(1000);
  }
  Lock(&g_gc_lock);
  Unregister(waiter);
  Unlock(&g_gc_lock);
  extra.quit = 1;
  return Join(waiter) && extra.result == Error(60) && extra.elapsed_ms >= 195 && extra.elapsed_ms < 600;
}

void TestThreadStates() {
  Step("a masked signal", 10000);
  Check("a masked signal is taken when the thread unmasks it, and the collector waits for that",
        StopWaitsFor(MaskedThread, "masked", 90));
  Step("a native call", 10000);
  Check("a thread inside a native call is waited for and stops when the call returns", StopWaitsFor(NativeThread, "native", 250));

  Step("a signal right after the creation", 20000);
  bool ok = true;
  for (int i = 0; i < 30 && ok; ++i) {
    Extra extra;
    Lock(&g_gc_lock);
    void* const thread = Start(QuickThread, &extra, "quick");
    if (thread) Register(thread);
    const int stopped = StopWorld();
    ok = thread && stopped == g_participant_count && ResumeWorld(stopped);
    if (thread) Unregister(thread);
    Unlock(&g_gc_lock);
    extra.quit = 1;
    ok = ok && Join(thread);
  }
  Check("a thread signalled as soon as it exists is stopped", ok);

  Step("an ended thread", 10000);
  Lock(&g_gc_lock);
  void* const ended = g_ended_child;
  Register(ended);
  const int stopped = StopWorld();
  Check("a registered thread that ended is refused and not waited for",
        ended && stopped == g_participant_count - 1 && ResumeWorld(stopped));
  Unregister(ended);
  Unlock(&g_gc_lock);

  Step("stops during a timed wait", 10000);
  Check("a timed wait interrupted by many stops still ends at its deadline, as a timeout", EndsAtDeadline(DeadlineThread));
  Step("stops during a timed condition wait", 10000);
  Check("a timed condition wait interrupted by many stops still ends at its deadline, as a timeout", EndsAtDeadline(ConditionThread));

  Step("a wake of a timed condition wait", 10000);
  Extra extra;
  extra.go = 1;
  void* const waiter = Start(ConditionThread, &extra, "woken");
  Within(2000, [&extra] { return extra.ready != 0; });
  Pause(120000); // more than one wait slice
  const bool waits = !extra.done;
  Lock(&g_timed_lock);
  Call("scePthreadCondBroadcast", api.cond_broadcast, Address(&g_timed_cond));
  Unlock(&g_timed_lock);
  Within(2000, [&extra] { return extra.done != 0; });
  Check("a condition wait returns when it is woken, not when a slice of it ends", waits && extra.done && !extra.result);
  extra.quit = 1;
  Join(waiter);
}

// An initializer another thread runs, which the stop finds blocked: the thread waiting for it must stop as well.
uint64_t g_guard = 0;
int32_t g_once = 0;
uint32_t g_init_work = 0;
std::atomic<int> g_started {0}, g_guard_runs {0}, g_once_runs {0}, g_once_errors {0};
void* GuardThread(void*) {
  if (Call32("__cxa_guard_acquire", reinterpret_cast<uintptr_t>(&test_guard_acquire), Address(&g_guard))) {
    ++g_started;
    SemaWait(g_init_work);
    ++g_guard_runs;
    Call("__cxa_guard_release", reinterpret_cast<uintptr_t>(&test_guard_release), Address(&g_guard));
  }
  return nullptr;
}
void OnceRoutine() {
  ++g_started;
  SemaWait(g_init_work);
  ++g_once_runs;
}
void* OnceThread(void*) {
  if (Call32("scePthreadOnce", reinterpret_cast<uintptr_t>(&test_once), Address(&g_once), reinterpret_cast<uint64_t>(&OnceRoutine)))
    ++g_once_errors;
  return nullptr;
}
void TestInitializers() {
  Step("the initializers start", 10000);
  void* threads[4] = {Start(GuardThread, nullptr, "guard owner"), Start(OnceThread, nullptr, "once owner"), nullptr, nullptr};
  Within(2000, [] { return g_started == 2; });
  threads[2] = Start(GuardThread, nullptr, "guard waiter");
  threads[3] = Start(OnceThread, nullptr, "once waiter");
  Pause(50000);
  Lock(&g_gc_lock);
  for (void* thread : threads) Register(thread);
  Step("a stop while threads wait for another thread's initializer", 5000);
  const int stopped = StopWorld();
  Check("threads waiting for a static initializer or a once routine stop with the thread that runs it",
        stopped == g_participant_count && ResumeWorld(stopped));
  for (void* thread : threads) Unregister(thread);
  Unlock(&g_gc_lock);
  SemaSignal(g_init_work, 2);
  bool joined = true;
  for (void* thread : threads) joined = Join(thread) && joined;
  Check("each initializer runs once and its waiters go on", joined && g_guard_runs == 1 && g_once_runs == 1 && !g_once_errors);
}

void TestChecks() {
  Step("the checks", 5000);
  guest_interrupt::Thread& thread = t_host.interrupt;
  const uint32_t stop = 1;
  uint64_t count = 0;
  const bool at_check = guest_interrupt::AtCheck(thread, SIGRTMIN + 1, 0);
  translator_store(thread.page);
  Check("the translator's own store passes over the armed page, which stays armed", !at_check && thread.armed);
  Check("translated code stops there once and goes on with the store done",
        translated_spin(thread.page, &stop, &count, 1) == 1 && count == 1 && !thread.armed);
}

void* CancelHeldStop(void*) {
  Within(2000, [] { return g_acks >= kRoles - 1; });
  Pause(300000);
  g_quit = true;
  g_cancelled = 1;
  runtime_umtx_cancel_all();
  Pause(100000); // the spinning thread left its loop only because the game ended
  g_spin_stop = 1;
  return nullptr;
}
void TestExitDuringStop() {
  Step("the threads reach their waits", 10000);
  RestartHold();
  AwaitHeld();
  g_interrupts = false;
  Step("the exit during a stop", 10000);
  pthread_t exit_request;
  pthread_create(&exit_request, nullptr, CancelHeldStop, nullptr);
  const int stopped = StopWorld();
  Check("closing the game during a stop that cannot finish ends the collector's wait with an error", stopped == -1 && g_acks == kRoles - 1);
  size_t created = 0, exited = 0, active = 1;
  Within(5000, [&] {
    runtime_thread_counts(&created, &exited, &active);
    return active == 0;
  });
  Check("every guest thread leaves", active == 0 && created > 0 && exited == created);
  pthread_join(exit_request, nullptr);
}

void GuestMain() {
  const GuestCode code(g_main_code);
  Call("sceKernelCreateEventFlag", api.flag_create, Address(&g_resume_event), Address("resumeEvent"), 0x21, 0, 0);
  Call("sceKernelCreateSema", api.sema_create, Address(&g_suspend), Address("SuspendSemaphore"), 0, 0, 256);
  Call("sceKernelCreateSema", api.sema_create, Address(&g_resume), Address("ResumeSemaphore"), 0, 0, 256);
  for (uint32_t* id : {&g_timer_work, &g_child_work, &g_never, &g_init_work})
    Call("sceKernelCreateSema", api.sema_create, Address(id), Address("work"), 0, 0, 256);
  Call("sceKernelCreateEventFlag", api.flag_create, Address(&g_notify_flag), Address("notify"), 0x21, 0, 0);
  Call("scePthreadMutexInit", api.mutex_init, Address(&g_gc_lock), 0, 0);
  Call("scePthreadMutexInit", api.mutex_init, Address(&g_queue_lock), 0, 0);
  Call("scePthreadCondInit", api.cond_init, Address(&g_queue_cond), 0, 0);
  Call("scePthreadMutexInit", api.mutex_init, Address(&g_timed_lock), 0, 0);
  Call("scePthreadCondInit", api.cond_init, Address(&g_timed_cond), 0, 0);
  Call("scePthreadRwlockInit", api.rw_init, Address(&g_rwlock), 0, 0);
  Call("scePthreadSemInit", api.psem_init, Address(&g_np_sem), 0, 0, 0);
  Check("the collector's semaphores are the first two, as in the game", g_suspend == 1 && g_resume == 2);
  Check("the suspend handler is installed",
        !Call32("sceKernelInstallExceptionHandler", api.install, kSigusr1, reinterpret_cast<uint64_t>(&SuspendHandler)));

  Step("the threads reach their waits", 10000);
  EnterHold();
  bool started = true;
  Lock(&g_gc_lock);
  for (int i = 0; i < kRoles; ++i) {
    void* const thread = Start(RoleMain, reinterpret_cast<void*>(static_cast<intptr_t>(i)), kNames[i]);
    started = started && thread;
    Register(thread);
  }
  Unlock(&g_gc_lock);
  Check("the eleven threads of the report start", started);
  AwaitHeld();
  TestHeldStop();
  TestCycles();
  TestThreadStates();
  TestInitializers();
  TestChecks();

  const int32_t busy = Error(16);
  Check("no acknowledgement is left over or invented: both semaphores are empty and every signal ran one handler",
        Call32("sceKernelPollSema", api.sema_poll, g_suspend, 1) == busy && Call32("sceKernelPollSema", api.sema_poll, g_resume, 1) == busy &&
          g_handled == g_raised);
  Check("every handler ran on the thread that was signalled", !g_wrong_thread);
  TestExitDuringStop();
}

} // namespace

int main() {
  uint64_t stack[512] = {};
  struct sigaction action {};
  action.sa_sigaction = OnFault;
  action.sa_flags = SA_SIGINFO;
  sigemptyset(&action.sa_mask);
  sigaction(SIGSEGV, &action, nullptr);

  if (!ResolveApi()) {
    printf("  [fail] a kernel function of the test does not resolve\n");
    return 1;
  }
  runtime_thread_attach_main();
  runtime_thread_track_waits(1);
  t_host.stack = stack + 512;
  g_main_code = reinterpret_cast<uint64_t>(&GuestMain);
  Step("start", 10000);
  pthread_t watchdog;
  pthread_create(&watchdog, nullptr, Watchdog, nullptr);
  GuestMain();
  printf("translated GC stop tests: %d checks, %d failed\n", g_checks, g_failures);
  fflush(stdout);
  _Exit(g_failures ? 1 : 0);
}
