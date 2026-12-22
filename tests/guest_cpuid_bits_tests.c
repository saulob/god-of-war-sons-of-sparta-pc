/* The guest CPUID bits isa_emulate.h defines for ARM64 hosts must equal the x86 compiler's. Compile only. */
#include <cpuid.h>
#include <stddef.h>
#include <stdint.h>

enum {
    HOST_SSE4a = bit_SSE4a, HOST_LZCNT = bit_LZCNT, HOST_MOVBE = bit_MOVBE, HOST_POPCNT = bit_POPCNT,
    HOST_AVX = bit_AVX, HOST_F16C = bit_F16C, HOST_OSXSAVE = bit_OSXSAVE, HOST_CMPXCHG16B = bit_CMPXCHG16B,
    HOST_BMI = bit_BMI
};

#undef bit_SSE4a
#undef bit_LZCNT
#undef bit_MOVBE
#undef bit_POPCNT
#undef bit_AVX
#undef bit_F16C
#undef bit_OSXSAVE
#undef bit_CMPXCHG16B
#undef bit_BMI
#undef __x86_64__
#undef _M_X64
#include "isa_emulate.h"

_Static_assert(bit_SSE4a == HOST_SSE4a, "SSE4a");
_Static_assert(bit_LZCNT == HOST_LZCNT, "LZCNT");
_Static_assert(bit_MOVBE == HOST_MOVBE, "MOVBE");
_Static_assert(bit_POPCNT == HOST_POPCNT, "POPCNT");
_Static_assert(bit_AVX == HOST_AVX, "AVX");
_Static_assert(bit_F16C == HOST_F16C, "F16C");
_Static_assert(bit_OSXSAVE == HOST_OSXSAVE, "OSXSAVE");
_Static_assert(bit_CMPXCHG16B == HOST_CMPXCHG16B, "CMPXCHG16B");
_Static_assert(bit_BMI == HOST_BMI, "BMI1");
