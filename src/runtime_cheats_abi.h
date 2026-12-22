/* SysV classes of the cheat bindings' struct arguments and results. */
#ifndef SOS_RUNTIME_CHEATS_ABI_H
#define SOS_RUNTIME_CHEATS_ABI_H

#include "runtime_cheats.h"
#include "sos_guest_call.h"

static_assert(sizeof(SosVector2) == 8 && sizeof(SosNullableBool) == 2 && sizeof(SosBounds) == 24,
              "the guest layouts of Vector2, bool? and Bounds");

SOS_GUEST_SSE_STRUCT(SosVector2)
SOS_GUEST_MEMORY_STRUCT(SosBounds)
SOS_GUEST_INTEGER_STRUCT(SosNullableBool)

#endif
