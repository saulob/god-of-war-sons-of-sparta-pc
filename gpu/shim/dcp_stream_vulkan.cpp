// SPDX-License-Identifier: GPL-2.0-or-later
#include "dcp_stream_vulkan.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "dcp_present.h"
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
    Slot* newest = nullptr;
    for (Slot& slot : slots_) {
        if (!slot.pending || slot.tick == 0 || !scheduler.IsFree(slot.tick)) continue;
        slot.pending = false;
        if (!newest || slot.tick > newest->tick) newest = &slot;
    }
    if (!newest) return;
    vmaInvalidateAllocation(allocator, newest->allocation, 0, VK_WHOLE_SIZE);
    const auto* src = static_cast<const uint8_t*>(newest->mapped);
    if (newest->swap) {
        const size_t bytes = size_t(newest->width) * newest->height * 4;
        swapped_.resize(bytes);
        for (size_t i = 0; i < bytes; i += 4) {
            swapped_[i] = src[i + 2];
            swapped_[i + 1] = src[i + 1];
            swapped_[i + 2] = src[i];
            swapped_[i + 3] = src[i + 3];
        }
        DcpStream::HostSubmitFrame(swapped_.data(), newest->width, newest->height, newest->width * 4);
    } else {
        DcpStream::HostSubmitFrame(src, newest->width, newest->height, newest->width * 4);
    }
}

void Capture::Release(VmaAllocator allocator, Vulkan::Scheduler& scheduler) {
    u64 last = 0;
    for (const Slot& slot : slots_) {
        if (slot.pending) last = std::max(last, slot.tick);
    }
    if (last) scheduler.Wait(last);
    for (Slot& slot : slots_) {
        if (slot.buffer) vmaDestroyBuffer(allocator, slot.buffer, slot.allocation);
        slot = {};
    }
    if (image_) vmaDestroyImage(allocator, image_, image_allocation_);
    image_ = {};
    image_allocation_ = {};
    current_ = nullptr;
    swapped_.clear();
}

bool Capture::Ensure(VmaAllocator allocator, vk::Format format, u32 width, u32 height, Vulkan::Scheduler& scheduler) {
    if (image_ && width == width_ && height == height_ && format == format_) return true;
    Release(allocator, scheduler);
    if (!CreateImage(allocator, format, width, height,
                     vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eTransferSrc, image_, image_allocation_)) {
        std::printf("[ONLINE-STREAM] host capture image %ux%u could not be created\n", width, height);
        image_ = {};
        return false;
    }
    for (Slot& slot : slots_) {
        if (!CreateHostBuffer(allocator, size_t(width) * height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, slot.buffer,
                              slot.allocation, slot.mapped)) {
            std::printf("[ONLINE-STREAM] host capture buffer could not be created\n");
            Release(allocator, scheduler);
            return false;
        }
    }
    format_ = format;
    width_ = width;
    height_ = height;
    std::printf("[ONLINE-STREAM] host capture %ux%u\n", width, height);
    return true;
}

bool Capture::Record(vk::CommandBuffer cmd, VmaAllocator allocator, vk::Format format, vk::Image source, u32 source_width,
                     u32 source_height, Vulkan::Scheduler& scheduler) {
    bool swap = false;
    if (!EightBit(format, swap)) {
        if (!format_logged_) std::printf("[ONLINE-STREAM] the swapchain format cannot be streamed\n");
        format_logged_ = true;
        return false;
    }
    uint32_t width = 0, height = 0;
    DcpStream::HostCaptureSize(width, height);
    width = std::clamp<u32>(width & ~1u, 64, 3840);
    height = std::clamp<u32>(height & ~1u, 64, 2160);
    if (source_width == 0 || source_height == 0 || !Ensure(allocator, format, width, height, scheduler)) return false;
    Slot* slot = nullptr;
    for (Slot& candidate : slots_) {
        if (!candidate.pending) {
            slot = &candidate;
            break;
        }
    }
    if (!slot) return false;

    const vk::ImageMemoryBarrier to_destination = Barrier(image_, {}, vk::AccessFlagBits::eTransferWrite,
                                                          vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal);
    cmd.pipelineBarrier(vk::PipelineStageFlagBits::eTopOfPipe, vk::PipelineStageFlagBits::eTransfer, {}, {}, {},
                        to_destination);
    const vk::ClearColorValue black{std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}};
    cmd.clearColorImage(image_, vk::ImageLayout::eTransferDstOptimal, black, kColor);
    const vk::MemoryBarrier cleared{.srcAccessMask = vk::AccessFlagBits::eTransferWrite,
                                    .dstAccessMask = vk::AccessFlagBits::eTransferWrite};
    cmd.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eTransfer, {}, cleared, {}, {});

    const DcpPresent::Region fit = DcpPresent::DestinationRegion({source_width, source_height}, {width, height}, false);
    const vk::ImageBlit blit{
        .srcSubresource = kLayers,
        .srcOffsets = std::array{vk::Offset3D{0, 0, 0}, vk::Offset3D{s32(source_width), s32(source_height), 1}},
        .dstSubresource = kLayers,
        .dstOffsets = std::array{vk::Offset3D{s32(fit.x), s32(fit.y), 0},
                                 vk::Offset3D{s32(fit.x + fit.width), s32(fit.y + fit.height), 1}},
    };
    cmd.blitImage(source, vk::ImageLayout::eTransferSrcOptimal, image_, vk::ImageLayout::eTransferDstOptimal, blit,
                  vk::Filter::eLinear);

    const vk::ImageMemoryBarrier to_source = Barrier(image_, vk::AccessFlagBits::eTransferWrite,
                                                     vk::AccessFlagBits::eTransferRead, vk::ImageLayout::eTransferDstOptimal,
                                                     vk::ImageLayout::eTransferSrcOptimal);
    cmd.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eTransfer, {}, {}, {}, to_source);
    const vk::BufferImageCopy copy{
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource = kLayers,
        .imageOffset = {0, 0, 0},
        .imageExtent = {width, height, 1},
    };
    cmd.copyImageToBuffer(image_, vk::ImageLayout::eTransferSrcOptimal, slot->buffer, copy);
    const vk::MemoryBarrier readable{.srcAccessMask = vk::AccessFlagBits::eTransferWrite,
                                     .dstAccessMask = vk::AccessFlagBits::eHostRead};
    cmd.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eHost, {}, readable, {}, {});
    slot->pending = true;
    slot->swap = swap;
    slot->tick = 0;
    slot->width = width;
    slot->height = height;
    current_ = slot;
    return true;
}

void Capture::Submitted(u64 tick) {
    if (current_) current_->tick = tick;
    current_ = nullptr;
}

void Capture::Destroy(VmaAllocator allocator, Vulkan::Scheduler& scheduler) {
    Release(allocator, scheduler);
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
                     vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eTransferSrc, image_, image_allocation_)) {
        std::printf("[ONLINE-STREAM] guest picture image %ux%u could not be created\n", width, height);
        image_ = {};
        return false;
    }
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
