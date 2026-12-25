/* What an ARM64 command-line test needs around the production FEXCore backend (tools/test_android_fex.ps1 runs it through
 * adb shell): a time limit, and a crash that names the test's own code. No APK, Activity, window or game. */
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <ucontext.h>
#include <unistd.h>

#include "guest_cpu.h"
#include "guest_start.h"

extern "C" const char __ehdr_start;

extern "C" size_t runtime_signal_describe_guest_address(uintptr_t address, char *out, size_t size, size_t used) {
    (void)address;
    (void)out;
    (void)size;
    return used;
}

// The signal layer is not part of these programs; tests/fex_interrupt_tests.cpp brings its own.
extern "C" __attribute__((weak)) void runtime_signal_deliver_pending(void) {}

static void on_fault(int sig, siginfo_t *info, void *context) {
    if (guest_cpu_signal(sig, info, context)) return;
    fflush(stdout);
    char text[512];
    const size_t n = guest_cpu_signal_describe(sig, info, context, text, sizeof(text));
    if (n) (void)!write(STDOUT_FILENO, text, n);
    const auto &machine = static_cast<ucontext_t *>(context)->uc_mcontext;
    const auto base = reinterpret_cast<uintptr_t>(&__ehdr_start);
    const int length = snprintf(text, sizeof(text), "CRASH: signal %d, address %p, pc program+%#llx, lr program+%#llx\n", sig, info->si_addr,
                                static_cast<unsigned long long>(machine.pc - base), static_cast<unsigned long long>(machine.regs[30] - base));
    (void)!write(STDOUT_FILENO, text, static_cast<size_t>(length));
    _exit(128 + sig);
}

__attribute__((constructor)) static void watch_faults(void) {
    static uint8_t alternate[65536];
    stack_t stack = {};
    stack.ss_sp = alternate;
    stack.ss_size = sizeof(alternate);
    sigaltstack(&stack, nullptr);
    struct sigaction action = {};
    action.sa_sigaction = on_fault;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &action, nullptr);
    sigaction(SIGBUS, &action, nullptr);
    sigaction(SIGILL, &action, nullptr);
    setvbuf(stdout, nullptr, _IOLBF, 0);
    alarm(110);
}

#ifdef SOS_FEX_SELFTEST
#include "guest_selftest.h"

int main(void) {
    if (!guest_start("CPU self-test")) return 1;
    static char report[32768];
    GuestSelfTestSummary summary;
    const int failed = guest_selftest_run(report, sizeof(report), &summary);
    fputs(report, stdout);
    return failed != 0;
}
#endif
