// Guest loops without a host call are stopped on the real FEXCore (tools/test_android_fex.ps1, connected ARM64 device): the
// production guest_cpu_interrupt with a stand-in for the signal layer, one pending signal that is sent again every
// millisecond. The stopped thread's registers, its frozen progress and what it computes afterwards are checked.
#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <initializer_list>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>

#include "guest_start.h"

namespace {

int g_checks, g_failures;
void Check(const char* loop, const char* what, bool ok) {
  ++g_checks;
  if (ok) return;
  ++g_failures;
  printf("  [fail] %s: %s\n", loop, what);
}

uint64_t NowNs() {
  timespec now {};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return static_cast<uint64_t>(now.tv_sec) * 1000000000 + static_cast<uint64_t>(now.tv_nsec);
}
void Pause(long ns) {
  const timespec time {0, ns};
  nanosleep(&time, nullptr);
}
template<typename Condition>
bool Within(uint64_t ms, Condition condition) {
  const uint64_t end = NowNs() + ms * 1000000;
  while (!condition()) {
    if (NowNs() >= end) return false;
    Pause(1000000);
  }
  return true;
}

constexpr uint64_t kMark = 0x5350415254413031;
constexpr int kSignal = 40; // below bionic's own use of the real-time signals
constexpr int kRounds = 100;

// rdi: stop when not 0, rsi: progress, rdx: kMark. Counts in rax and copies it to rcx, so that they are equal wherever the
// loop may be stopped; returns 0 when r8 and xmm1 still hold the mark.
#define LOOP_START 0x31, 0xc0, 0x31, 0xc9, 0x49, 0x89, 0xd0, 0x66, 0x48, 0x0f, 0x6e, 0xca
#define LOOP_TURN 0x48, 0xff, 0xc0, 0x48, 0x89, 0xc1, 0x48, 0x89, 0x06
#define LOOP_TEST 0x83, 0x3f, 0x00
#define LOOP_END 0x66, 0x48, 0x0f, 0x7e, 0xc8, 0x48, 0x31, 0xd0, 0x49, 0x31, 0xd0, 0x4c, 0x09, 0xc0, 0xc3
constexpr uint64_t kLoopOffset = 12;
constexpr uint8_t kConditional[] = {LOOP_START, LOOP_TURN, LOOP_TEST, 0x74, 0xf2, LOOP_END};
constexpr uint8_t kPause[] = {LOOP_START, LOOP_TURN, 0xf3, 0x90, LOOP_TEST, 0x74, 0xf0, LOOP_END};
constexpr uint8_t kUnconditional[] = {LOOP_START, LOOP_TURN, LOOP_TEST, 0x75, 0x02, 0xeb, 0xf0, LOOP_END};

uint8_t* g_code;
size_t g_code_used;
uintptr_t Place(const uint8_t* code, size_t size) {
  uint8_t* const at = g_code + g_code_used;
  memcpy(at, code, size);
  g_code_used += (size + 63) & ~size_t(63);
  return reinterpret_cast<uintptr_t>(at);
}

std::atomic<bool> g_pending {false}, g_resume {false};
std::atomic<uint32_t> g_acks {0}, g_wrong_place {0}, g_wrong_registers {0};
uintptr_t g_handler, g_loop, g_loop_end;

// What the guest's handler calls: acknowledge, then wait to be resumed.
void HostAcknowledge() {
  ++g_acks;
  while (!g_resume) sched_yield();
}
void Deliver() {
  if (!g_pending.exchange(false)) return;
  GuestContext context;
  if (!guest_context_get(&context)) ++g_wrong_place;
  else if (g_loop) {
    if (context.rip < g_loop || context.rip >= g_loop_end) ++g_wrong_place;
    else if (context.rip >= g_loop + kLoopOffset &&
             (context.gpr[GUEST_RAX] != context.gpr[GUEST_RCX] || context.gpr[GUEST_R8] != kMark)) ++g_wrong_registers;
  }
  guest_call(g_handler, nullptr, 0);
}
void OnSignal(int sig, siginfo_t*, void* context) { guest_cpu_interrupt(sig, context, Deliver); }

struct Job {
  uintptr_t entry;
  volatile uint32_t stop = 0;
  volatile uint64_t progress = 0;
  uint64_t result = 1;
};
void* RunLoop(void* argument) {
  auto& job = *static_cast<Job*>(argument);
  const uint64_t args[] = {reinterpret_cast<uint64_t>(&job.stop), reinterpret_cast<uint64_t>(&job.progress), kMark};
  job.result = guest_call(job.entry, args, 3);
  guest_cpu_thread_exit();
  return nullptr;
}

// False when the thread did not acknowledge within two seconds.
bool Stop(pthread_t thread) {
  const uint32_t acks = g_acks;
  g_resume = false;
  g_pending = true;
  return Within(2000, [&] {
    if (g_acks == acks) pthread_kill(thread, kSignal);
    return g_acks != acks;
  });
}

void TestLoop(const char* name, const uint8_t* code, size_t size) {
  Job job {Place(code, size)};
  g_loop = job.entry;
  g_loop_end = job.entry + size;
  g_wrong_place = g_wrong_registers = 0;
  pthread_t thread;
  if (pthread_create(&thread, nullptr, RunLoop, &job)) {
    Check(name, "the thread starts", false);
    return;
  }
  Check(name, "the loop runs", Within(5000, [&] { return job.progress > 1000; }));
  bool stopped = true, frozen = true, resumed = true;
  for (int i = 0; i < kRounds && stopped && resumed; ++i) {
    stopped = Stop(thread);
    if (!stopped) break;
    const uint64_t before = job.progress;
    Pause(200000);
    frozen = frozen && job.progress == before;
    g_resume = true;
    resumed = Within(2000, [&] { return job.progress > before + 10; });
  }
  g_pending = false;
  g_resume = true;
  Check(name, "translated code without a host call is stopped", stopped);
  Check(name, "a stopped thread does not run", frozen);
  Check(name, "a stopped thread goes on where it was", resumed);
  Check(name, "the handler sees a guest address of the loop", !g_wrong_place);
  Check(name, "the handler sees the guest's registers", !g_wrong_registers);

  const uint64_t start = NowNs(), turns = job.progress;
  Pause(200000000);
  const uint64_t done = job.progress - turns;
  printf("  %s: %.2f ns per turn\n", name, done ? static_cast<double>(NowNs() - start) / static_cast<double>(done) : 0.0);
  job.stop = 1;
  pthread_join(thread, nullptr);
  Check(name, "the registers survive every stop", job.result == 0);
}

std::atomic<uint32_t> g_host_calls {0};
uint64_t HostWork() {
  ++g_host_calls;
  Pause(20000000);
  return kMark;
}
void* RunHostWork(void* argument) {
  auto& job = *static_cast<Job*>(argument);
  job.result = 0;
  while (!job.stop) job.result |= guest_call(job.entry, nullptr, 0) ^ kMark;
  guest_cpu_thread_exit();
  return nullptr;
}
// Calls the host function at `target` and returns its result.
uintptr_t PlaceCall(uintptr_t target) {
  uint8_t code[] = {0x48, 0x83, 0xec, 0x08, 0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xd0, 0x48, 0x83, 0xc4, 0x08, 0xc3};
  memcpy(code + 6, &target, sizeof(target));
  return Place(code, sizeof(code));
}

} // namespace

// Where every host call ends (guest_host_return.h).
extern "C" void runtime_signal_deliver_pending(void) { Deliver(); }

int main() {
  if (!guest_start("Guest interrupt")) return 1;
  void* const code = mmap(nullptr, 65536, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (code == MAP_FAILED) return 1;
  g_code = static_cast<uint8_t*>(code);
  g_handler = PlaceCall(guest_host_function(reinterpret_cast<const void*>(&HostAcknowledge), "HostAcknowledge"));

  struct sigaction action {};
  action.sa_sigaction = OnSignal;
  action.sa_flags = SA_SIGINFO | SA_RESTART;
  sigemptyset(&action.sa_mask);
  sigaction(kSignal, &action, nullptr);

  TestLoop("conditional back-edge", kConditional, sizeof(kConditional));
  TestLoop("spin lock with pause", kPause, sizeof(kPause));
  TestLoop("unconditional back-edge", kUnconditional, sizeof(kUnconditional));

  g_loop = 0;
  Job job {PlaceCall(guest_host_function(reinterpret_cast<const void*>(&HostWork), "HostWork"))};
  pthread_t thread;
  if (pthread_create(&thread, nullptr, RunHostWork, &job)) return 1;
  bool stopped = Within(5000, [] { return g_host_calls != 0; });
  for (int i = 0; i < 20 && stopped; ++i) {
    stopped = Stop(thread);
    g_resume = true;
    Pause(3000000);
  }
  g_pending = false;
  Check("host call", "a thread in a host function is stopped when the function returns", stopped);
  job.stop = 1;
  pthread_join(thread, nullptr);
  Check("host call", "its result survives the stop", job.result == 0);

  printf("guest interrupt: %d checks, %d failed\n", g_checks, g_failures);
  return g_failures != 0;
}
