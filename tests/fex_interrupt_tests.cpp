// Guest threads are stopped on the real FEXCore (tools/test_android_fex.ps1, connected ARM64 device) by the production signal
// layer: runtime_signal.c raises, interrupts and delivers, guest_cpu_fex.cpp stops the translated code. Only the thread
// registry is the test's own. A stop that is not answered is reported with the stage it reached, never waited for.
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <iterator>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

#include "guest_start.h"
#include "runtime.h"

namespace {

int g_checks, g_failures;
void Check(const char* test, const char* what, bool ok) {
  ++g_checks;
  if (ok) return;
  ++g_failures;
  printf("  [fail] %s: %s\n", test, what);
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
double MedianUs(std::vector<uint64_t>& ns) {
  if (ns.empty()) return 0;
  std::sort(ns.begin(), ns.end());
  return static_cast<double>(ns[ns.size() / 2]) / 1000;
}

// ---- Guest code ----

// rdi: stop when not 0, rsi: progress, rdx: kMark. Counts in rax and copies it to rcx, so that they are equal wherever the
// loop may be stopped; returns 0 when r8 and xmm1 still hold the mark.
#define LOOP_START 0x31, 0xc0, 0x31, 0xc9, 0x49, 0x89, 0xd0, 0x66, 0x48, 0x0f, 0x6e, 0xca
#define LOOP_TURN 0x48, 0xff, 0xc0, 0x48, 0x89, 0xc1, 0x48, 0x89, 0x06
#define LOOP_TEST 0x83, 0x3f, 0x00
#define LOOP_END 0x66, 0x48, 0x0f, 0x7e, 0xc8, 0x48, 0x31, 0xd0, 0x49, 0x31, 0xd0, 0x4c, 0x09, 0xc0, 0xc3
constexpr uint64_t kMark = 0x5350415254413031;
constexpr uint64_t kLoopOffset = 12;
constexpr uint8_t kConditional[] = {LOOP_START, LOOP_TURN, LOOP_TEST, 0x74, 0xf2, LOOP_END};
constexpr uint8_t kPause[] = {LOOP_START, LOOP_TURN, 0xf3, 0x90, LOOP_TEST, 0x74, 0xf0, LOOP_END};
constexpr uint8_t kUnconditional[] = {LOOP_START, LOOP_TURN, LOOP_TEST, 0x75, 0x02, 0xeb, 0xf0, LOOP_END};
// Every turn calls a function, the last byte.
constexpr uint8_t kCalls[] = {LOOP_START, LOOP_TURN, 0xe8, 0x14, 0x00, 0x00, 0x00, LOOP_TEST, 0x74, 0xed, LOOP_END, 0xc3};
// lea r9, [rip]; every turn ends in jmp r9.
constexpr uint8_t kIndirect[] = {LOOP_START, 0x4c, 0x8d, 0x0d, 0x00, 0x00, 0x00, 0x00, LOOP_TURN, LOOP_TEST,
                                 0x75, 0x03, 0x41, 0xff, 0xe1, LOOP_END};
// xor r10, r10; stc; then adc rax, 0 with the carry of the previous turn, against a count in r10 that uses no flags.
constexpr uint8_t kCarry[] = {LOOP_START, 0x4d, 0x31, 0xd2, 0xf9,
                              0x48, 0x83, 0xd0, 0x00, 0x48, 0x89, 0xc1, 0x48, 0x89, 0x06, 0x4d, 0x8d, 0x52, 0x01, 0xf9,
                              0x44, 0x8b, 0x0f, 0x41, 0xff, 0xc9, 0x75, 0xe9,
                              0x49, 0x89, 0xc1, 0x4d, 0x29, 0xd1,
                              0x66, 0x48, 0x0f, 0x7e, 0xc8, 0x48, 0x31, 0xd0, 0x49, 0x31, 0xd0, 0x4c, 0x09, 0xc0, 0x4c, 0x09, 0xc8, 0xc3};

struct Loop {
  const char* name;
  const uint8_t* code;
  size_t size;
  uintptr_t entry;
};
Loop g_loops[] = {
  {"conditional back-edge", kConditional, sizeof(kConditional), 0},
  {"spin lock with pause", kPause, sizeof(kPause), 0},
  {"unconditional back-edge", kUnconditional, sizeof(kUnconditional), 0},
  {"linked blocks with a call", kCalls, sizeof(kCalls), 0},
  {"indirect jump", kIndirect, sizeof(kIndirect), 0},
  {"flags across the back-edge", kCarry, sizeof(kCarry), 0},
};

uint8_t* g_code;
size_t g_code_used;
uintptr_t Place(const uint8_t* code, size_t size) {
  uint8_t* const at = g_code + g_code_used;
  memcpy(at, code, size);
  g_code_used += (size + 63) & ~size_t(63);
  return reinterpret_cast<uintptr_t>(at);
}
// Calls the host function at `target` with the arguments it gets and returns its result.
uintptr_t PlaceCall(uintptr_t target) {
  uint8_t code[] = {0x48, 0x83, 0xec, 0x08, 0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xd0, 0x48, 0x83, 0xc4, 0x08, 0xc3};
  memcpy(code + 6, &target, sizeof(target));
  return Place(code, sizeof(code));
}

// ---- Guest threads ----

constexpr int32_t kException = 30; // the one signal sceKernelRaiseException takes
constexpr uint64_t kStopMs = 2000;

struct Job {
  uintptr_t entry = 0;
  size_t size = 0; // of a loop; 0: `entry` calls HostWork
  volatile uint32_t stop = 0;
  volatile uint64_t progress = 0;
  uint64_t result = 1;
  std::atomic<bool> go {true}, left {false}, finished {false};
  std::atomic<uint32_t> acks {0}, wrong_place {0}, wrong_registers {0};
  RuntimeThreadSignals signals {};
  pthread_t host {};
};

pthread_mutex_t g_threads_lock = PTHREAD_MUTEX_INITIALIZER;
std::vector<Job*> g_threads;
thread_local Job* t_job;
thread_local int32_t t_errno;

// A round of stops: a handler acknowledges and waits until the round it was entered in is resumed.
std::atomic<uint32_t> g_round {0}, g_resumed {0};
sem_t g_acknowledged;

uint64_t Register(const uint8_t* ucontext, size_t offset) {
  uint64_t value = 0;
  memcpy(&value, ucontext + offset, sizeof(value));
  return value;
}

// What the guest's exception handler calls with its arguments, a signal and a FreeBSD ucontext.
void HostAcknowledge(uint64_t sig, const uint8_t* ucontext) {
  Job& job = *t_job;
  const uint32_t round = g_round;
  if (sig != static_cast<uint64_t>(kException)) ++job.wrong_place;
  else if (job.size && !job.left) {
    const uint64_t rip = Register(ucontext, 0xe0);
    if (rip < job.entry || rip >= job.entry + job.size) ++job.wrong_place;
    else if (rip >= job.entry + kLoopOffset &&
             (Register(ucontext, 0x78) != Register(ucontext, 0x60) || Register(ucontext, 0x68) != kMark)) ++job.wrong_registers;
  }
  ++job.acks;
  sem_post(&g_acknowledged);
  while (g_resumed < round) sched_yield();
}

std::atomic<uint32_t> g_host_calls {0};
uint64_t HostWork() {
  ++g_host_calls;
  Pause(5000000);
  return kMark;
}

void* RunJob(void* argument) {
  Job& job = *static_cast<Job*>(argument);
  t_job = &job;
  while (!job.go) Pause(100000);
  if (job.size) {
    const uint64_t args[] = {reinterpret_cast<uint64_t>(&job.stop), reinterpret_cast<uint64_t>(&job.progress), kMark};
    job.result = guest_call(job.entry, args, 3);
  } else {
    job.result = 0;
    while (!job.stop) job.result |= guest_call(job.entry, nullptr, 0) ^ kMark;
  }
  job.left = true;
  runtime_signal_deliver_pending();
  guest_cpu_thread_exit();
  pthread_mutex_lock(&g_threads_lock);
  std::erase(g_threads, &job);
  pthread_mutex_unlock(&g_threads_lock);
  job.finished = true;
  return nullptr;
}

bool Start(const char* test, Job& job) {
  while (sem_trywait(&g_acknowledged) == 0) {}
  pthread_mutex_lock(&g_threads_lock);
  const bool started = pthread_create(&job.host, nullptr, RunJob, &job) == 0;
  if (started) g_threads.push_back(&job);
  pthread_mutex_unlock(&g_threads_lock);
  Check(test, "the thread starts", started);
  return started;
}

using RaiseException = int32_t (*)(void* thread, int32_t sig);
using InstallHandler = int32_t (*)(int32_t sig, uintptr_t handler);
RaiseException g_raise;

bool WaitAcknowledged() {
  timespec end {};
  clock_gettime(CLOCK_REALTIME, &end);
  end.tv_sec += static_cast<time_t>(kStopMs / 1000);
  int result;
  do result = sem_timedwait(&g_acknowledged, &end);
  while (result != 0 && errno == EINTR);
  return result == 0;
}
bool Stop(Job& job) {
  ++g_round;
  return g_raise(&job, kException) == 0 && WaitAcknowledged();
}
void Resume() { g_resumed = g_round.load(); }

// Where a thread that did not answer stands.
void Explain(const char* test, Job& job) {
  const uint64_t before = job.progress;
  Pause(100000000);
  const char* stage;
  if (job.finished) stage = "the thread has ended";
  else if (job.left) stage = "the guest code has returned, the thread has not ended";
  else if (!__atomic_load_n(&job.signals.pending[kException - 1], __ATOMIC_ACQUIRE)) stage = "the signal was taken, its handler has not answered";
  else if (!job.size) stage = "the signal is pending in a thread that calls a host function";
  else if (job.progress != before) stage = "the loop runs on: no check in translated code stops it";
  else {
    stage = "the thread stands at a check, where the signal does not reach it";
    Check(test, "a signal that is still pending does not hold the thread", false);
  }
  printf("  %s: stage: %s (progress %llu, acknowledged %u)\n", test, stage, static_cast<unsigned long long>(job.progress),
         job.acks.load());
  runtime_signal_diag_dump();
}

[[noreturn]] void Abandon() {
  printf("guest interrupt: %d checks, %d failed, not finished: a test thread cannot be ended\n", g_checks, g_failures);
  fflush(stdout);
  _exit(1);
}

void End(const char* test, Job& job) {
  job.stop = 1;
  job.go = true;
  Resume();
  const bool ended = Within(5000, [&] { return job.finished.load(); });
  Check(test, "the thread ends (shutdown of the test)", ended);
  if (!ended) {
    Explain(test, job);
    Abandon();
  }
  pthread_join(job.host, nullptr);
  Check(test, "the registers survive every stop", job.result == 0);
  Check(test, "the handler sees a guest address of the loop", !job.wrong_place);
  Check(test, "the handler sees the guest's registers", !job.wrong_registers);
}

// The best of five windows: the others include what else the device was doing.
double NsPerTurn(const Job& job) {
  double best = 0;
  for (int i = 0; i < 5; ++i) {
    const uint64_t start = NowNs(), turns = job.progress;
    Pause(40000000);
    const uint64_t done = job.progress - turns, time = NowNs() - start;
    const double ns = done ? static_cast<double>(time) / static_cast<double>(done) : 0;
    if (ns > 0 && (best == 0 || ns < best)) best = ns;
  }
  return best;
}

bool RunsOn(const Job& job, uint64_t from) {
  const uint64_t end = NowNs() + kStopMs * 1000000;
  while (job.progress == from)
    if (NowNs() >= end) return false;
  return true;
}

// ---- Tests ----

void TestLoop(const Loop& loop) {
  constexpr uint32_t kRounds = 100;
  Job job;
  job.entry = loop.entry;
  job.size = loop.size;
  if (!Start(loop.name, job)) return;
  Check(loop.name, "the loop runs", Within(5000, [&] { return job.progress > 1000; }));
  const double undisturbed = NsPerTurn(job);

  bool stopped = true, frozen = true, resumed = true;
  std::vector<uint64_t> stop_ns, resume_ns;
  for (uint32_t i = 0; i < kRounds && stopped && resumed; ++i) {
    const uint64_t raised = NowNs();
    stopped = Stop(job);
    if (!stopped) break;
    stop_ns.push_back(NowNs() - raised);
    const uint64_t at = job.progress;
    Pause(200000);
    frozen = frozen && job.progress == at;
    const uint64_t released = NowNs();
    Resume();
    resumed = RunsOn(job, at);
    resume_ns.push_back(NowNs() - released);
  }
  Check(loop.name, "translated code without a host call is stopped", stopped);
  Check(loop.name, "a stopped thread does not run", frozen);
  Check(loop.name, "a stopped thread goes on where it was", resumed);
  if (!stopped || !resumed) Explain(loop.name, job);
  else {
    Check(loop.name, "every signal is handled once", job.acks == kRounds);

    bool second = Stop(job);
    second = g_raise(&job, kException) == 0 && second;
    Pause(5000000);
    Check(loop.name, "a signal raised during a stop waits for its end", second && job.acks == kRounds + 1);
    const uint32_t first = g_round++;
    const uint64_t at = job.progress;
    g_resumed = first;
    second = WaitAcknowledged();
    Check(loop.name, "it is handled before the thread goes on", second && job.acks == kRounds + 2 && job.progress == at);
    Resume();
    Check(loop.name, "the thread goes on after both", RunsOn(job, at));
  }
  const double after = NsPerTurn(job);
  Check(loop.name, "the time per turn is measured", undisturbed > 0 && after > 0);
  printf("  %s: %.2f ns per turn, %.2f after %zu stops; stop %.1f us, resume %.1f us (medians)\n", loop.name, undisturbed, after,
         stop_ns.size(), MedianUs(stop_ns), MedianUs(resume_ns));
  Check(loop.name, "the loop runs until it is told to end", !job.left);
  End(loop.name, job);
}

void TestBeforeEntry(const Loop& loop) {
  const char* const test = "signal before the loop";
  for (int i = 0; i < 20; ++i) {
    Job job;
    job.entry = loop.entry;
    job.size = loop.size;
    job.go = false;
    if (!Start(test, job)) return;
    ++g_round;
    const bool raised = g_raise(&job, kException) == 0;
    Pause(3000000);
    Check(test, "it is not handled outside guest code", raised && job.acks == 0);
    job.go = true;
    const bool stopped = WaitAcknowledged();
    Check(test, "the loop is stopped as it starts", stopped);
    if (!stopped) Explain(test, job);
    const uint64_t at = job.progress;
    Resume();
    Check(test, "the loop runs after it", RunsOn(job, at));
    End(test, job);
    if (!stopped) return;
  }
}

void TestEnding(const Loop& loop) {
  for (int i = 0; i < 40; ++i) {
    const bool during = i % 2 != 0;
    const char* const test = during ? "loop ended during a stop" : "loop ended as the signal is raised";
    Job job;
    job.entry = loop.entry;
    job.size = loop.size;
    if (!Start(test, job)) return;
    Check(test, "the loop runs", Within(5000, [&] { return job.progress > 1000; }));
    bool stopped = true;
    if (during) {
      stopped = Stop(job);
      Check(test, "the thread is stopped", stopped);
      if (!stopped) Explain(test, job);
    } else {
      ++g_round;
      Resume();
      Check(test, "the signal is raised", g_raise(&job, kException) == 0);
    }
    End(test, job);
    Check(test, "the signal is handled once", job.acks == 1);
    if (!stopped) return;
  }
}

void TestHostCall(uintptr_t entry) {
  const char* const test = "host call";
  Job job;
  job.entry = entry;
  if (!Start(test, job)) return;
  bool stopped = Within(5000, [] { return g_host_calls != 0; });
  for (int i = 0; i < 20 && stopped; ++i) {
    stopped = Stop(job);
    Resume();
    Pause(3000000);
  }
  Check(test, "a thread in a host function is stopped when the function returns", stopped);
  if (!stopped) Explain(test, job);
  End(test, job);
}

// The collector's handshake: every thread posts a semaphore from its own handler and waits to be resumed.
void TestElevenThreads() {
  const char* const test = "eleven threads";
  constexpr uint32_t kRounds = 50;
  Job jobs[11];
  for (size_t i = 0; i < std::size(jobs); ++i) {
    const Loop& loop = g_loops[i % std::size(g_loops)];
    jobs[i].entry = loop.entry;
    jobs[i].size = loop.size;
    if (!Start(test, jobs[i])) Abandon();
  }
  for (Job& job : jobs) Check(test, "every loop runs", Within(5000, [&] { return job.progress > 1000; }));
  bool stopped = true, frozen = true, resumed = true;
  std::vector<uint64_t> stop_ns;
  uint32_t round = 0;
  for (; round < kRounds && stopped && resumed; ++round) {
    const uint64_t raised = NowNs();
    ++g_round;
    for (Job& job : jobs) stopped = g_raise(&job, kException) == 0 && stopped;
    for (size_t i = 0; i < std::size(jobs) && stopped; ++i) stopped = WaitAcknowledged();
    if (!stopped) {
      for (Job& job : jobs) if (job.acks <= round) Explain(test, job);
      break;
    }
    stop_ns.push_back(NowNs() - raised);
    uint64_t at[std::size(jobs)];
    for (size_t i = 0; i < std::size(jobs); ++i) at[i] = jobs[i].progress;
    Pause(500000);
    for (size_t i = 0; i < std::size(jobs); ++i) frozen = frozen && jobs[i].progress == at[i];
    Resume();
    for (size_t i = 0; i < std::size(jobs); ++i) resumed = RunsOn(jobs[i], at[i]) && resumed;
  }
  Check(test, "all eleven acknowledge every stop", stopped);
  Check(test, "none runs during a stop", frozen);
  Check(test, "all go on after it", resumed);
  if (stopped) for (Job& job : jobs) Check(test, "each acknowledges once per stop", job.acks == round);
  printf("  %s: %zu stops, %.1f us until the eleventh acknowledgement (median)\n", test, stop_ns.size(), MedianUs(stop_ns));
  for (Job& job : jobs) job.stop = 1;
  for (Job& job : jobs) End(test, job);
}

} // namespace

// The part of src/runtime_thread.c that runtime_signal.c uses.
extern "C" {
RuntimeThreadSignals* runtime_thread_signals(void* handle) {
  Job* const job = handle ? static_cast<Job*>(handle) : t_job;
  return job ? &job->signals : nullptr;
}
RuntimeThreadSignals* runtime_thread_own_signals(void) { return t_job ? &t_job->signals : nullptr; }
void* runtime_thread_native_handle(void* handle) { return handle ? &static_cast<Job*>(handle)->host : nullptr; }
void runtime_thread_kick(void*) {}
void runtime_thread_signal_scan(int (*visit)(RuntimeThreadSignals*, void* native)) {
  pthread_mutex_lock(&g_threads_lock);
  for (Job* job : g_threads) visit(&job->signals, &job->host);
  pthread_mutex_unlock(&g_threads_lock);
}
void runtime_thread_save_wait(RuntimeWaitNote* out) { *out = RuntimeWaitNote {}; }
void runtime_thread_restore_wait(const RuntimeWaitNote*) {}
void runtime_thread_sleep_ns(uint64_t ns) { Pause(static_cast<long>(ns)); }
int32_t* runtime_errno(void) { return &t_errno; }
uintptr_t runtime_lookup(const RuntimeExport* table, size_t count, const char* name) {
  for (size_t i = 0; i < count; ++i)
    if (!strcmp(table[i].name, name)) return reinterpret_cast<uintptr_t>(table[i].function);
  return 0;
}
}

int main() {
  if (!guest_start("Guest interrupt")) return 1;
  void* const code = mmap(nullptr, 65536, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (code == MAP_FAILED || sem_init(&g_acknowledged, 0, 0) != 0) return 1;
  g_code = static_cast<uint8_t*>(code);
  for (Loop& loop : g_loops) loop.entry = Place(loop.code, loop.size);
  const uintptr_t handler = PlaceCall(guest_host_function(reinterpret_cast<const void*>(&HostAcknowledge), "HostAcknowledge"));
  const uintptr_t host_work = PlaceCall(guest_host_function(reinterpret_cast<const void*>(&HostWork), "HostWork"));

  const auto install = reinterpret_cast<InstallHandler>(runtime_signal_resolve("sceKernelInstallExceptionHandler"));
  g_raise = reinterpret_cast<RaiseException>(runtime_signal_resolve("sceKernelRaiseException"));
  if (!install || !g_raise || install(kException, handler) != 0) {
    printf("  [fail] the exception handler is not installed\n");
    return 1;
  }

  for (const Loop& loop : g_loops) TestLoop(loop);
  TestBeforeEntry(g_loops[0]);
  TestEnding(g_loops[0]);
  TestHostCall(host_work);
  TestElevenThreads();

  printf("guest interrupt: %d checks, %d failed\n", g_checks, g_failures);
  return g_failures != 0;
}
