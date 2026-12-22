/* Starts the guest CPU of a test that runs guest code: nothing natively, FEXCore on ARM64. */
#ifndef SOS_TEST_GUEST_START_H
#define SOS_TEST_GUEST_START_H

#include <stdio.h>

#include "guest_cpu.h"

static inline int guest_start(const char *test) {
#if defined(__x86_64__) || defined(_M_X64)
    (void)test;
    return 1;
#else
    char error[256] = "";
    if (guest_cpu_init(error, sizeof(error)) == 0) return 1;
    printf("%s: guest CPU unavailable: %s\n", test, error);
    return 0;
#endif
}

/* The compiler assumes the ABI's alignment and would fold a plain test of the frame address to "aligned". */
#define GUEST_STACK_MISALIGNED() \
    (__extension__({ void *frame_ = __builtin_frame_address(0); __asm__("" : "+r"(frame_)); ((uintptr_t)frame_ & 15) != 0; }))

#endif
