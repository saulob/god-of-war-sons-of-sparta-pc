// SPDX-License-Identifier: GPL-2.0-or-later
// Stops a thread that runs translated guest code where its x86 registers are exact, apart from FEXCore so that any host can
// test it. The translator stores to a page of the thread at block entries and before backward jumps; the store faults while
// the page is read-only. A handler that may wait must not run on SIGSEGV, so the fault raises the thread's signal again: the
// kernel delivers it on the return to that store, before the store runs.
#ifndef GUEST_INTERRUPT_H
#define GUEST_INTERRUPT_H
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <pthread.h>
#include <sys/mman.h>

namespace guest_interrupt {

constexpr size_t kPageSize = 4096;
constexpr uint64_t kStoreSize = 4; // of every store to the page

// Used only by its own thread and the signal handlers that interrupt it.
struct Thread {
  void* page = nullptr;
  volatile bool translated = false; // in translated code or its translator, not in a host function
  volatile bool armed = false;
  volatile uint64_t check = 0; // the store the thread was stopped at
  volatile int signal = 0;
};

// Around a host function translated code calls.
class HostCall {
public:
  explicit HostCall(Thread& thread) : thread_(thread) { thread_.translated = false; }
  ~HostCall() { thread_.translated = true; }
  HostCall(const HostCall&) = delete;
  HostCall& operator=(const HostCall&) = delete;

private:
  Thread& thread_;
};

// In the handler of `signal`, which interrupted the thread at host address `pc`: true when the thread stands at a check.
// Otherwise it stops at the next one, if it runs translated code, and the handler is entered again there.
inline bool AtCheck(Thread& thread, int signal, uint64_t pc) {
  if (!thread.translated) return false;
  const bool stopped = thread.check && thread.check == pc;
  thread.check = 0;
  if (stopped) return true;
  const int saved_errno = errno;
  thread.signal = signal;
  if (!thread.armed && mprotect(thread.page, kPageSize, PROT_READ) == 0) thread.armed = true;
  errno = saved_errno;
  return false;
}

// First look at a SIGSEGV; false when it is not the page's. `at_check`: `pc` is a check in translated code. The translator's
// own stores to the page are passed over: translated code follows them.
inline bool OnFault(Thread& thread, uintptr_t address, uint64_t& pc, bool at_check) {
  const auto page = reinterpret_cast<uintptr_t>(thread.page);
  if (!thread.armed || address < page || address >= page + kPageSize) return false;
  if (!at_check) {
    pc += kStoreSize;
    return true;
  }
  const int saved_errno = errno;
  mprotect(thread.page, kPageSize, PROT_READ | PROT_WRITE);
  thread.armed = false;
  thread.check = pc;
  sigset_t raised;
  sigemptyset(&raised);
  sigaddset(&raised, thread.signal);
  pthread_sigmask(SIG_BLOCK, &raised, nullptr); // until this handler returns
  pthread_kill(pthread_self(), thread.signal);
  errno = saved_errno;
  return true;
}

} // namespace guest_interrupt
#endif
