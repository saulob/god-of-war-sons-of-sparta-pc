// SPDX-License-Identifier: GPL-2.0-or-later

#include "dcp_gpu_time.h"
#include "dcp_toggles.h"
#include "video_core/renderer_vulkan/vk_gpu_frame_time.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"

namespace Vulkan {

GpuFrameTime::GpuFrameTime(const Instance& instance, const Semaphore& semaphore_)
    : semaphore{semaphore_}, device{instance.GetDevice()} {
    const auto families = instance.GetPhysicalDevice().getQueueFamilyProperties();
    const u32 family = instance.GetGraphicsQueueFamilyIndex();
    valid_bits = family < families.size() ? families[family].timestampValidBits : 0;
    period_ns = instance.GetPhysicalDevice().getProperties().limits.timestampPeriod;
    if (valid_bits == 0 || period_ns <= 0) {
        return;
    }
    auto [result, created] = device.createQueryPoolUnique({
        .queryType = vk::QueryType::eTimestamp,
        .queryCount = NumQueries,
    });
    if (result == vk::Result::eSuccess) {
        pool = std::move(created);
    }
}

void GpuFrameTime::BeginBuffer(vk::CommandBuffer cmdbuf) {
    if (!pool) {
        return;
    }
    if (pending_tick != 0 && semaphore.IsFree(pending_tick)) {
        Collect();
    }
    if (!sampling) {
        return;
    }
    if (used == 0) {
        cmdbuf.resetQueryPool(*pool, 0, NumQueries);
    }
    buffer_open = used + 2 <= SmaaQuery;
    complete &= buffer_open;
    if (buffer_open) {
        cmdbuf.writeTimestamp(vk::PipelineStageFlagBits::eTopOfPipe, *pool, used);
    }
}

void GpuFrameTime::EndBuffer(vk::CommandBuffer cmdbuf, u64 tick) {
    if (buffer_open) {
        cmdbuf.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, *pool, used + 1);
        used += 2;
        buffer_open = false;
    }
    if (!frame_ends) {
        return;
    }
    frame_ends = false;
    if (sampling) {
        sampling = false;
        pending_tick = tick;
    } else if (++frames % SampleEvery == 0 && pending_tick == 0) {
        sampling = true;
        complete = true;
        used = 0;
        smaa_marks = 0;
    }
}

void GpuFrameTime::MarkSmaa(vk::CommandBuffer cmdbuf, bool done) {
    if (!sampling || !buffer_open || smaa_marks != u32(done)) {
        return;
    }
    cmdbuf.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, *pool, SmaaQuery + u32(done));
    ++smaa_marks;
}

bool GpuFrameTime::Read(u32 first, u32 count, u64* out) const {
    return device.getQueryPoolResults(*pool, first, count, count * sizeof(u64), out, sizeof(u64),
                                      vk::QueryResultFlagBits::e64) == vk::Result::eSuccess;
}

void GpuFrameTime::Collect() {
    pending_tick = 0;
    std::array<u64, NumQueries> stamps{};
    if (!complete || used == 0 || !Read(0, used, stamps.data())) {
        return;
    }
    const auto add = [&](std::atomic<u64>& total, u64 ticks) {
        total.fetch_add(u64(double(ticks) * period_ns), std::memory_order_relaxed);
    };
    add(DcpStats::gpu_time_ns, DcpGpuTime::Busy({stamps.data(), used}, valid_bits));
    if (smaa_marks == 2 && Read(SmaaQuery, 2, stamps.data())) {
        add(DcpStats::smaa_time_ns, DcpGpuTime::Ticks(stamps[0], stamps[1], valid_bits));
    }
    DcpStats::gpu_time_frames.fetch_add(1, std::memory_order_relaxed);
}

} // namespace Vulkan
