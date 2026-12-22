// SPDX-License-Identifier: GPL-2.0-or-later
// dcp: GPU time of one frame out of SampleEvery, from timestamps around its command buffers. The
// results are read once the frame is known to be done; nothing waits for them.
#pragma once

#include <array>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

class Instance;
class Semaphore;

class GpuFrameTime {
public:
    GpuFrameTime(const Instance& instance, const Semaphore& semaphore);

    void BeginBuffer(vk::CommandBuffer cmdbuf);
    /// `tick` is signalled once the buffer is done.
    void EndBuffer(vk::CommandBuffer cmdbuf, u64 tick);

    /// The command buffer that is open is the last one of the game's frame.
    void EndFrame() {
        frame_ends = true;
    }

    /// Around the SMAA pass, outside a render pass.
    void MarkSmaa(vk::CommandBuffer cmdbuf, bool done);

private:
    static constexpr u32 SampleEvery = 64;
    static constexpr u32 MaxBuffers = 16;
    static constexpr u32 SmaaQuery = MaxBuffers * 2;
    static constexpr u32 NumQueries = SmaaQuery + 2;

    void Collect();
    bool Read(u32 first, u32 count, u64* out) const;

    const Semaphore& semaphore;
    vk::Device device;
    vk::UniqueQueryPool pool;
    double period_ns = 0;
    u32 valid_bits = 0;
    u32 frames = 0;
    u32 used = 0;
    u32 smaa_marks = 0;
    u64 pending_tick = 0; ///< the measured frame's last tick, 0 without one
    bool sampling = false;
    bool buffer_open = false;
    bool complete = true; ///< every command buffer of the frame had queries
    bool frame_ends = false;
};

} // namespace Vulkan
