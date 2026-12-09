// The headless process that asks Vulkan for the launcher: this program started again with SOS_GPU_PROBE_OPTION.
#pragma once

#include <atomic>
#include <cstdint>

#include "graphics_probe.h"

namespace sos {

// One probe in a child process, ended by RunProbeProcess's bounds; `run` keeps its result file apart from other runs.
GpuProbeOutcome ProbeInChildProcess(uint64_t run, const std::atomic<bool>& cancel);

} // namespace sos
