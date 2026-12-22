// SPDX-License-Identifier: GPL-2.0-or-later
#include "dcp_stream_vulkan.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "dcp_stream.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace DcpStreamVulkan {
namespace {

constexpr vk::ImageSubresourceRange kColor{
    .aspectMask = vk::ImageAspectFlagBits::eColor,
    .baseMipLevel = 0,
    .levelCount = 1,
    .baseArrayLayer = 0,
    .layerCount = 1,
};

constexpr vk::ImageSubresourceLayers kLayers{
    .aspectMask = vk::ImageAspectFlagBits::eColor,
    .mipLevel = 0,
    .baseArrayLayer = 0,
    .layerCount = 1,
};

bool CreateImage(VmaAllocator allocator, vk::Format format, u32 width, u32 height, vk::ImageUsageFlags usage, VkImage& image,
                 VmaAllocation& allocation) {
    const vk::ImageCreateInfo info{
        .imageType = vk::ImageType::e2D,
        .format = format,
        .extent = {width, height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .usage = usage,
    };
    const VkImageCreateInfo raw = static_cast<VkImageCreateInfo>(info);
    const VmaAllocationCreateInfo alloc{.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    return vmaCreateImage(allocator, &raw, &alloc, &image, &allocation, nullptr) == VK_SUCCESS;
}

vk::Device AllocatorDevice(VmaAllocator allocator) {
    VmaAllocatorInfo info{};
    vmaGetAllocatorInfo(allocator, &info);
    return vk::Device{info.device};
}

bool CreateHostBuffer(VmaAllocator allocator, size_t size, VkBufferUsageFlags usage, VkBuffer& buffer,
                      VmaAllocation& allocation, void*& mapped) {
    const VkBufferCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    const VmaAllocationCreateInfo alloc{
        .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
    };
    VmaAllocationInfo out{};
    if (vmaCreateBuffer(allocator, &info, &alloc, &buffer, &allocation, &out) != VK_SUCCESS) return false;
    mapped = out.pMappedData;
    return mapped != nullptr;
}

vk::ImageMemoryBarrier Barrier(VkImage image, vk::AccessFlags from, vk::AccessFlags to, vk::ImageLayout old_layout,
                               vk::ImageLayout new_layout) {
    return vk::ImageMemoryBarrier{
        .srcAccessMask = from,
        .dstAccessMask = to,
        .oldLayout = old_layout,
        .newLayout = new_layout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = kColor,
    };
}

} // namespace

bool EightBit(vk::Format format, bool& swap_red_blue) {
    switch (format) {
    case vk::Format::eB8G8R8A8Unorm:
    case vk::Format::eB8G8R8A8Srgb:
        swap_red_blue = false;
        return true;
    case vk::Format::eR8G8B8A8Unorm:
    case vk::Format::eR8G8B8A8Srgb:
        swap_red_blue = true;
        return true;
    default:
        return false;
    }
}

// ---- Capture ----------------------------------------------------------------------------------------------------------

void Capture::Harvest(Vulkan::Scheduler& scheduler, VmaAllocator allocator) {
    ring_.Harvest([&](u64 tick) { return scheduler.IsFree(tick); },
                  [&](size_t index) {
                      const Slot& slot = slots_[index];
                      vmaInvalidateAllocation(allocator, slot.allocation, 0, VK_WHOLE_SIZE);
                      DcpStream::HostSubmitFrame(static_cast<const uint8_t*>(slot.mapped), slot.width, slot.height,
                                                 slot.width * 4, slot.swap);
                  });
}

void Capture::Release(vk::Device device, VmaAllocator allocator, Vulkan::Scheduler& scheduler) {
    if (const u64 last = ring_.NewestTick()) scheduler.Wait(last);
    for (Slot& slot : slots_) {
        if (slot.buffer) vmaDestroyBuffer(allocator, slot.buffer, slot.allocation);
        slot = {};
    }
    ring_.Reset();
    if (view_) device.destroyImageView(view_);
    if (image_) vmaDestroyImage(allocator, image_, image_allocation_);
    view_ = vk::ImageView{};
    image_ = {};
    image_allocation_ = {};
    width_ = height_ = 0;
    current_ = DcpStreamCapture::SlotRing<kSlots>::kNone;
}

bool Capture::Ensure(vk::Device device, VmaAllocator allocator, vk::Format format, u32 width, u32 height,
                     Vulkan::Scheduler& scheduler) {
    if (image_ && width == width_ && height == height_ && format == format_) return true;
    Release(device, allocator, scheduler);
    if (!CreateImage(allocator, format, width, height,
                     vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc, image_,
                     image_allocation_)) {
        std::printf("[ONLINE-STREAM] host capture image %ux%u could not be created\n", width, height);
        image_ = {};
        return false;
    }
    const vk::ImageViewCreateInfo view_info{
        .image = vk::Image{image_},
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .subresourceRange = kColor,
    };
    const auto view = device.createImageView(view_info);
    if (view.result != vk::Result::eSuccess) {
        std::printf("[ONLINE-STREAM] host capture view could not be created\n");
        Release(device, allocator, scheduler);
        return false;
    }
    view_ = view.value;
    for (Slot& slot : slots_) {
        if (!CreateHostBuffer(allocator, size_t(width) * height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, slot.buffer,
                              slot.allocation, slot.mapped)) {
            std::printf("[ONLINE-STREAM] host capture buffer could not be created\n");
            Release(device, allocator, scheduler);
            return false;
        }
    }
    format_ = format;
    width_ = width;
    height_ = height;
    std::printf("[ONLINE-STREAM] host capture %ux%u\n", width, height);
    return true;
}

bool Capture::Begin(vk::CommandBuffer cmd, vk::Device device, VmaAllocator allocator, vk::Format format,
                    Vulkan::Scheduler& scheduler, Target& target) {
    bool swap = false;
    if (!EightBit(format, swap)) {
        if (!format_logged_) std::printf("[ONLINE-STREAM] the swapchain format cannot be streamed\n");
        format_logged_ = true;
        return false;
    }
    uint32_t asked_width = 0, asked_height = 0;
    DcpStream::HostCaptureSize(asked_width, asked_height);
    const DcpStreamCapture::Extent extent = DcpStreamCapture::CaptureExtent(asked_width, asked_height);
    if (!Ensure(device, allocator, format, extent.width, extent.height, scheduler)) return false;
    const size_t index = ring_.Acquire();
    if (index == DcpStreamCapture::SlotRing<kSlots>::kNone) return false;

    const vk::ImageMemoryBarrier to_attachment = Barrier(image_, {}, vk::AccessFlagBits::eColorAttachmentWrite,
                                                         vk::ImageLayout::eUndefined, vk::ImageLayout::eColorAttachmentOptimal);
    cmd.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands, vk::PipelineStageFlagBits::eColorAttachmentOutput, {}, {},
                        {}, to_attachment);
    Slot& slot = slots_[index];
    slot.swap = swap;
    slot.width = extent.width;
    slot.height = extent.height;
    ring_.Begin(index);
    current_ = index;
    target = {vk::Image{image_}, view_, extent.width, extent.height};
    return true;
}

void Capture::End(vk::CommandBuffer cmd) {
    if (current_ == DcpStreamCapture::SlotRing<kSlots>::kNone) return;
    Slot& slot = slots_[current_];
    const vk::ImageMemoryBarrier to_copy = Barrier(image_, vk::AccessFlagBits::eColorAttachmentWrite,
                                                   vk::AccessFlagBits::eTransferRead, vk::ImageLayout::eGeneral,
                                                   vk::ImageLayout::eGeneral);
    cmd.pipelineBarrier(vk::PipelineStageFlagBits::eAllGraphics, vk::PipelineStageFlagBits::eTransfer, {}, {}, {}, to_copy);
    const vk::BufferImageCopy copy{
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource = kLayers,
        .imageOffset = {0, 0, 0},
        .imageExtent = {slot.width, slot.height, 1},
    };
    cmd.copyImageToBuffer(vk::Image{image_}, vk::ImageLayout::eGeneral, slot.buffer, copy);
    const vk::MemoryBarrier readable{.srcAccessMask = vk::AccessFlagBits::eTransferWrite,
                                     .dstAccessMask = vk::AccessFlagBits::eHostRead};
    cmd.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eHost, {}, readable, {}, {});
}

void Capture::Submitted(u64 tick) {
    if (current_ != DcpStreamCapture::SlotRing<kSlots>::kNone) ring_.Submitted(current_, tick);
    current_ = DcpStreamCapture::SlotRing<kSlots>::kNone;
}

void Capture::Destroy(vk::Device device, VmaAllocator allocator, Vulkan::Scheduler& scheduler) {
    Release(device, allocator, scheduler);
}

// ---- View -------------------------------------------------------------------------------------------------------------

void View::Release(VmaAllocator allocator, Vulkan::Scheduler& scheduler) {
    u64 last = 0;
    for (const Staging& staging : staging_) last = std::max(last, staging.tick);
    if (last) scheduler.Wait(last);
    for (Staging& staging : staging_) {
        if (staging.buffer) vmaDestroyBuffer(allocator, staging.buffer, staging.allocation);
        staging = {};
    }
    if (view_) AllocatorDevice(allocator).destroyImageView(view_);
    view_ = vk::ImageView{};
    if (image_) vmaDestroyImage(allocator, image_, image_allocation_);
    image_ = {};
    image_allocation_ = {};
    width_ = height_ = 0;
    uploaded_serial_ = 0;
    pending_ = nullptr;
}

bool View::Ensure(VmaAllocator allocator, vk::Format format, u32 width, u32 height, Vulkan::Scheduler& scheduler) {
    if (image_ && width == width_ && height == height_ && format == format_) return true;
    Release(allocator, scheduler);
    if (!CreateImage(allocator, format, width, height,
                     vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eTransferSrc |
                         vk::ImageUsageFlagBits::eSampled,
                     image_, image_allocation_)) {
        std::printf("[ONLINE-STREAM] guest picture image %ux%u could not be created\n", width, height);
        image_ = {};
        return false;
    }
    const auto view = AllocatorDevice(allocator).createImageView(vk::ImageViewCreateInfo{
        .image = vk::Image{image_},
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .subresourceRange = kColor,
    });
    if (view.result != vk::Result::eSuccess) {
        std::printf("[ONLINE-STREAM] guest picture view could not be created\n");
        Release(allocator, scheduler);
        return false;
    }
    view_ = view.value;
    for (Staging& staging : staging_) {
        staging.size = size_t(width) * height * 4;
        if (!CreateHostBuffer(allocator, staging.size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, staging.buffer, staging.allocation,
                              staging.mapped)) {
            Release(allocator, scheduler);
            return false;
        }
    }
    format_ = format;
    width_ = width;
    height_ = height;
    return true;
}

bool View::Prepare(vk::CommandBuffer cmd, VmaAllocator allocator, vk::Format format, Vulkan::Scheduler& scheduler) {
    bool swap = false;
    if (!EightBit(format, swap)) {
        if (!format_logged_) std::printf("[ONLINE-STREAM] the swapchain format cannot show the host's picture\n");
        format_logged_ = true;
        return false;
    }
    const auto picture = DcpStream::GuestPicture();
    if (!picture || picture->width <= 0 || picture->height <= 0 ||
        picture->bgra.size() < size_t(picture->width) * size_t(picture->height) * 4) {
        return false;
    }
    if (!Ensure(allocator, format, u32(picture->width), u32(picture->height), scheduler)) return false;
    if (picture->serial == uploaded_serial_) return true;

    Staging& staging = staging_[next_];
    next_ = (next_ + 1) % staging_.size();
    if (staging.tick && !scheduler.IsFree(staging.tick)) scheduler.Wait(staging.tick);
    const size_t bytes = size_t(picture->width) * size_t(picture->height) * 4;
    if (swap) {
        const uint8_t* from = picture->bgra.data();
        uint8_t* to = static_cast<uint8_t*>(staging.mapped);
        for (size_t i = 0; i < bytes; i += 4) {
            to[i] = from[i + 2];
            to[i + 1] = from[i + 1];
            to[i + 2] = from[i];
            to[i + 3] = from[i + 3];
        }
    } else {
        std::memcpy(staging.mapped, picture->bgra.data(), bytes);
    }
    vmaFlushAllocation(allocator, staging.allocation, 0, VK_WHOLE_SIZE);

    const vk::ImageLayout old_layout = uploaded_serial_ == 0 ? vk::ImageLayout::eUndefined : vk::ImageLayout::eTransferSrcOptimal;
    const vk::ImageMemoryBarrier to_destination =
        Barrier(image_, uploaded_serial_ == 0 ? vk::AccessFlags{} : vk::AccessFlagBits::eTransferRead,
                vk::AccessFlagBits::eTransferWrite, old_layout, vk::ImageLayout::eTransferDstOptimal);
    cmd.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer | vk::PipelineStageFlagBits::eTopOfPipe,
                        vk::PipelineStageFlagBits::eTransfer, {}, {}, {}, to_destination);
    const vk::BufferImageCopy copy{
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource = kLayers,
        .imageOffset = {0, 0, 0},
        .imageExtent = {u32(picture->width), u32(picture->height), 1},
    };
    cmd.copyBufferToImage(staging.buffer, image_, vk::ImageLayout::eTransferDstOptimal, copy);
    const vk::ImageMemoryBarrier to_source = Barrier(image_, vk::AccessFlagBits::eTransferWrite,
                                                     vk::AccessFlagBits::eTransferRead, vk::ImageLayout::eTransferDstOptimal,
                                                     vk::ImageLayout::eTransferSrcOptimal);
    cmd.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eTransfer, {}, {}, {}, to_source);
    uploaded_serial_ = picture->serial;
    pending_ = &staging;
    return true;
}

void View::Submitted(u64 tick) {
    if (pending_) pending_->tick = tick;
    pending_ = nullptr;
}

void View::Destroy(VmaAllocator allocator, Vulkan::Scheduler& scheduler) {
    Release(allocator, scheduler);
}

} // namespace DcpStreamVulkan
