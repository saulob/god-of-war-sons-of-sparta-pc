// dcp: GPU-side assertion failures stop the port with exit code 23.
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include "common/assert.h"
#include "common/device_lost.h"
#include "common/gpu_trace.h"
#include "common/logging/log.h"

#ifdef __ANDROID__
#include "dcpgpu.h"
// stderr is a pipe the app drains on a thread: drain it before _Exit, or the reason is lost.
extern "C" void dcp_log_block(const char* text);
extern "C" void dcp_vulkan_driver_fatal_stop(const char* what, unsigned long long frames_shown);
#endif

void assert_fail_impl() {
    // After a device loss the first device-lost report is the crash reason, not this assertion.
    if (Common::DeviceLost::IsLost()) {
        Common::DeviceLost::Global().Observe("a GPU assertion (see the log line above)");
    }
    std::fflush(stdout);
    // What the GPU was doing, before the stop line (printed once: a failed Vulkan call may have printed it already).
    Common::GpuTrace::Dump("GPU assertion failed");
    std::fputs("STOP: GPU library assertion failed (see GPU log above)\n", stderr);
    std::fflush(stderr);
    // On Linux the session log is a pipe the log thread copies into the file: _Exit would drop whatever it had not read
    // yet, this assertion's own lines included. The same flush as a device
    // loss: phase line, crash mark, drained log.
    if (auto* flush = Common::DeviceLost::Global().ExitFlush()) {
        flush();
    }
#ifdef __ANDROID__
    uint64_t flips = 0, presented = 0;
    dcpgpu_frame_counts(&flips, &presented);
    dcp_vulkan_driver_fatal_stop("GPU library assertion failed", presented);
    dcp_log_block("");
#endif
    std::_Exit(23);
}

[[noreturn]] void unreachable_impl() {
    assert_fail_impl();
    throw std::runtime_error("Unreachable code");
}

void assert_fail_debug_msg(const char* msg) {
    LOG_CRITICAL(Debug, "Assertion Failed!\n{}", msg);
    assert_fail_impl();
}
