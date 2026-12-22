// SPDX-License-Identifier: GPL-2.0-or-later
// The Vulkan side of the game stream. Host: the game's own image, at the size of the game and never of the window, goes
// through the post-process pass into a capture image of the stream's size, before any overlay or notice, and is read back
// without waiting for the GPU. Guest: the received picture is uploaded and shown in place of the local game's frame.
#pragma once

#include <array>
#include <vector>

#include "common/types.h"
#include "dcp_stream_capture.h"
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
    struct Target {
        vk::Image image;
        vk::ImageView view;
        u32 width{};
        u32 height{};
    };

    // Hands every finished readback to the encoder, oldest first. Never waits.
    void Harvest(Vulkan::Scheduler& scheduler, VmaAllocator allocator);
    // Prepares the capture of one game frame at the size the stream profile asks for. On true `target` is a colour attachment
    // of `format` (layout ColorAttachmentOptimal) for the caller to draw the frame into; false when this frame is not
    // captured (no free slot, or a format that cannot be streamed).
    bool Begin(vk::CommandBuffer cmd, vk::Device device, VmaAllocator allocator, vk::Format format,
               Vulkan::Scheduler& scheduler, Target& target);
    // Reads `target` back into the slot of Begin. The caller drew it with the layout left at General.
    void End(vk::CommandBuffer cmd);
    // `tick` is the scheduler tick of the submission that holds the recorded copy.
    void Submitted(u64 tick);
    void Destroy(vk::Device device, VmaAllocator allocator, Vulkan::Scheduler& scheduler);

private:
    struct Slot {
        VkBuffer buffer{};
        VmaAllocation allocation{};
        void* mapped{};
        bool swap{};
        u32 width{};
        u32 height{};
    };
    static constexpr size_t kSlots = 3;

    bool Ensure(vk::Device device, VmaAllocator allocator, vk::Format format, u32 width, u32 height,
                Vulkan::Scheduler& scheduler);
    void Release(vk::Device device, VmaAllocator allocator, Vulkan::Scheduler& scheduler);

    VkImage image_{};
    VmaAllocation image_allocation_{};
    vk::ImageView view_{};
    vk::Format format_{};
    u32 width_{};
    u32 height_{};
    std::array<Slot, kSlots> slots_{};
    DcpStreamCapture::SlotRing<kSlots> ring_;
    size_t current_{DcpStreamCapture::SlotRing<kSlots>::kNone};
    bool format_logged_{};
};

class View {
public:
    // Uploads the newest received picture into `cmd`. True when image() holds a picture (in TransferSrcOptimal).
    bool Prepare(vk::CommandBuffer cmd, VmaAllocator allocator, vk::Format format, Vulkan::Scheduler& scheduler);
    void Submitted(u64 tick);
    void Destroy(VmaAllocator allocator, Vulkan::Scheduler& scheduler);

    vk::Image image() const { return vk::Image{image_}; }
    vk::ImageView view() const { return view_; }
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
    vk::ImageView view_{}; ///< sampled by the pre-rotated present pass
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
