// SPDX-License-Identifier: GPL-2.0-or-later
// The Vulkan side of the game stream. Host: the final game image (after post processing, before the overlay and the
// notices) is scaled into a capture image of the stream's size and read back without waiting for the GPU. Guest: the
// received picture is uploaded and shown in place of the local game's frame.
#pragma once

#include <array>
#include <vector>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

#include <vk_mem_alloc.h>

namespace Vulkan {
class Scheduler;
}

namespace DcpStreamVulkan {

// Only the 8-bit swapchain formats are streamed; `swap_red_blue` is set for the R8G8B8A8 family.
bool EightBit(vk::Format format, bool& swap_red_blue);

class Capture {
public:
    // Hands the newest finished readback to the encoder. Called every present, never waits.
    void Harvest(Vulkan::Scheduler& scheduler, VmaAllocator allocator);
    // Records the capture of `source` (in TransferSrcOptimal) into `cmd`. False when no slot is free or the format cannot be
    // streamed; the frame is then simply not captured.
    bool Record(vk::CommandBuffer cmd, VmaAllocator allocator, vk::Format format, vk::Image source, u32 source_width,
                u32 source_height, Vulkan::Scheduler& scheduler);
    // `tick` is the scheduler tick of the submission that holds the recorded copy.
    void Submitted(u64 tick);
    void Destroy(VmaAllocator allocator, Vulkan::Scheduler& scheduler);

private:
    struct Slot {
        VkBuffer buffer{};
        VmaAllocation allocation{};
        void* mapped{};
        u64 tick{};
        bool pending{};
        bool swap{};
        u32 width{};
        u32 height{};
    };
    static constexpr size_t kSlots = 3;

    bool Ensure(VmaAllocator allocator, vk::Format format, u32 width, u32 height, Vulkan::Scheduler& scheduler);
    void Release(VmaAllocator allocator, Vulkan::Scheduler& scheduler);

    VkImage image_{};
    VmaAllocation image_allocation_{};
    vk::Format format_{};
    u32 width_{};
    u32 height_{};
    std::array<Slot, kSlots> slots_{};
    Slot* current_{};
    std::vector<uint8_t> swapped_;
    bool format_logged_{};
};

class View {
public:
    // Uploads the newest received picture into `cmd`. True when image() holds a picture (in TransferSrcOptimal).
    bool Prepare(vk::CommandBuffer cmd, VmaAllocator allocator, vk::Format format, Vulkan::Scheduler& scheduler);
    void Submitted(u64 tick);
    void Destroy(VmaAllocator allocator, Vulkan::Scheduler& scheduler);

    vk::Image image() const { return vk::Image{image_}; }
    u32 width() const { return width_; }
    u32 height() const { return height_; }

private:
    struct Staging {
        VkBuffer buffer{};
        VmaAllocation allocation{};
        void* mapped{};
        u64 tick{};
        size_t size{};
    };

    bool Ensure(VmaAllocator allocator, vk::Format format, u32 width, u32 height, Vulkan::Scheduler& scheduler);
    void Release(VmaAllocator allocator, Vulkan::Scheduler& scheduler);

    VkImage image_{};
    VmaAllocation image_allocation_{};
    vk::Format format_{};
    u32 width_{};
    u32 height_{};
    u64 uploaded_serial_{};
    std::array<Staging, 2> staging_{};
    size_t next_{};
    Staging* pending_{};
    bool format_logged_{};
};

} // namespace DcpStreamVulkan
