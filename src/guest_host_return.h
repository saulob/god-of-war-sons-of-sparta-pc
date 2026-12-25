// SPDX-License-Identifier: GPL-2.0-or-later
// The end of a host function translated guest code called (guest_cpu_fex.cpp), apart from FEXCore so that any host can test it.
#ifndef GUEST_HOST_RETURN_H
#define GUEST_HOST_RETURN_H
#include "guest_cpu.h"

extern "C" void runtime_signal_deliver_pending(void);

namespace guest_host_return {

// `out` is rax, rdx, xmm0 and xmm1. A guest signal is taken here, as a kernel takes it on the way back to user mode; the
// results are in the guest registers first because a collector's handler scans them for references.
template<typename State>
void Finish(State& state, const uint64_t out[4]) {
  state.gregs[GUEST_RDX] = out[1];
  state.xmm.sse.data[0][0] = out[2];
  state.xmm.sse.data[1][0] = out[3];
  state.gregs[GUEST_RAX] = out[0];
  runtime_signal_deliver_pending();
}

} // namespace guest_host_return
#endif
