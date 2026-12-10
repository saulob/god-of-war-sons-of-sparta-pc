// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/debug.h"
#include "common/device_lost.h"
#include "common/elf_info.h"
#include "common/gpu_trace.h"
#include "common/io_file.h"
#include "common/path_util.h"
#include "common/singleton.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "sdl_window.h"
#include "startup_phase.h"
#include "startup_overlay.h"
#include "video_core/allocation_fallback.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderdoc.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "dcp_overlay.h"
#include "dcp_present.h"
#include "dcp_settings.h"
#include "dcp_startup_watch.h"
#include "dcp_stream.h"
#include "dcp_stream_vulkan.h"
#include "dcp_graphics.h"
#include "dcp_ultrawide_sides.h"
#include "dcp_water_diag.h"
#include "local_game.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/texture_cache/image.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <csetjmp>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <span>
#include <sstream>
#include <system_error>
#include <vector>
#include <vk_mem_alloc.h>
#ifdef MemoryBarrier
#undef MemoryBarrier // winnt.h macro (through fmt), clashes with vk::MemoryBarrier
#endif

namespace {
// Set by the guest's True Ultrawide hooks (src/ultrawide_hooks.c), once per guest frame.
std::atomic<bool> g_ultrawide_side_mask{false};

void PublishLocalGame(VmaAllocator allocator) {
    sos::local_game::host_pictures.store(DcpStream::GuestShownFrames(), std::memory_order_relaxed);
    static std::atomic<u32> calls{0};
    if (calls.fetch_add(1, std::memory_order_relaxed) % 60 != 0) return;
    const VkPhysicalDeviceMemoryProperties* memory = nullptr;
    vmaGetMemoryProperties(allocator, &memory);
    VmaBudget budgets[VK_MAX_MEMORY_HEAPS]{};
    vmaGetHeapBudgets(allocator, budgets);
    uint64_t used = 0;
    for (u32 heap = 0; heap < memory->memoryHeapCount; ++heap) {
        if (memory->memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) used += budgets[heap].usage;
    }
    sos::local_game::gpu_bytes.store(used, std::memory_order_relaxed);
}
} // namespace

bool DcpUltrawide::SideMaskWanted() {
    return g_ultrawide_side_mask.load(std::memory_order_relaxed);
}

namespace Vulkan {

void Presenter::ReportCompilerStats() {
    rasterizer->GetPipelineCache().ReportCompilerStats();
}

bool CanBlitToSwapchain(const vk::PhysicalDevice physical_device, vk::Format format) {
    const vk::FormatProperties props{physical_device.getFormatProperties(format)};
    return static_cast<bool>(props.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitDst);
}

[[nodiscard]] vk::ImageSubresourceLayers MakeImageSubresourceLayers() {
    return vk::ImageSubresourceLayers{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
}

[[nodiscard]] vk::ImageBlit MakeImageBlit(s32 frame_width, s32 frame_height, s32 dst_width,
                                          s32 dst_height, s32 offset_x, s32 offset_y) {
    return vk::ImageBlit{
        .srcSubresource = MakeImageSubresourceLayers(),
        .srcOffsets =
            std::array{
                vk::Offset3D{
                    .x = 0,
                    .y = 0,
                    .z = 0,
                },
                vk::Offset3D{
                    .x = frame_width,
                    .y = frame_height,
                    .z = 1,
                },
            },
        .dstSubresource = MakeImageSubresourceLayers(),
        .dstOffsets =
            std::array{
                vk::Offset3D{
                    .x = offset_x,
                    .y = offset_y,
                    .z = 0,
                },
                vk::Offset3D{
                    .x = offset_x + dst_width,
                    .y = offset_y + dst_height,
                    .z = 1,
                },
            },
    };
}

Presenter::Presenter(Frontend::WindowSDL& window_, AmdGpu::Liverpool* liverpool_)
    : window{window_}, liverpool{liverpool_},
      instance{window, EmulatorSettings.GetGpuId(), EmulatorSettings.IsVkValidationEnabled(),
               EmulatorSettings.IsVkCrashDiagnosticEnabled()},
      draw_scheduler{instance, true},
      present_scheduler{instance, false, Common::DeviceLost::Timeline::Present},
      flip_scheduler{instance, false, Common::DeviceLost::Timeline::Flip},
      swapchain{instance, window}, runtime{instance, draw_scheduler},
      rasterizer{std::make_unique<Rasterizer>(instance, draw_scheduler, runtime, liverpool)},
      texture_cache{rasterizer->GetTextureCache()} {
    const u32 num_images = swapchain.GetImageCount();
    const vk::Device device = instance.GetDevice();

    // Create presentation frames.
    present_frames.resize(num_images);
    for (u32 i = 0; i < num_images; i++) {
        Frame& frame = present_frames[i];
        frame.id = i;
        auto fence = Check<"create present done fence">(
            device.createFence({.flags = vk::FenceCreateFlagBits::eSignaled}));
        frame.present_done = fence;
        free_queue.push_back(&frame);
    }

    fsr_pass.Create(device, instance.GetAllocator(), num_images);
    smaa_pass.Create(device, instance.GetAllocator());
    pp_pass.Create(device, swapchain.GetSurfaceFormat().format);
    DcpOverlay::Init(instance, swapchain.GetSurfaceFormat().format, num_images);

    if (instance.GetPipelineBinaryGlobalKey().keySize != 0) {
        rasterizer->GetPipelineCache().StartOnDemand();
        return;
    }

    // Without pipeline binaries the cached pipelines load while the game runs (a corner note shows
    // the progress); when that cannot start, a loading screen shows the warm-up instead of a black window.
    if (rasterizer->GetPipelineCache().StartBackgroundWarmUp()) {
        return;
    }
    // dcp: its own startup stage: a first-run warm-up on a Steam Deck can outlast the swapchain creation budget.
    sos_startup_phase("pipeline cache warm-up");
    DcpOverlay::SetLoading(true, 0, 0);
    PresentLoadingFrame();
    auto last = std::chrono::steady_clock::now();
    u32 warmed = 0, warm_total = 0;
    rasterizer->GetPipelineCache().WarmUp([&](u32 done, u32 total) {
        warmed = done;
        warm_total = total;
        const auto now = std::chrono::steady_clock::now();
        if (now - last < std::chrono::milliseconds(250)) {
            return;
        }
        last = now;
        DcpOverlay::SetLoading(true, done, total);
        PresentLoadingFrame();
    });
    DcpOverlay::SetLoading(false, 0, 0);
    sos_startup_stage_result("pipeline cache warm-up", 1, "%u of %u pipelines", warmed, warm_total);

}

Presenter::~Presenter() {

    draw_scheduler.Finish();
    present_scheduler.Finish();
    flip_scheduler.Finish();
    stream_capture.Destroy(instance.GetDevice(), instance.GetAllocator(), draw_scheduler);
    stream_view.Destroy(instance.GetAllocator(), present_scheduler);
    Check(draw_scheduler.CommandBuffer().reset());
    Check(present_scheduler.CommandBuffer().reset());
    Check(flip_scheduler.CommandBuffer().reset());

    const vk::Device device = instance.GetDevice();
    for (auto& frame : present_frames) {
        vmaDestroyImage(instance.GetAllocator(), frame.image, frame.allocation);
        device.destroyImageView(frame.image_view);
        device.destroyFence(frame.present_done);
    }
}

bool Presenter::IsVideoOutSurface(const AmdGpu::ColorBuffer& color_buffer) const {
    return std::ranges::find(vo_buffers_addr, color_buffer.Address()) != vo_buffers_addr.cend();
}

void Presenter::RecreateFrame(Frame* frame, u32 width, u32 height) {
    const vk::Device device = instance.GetDevice();
    if (frame->image_view) {
        device.destroyImageView(frame->image_view);
    }
    if (frame->image) {
        vmaDestroyImage(instance.GetAllocator(), frame->image, frame->allocation);
    }

    const vk::Format format = swapchain.GetSurfaceFormat().format;
    const vk::ImageCreateInfo image_info = {
        .flags = vk::ImageCreateFlagBits::eMutableFormat,
        .imageType = vk::ImageType::e2D,
        .format = format,
        .extent = {width, height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst |
                 vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eSampled,
    };

    VmaAllocationCreateInfo alloc_info = {
        .flags = VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
        .requiredFlags = 0,
        .preferredFlags = 0,
        .pool = VK_NULL_HANDLE,
        .pUserData = nullptr,
    };

    VkImage unsafe_image{};
    VkImageCreateInfo unsafe_image_info = static_cast<VkImageCreateInfo>(image_info);

    // A full card keeps the frame over budget, then in system memory, like every other image.
    constexpr std::array<u32, 3> stages{0, 1, 2};
    const auto allocation = VideoCore::AllocateWithFallback(stages, [&](u32 stage) {
        if (stage >= 1) {
            alloc_info.flags &= ~VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT;
        }
        if (stage == 2) {
            alloc_info.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
        }
        return vk::Result{vmaCreateImage(instance.GetAllocator(), &unsafe_image_info, &alloc_info,
                                         &unsafe_image, &frame->allocation, nullptr)};
    });
    if (allocation.result != vk::Result::eSuccess) [[unlikely]] {
        Common::DeviceLost::Global().OnResult(Common::DeviceLost::Operation::Checked, "frame image",
                                              s32(allocation.result), 0);
        LOG_CRITICAL(Render_Vulkan, "Failed allocating texture with error {}",
                     vk::to_string(allocation.result));
        Common::GpuTrace::VulkanFailure("frameimg", s32(allocation.result), 0, Common::DeviceLost::Timeline::Present);
        UNREACHABLE();
    }
    if (allocation.candidate != 0) {
        Common::GpuTrace::Record(Common::GpuTrace::Event::AllocationFallback, width, height,
                                 u64(allocation.candidate == 1 ? Common::GpuTrace::Fallback::ImageOverBudget
                                                               : Common::GpuTrace::Fallback::ImageInSystemMemory));
    }
    if (VideoCore::RecordFallback(VideoCore::Telemetry(), VideoCore::AllocationCategory::FrameImage,
                                  u64(width) * height * 4, 0, allocation,
                                  [](u32 stage) { return stage == 1; })) {
        LOG_WARNING(Render_Vulkan, "Frame image {}x{} allocated {}", width, height,
                    allocation.candidate == 1 ? "over the memory budget" : "in system memory");
    }
    frame->image = vk::Image{unsafe_image};
    SetObjectName(device, frame->image, "Frame image #{}", frame->id);

    const vk::ImageViewCreateInfo view_info = {
        .image = frame->image,
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .subresourceRange{
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = 1,
        },
    };
    auto view = Check<"create frame image view">(device.createImageView(view_info));
    frame->image_view = view;
    frame->width = width;
    frame->height = height;

    frame->is_hdr = swapchain.GetHDR();
}

void Presenter::WaitFrameFence(Frame* frame, const char* site) {
    const vk::Device device = instance.GetDevice();
    const s32 result = Common::DeviceLost::WaitWhileHealthy(
        Common::DeviceLost::Global(), Common::DeviceLost::Operation::WaitForFences, site, 0,
        Common::DeviceLost::Timeline::Present, [&] {
            return device.waitForFences(frame->present_done, false,
                                        Common::DeviceLost::WaitSliceNanoseconds);
        });
    if (result != Common::DeviceLost::Success) {
        Common::GpuTrace::VulkanFailure(site, result, 0, Common::DeviceLost::Timeline::Present);
        UNREACHABLE_MSG("Frame fence wait failed ({}): {}", site,
                        vk::to_string(vk::Result(result)));
    }
}

Frame* Presenter::PrepareLastFrame() {
    // dcp: the last frame is already back in the free queue. It is taken out while it is shown again, or the GPU
    // thread could draw into it or recreate it (a window size change) under the present thread. When the GPU
    // thread has taken it already, a new frame is on its way and nothing is redrawn.
    Frame* frame = nullptr;
    {
        std::scoped_lock lock{free_mutex};
        const auto it = std::ranges::find(free_queue, last_submit_frame);
        if (last_submit_frame == nullptr || it == free_queue.end()) {
            return nullptr;
        }
        free_queue.erase(it);
        frame = last_submit_frame;
        NoteFreeQueue(frame, 'L');
    }

    WaitFrameFence(frame, "frmfence");

    auto& scheduler = flip_scheduler;
    scheduler.EndRendering();
    const auto cmdbuf = scheduler.CommandBuffer();

    const auto frame_subresources = vk::ImageSubresourceRange{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = VK_REMAINING_ARRAY_LAYERS,
    };

    const auto pre_barrier =
        vk::ImageMemoryBarrier2{.srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
                                .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
                                .oldLayout = vk::ImageLayout::eGeneral,
                                .newLayout = vk::ImageLayout::eGeneral,
                                .image = frame->image,
                                .subresourceRange{frame_subresources}};

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    // Flush frame creation commands.
    frame->ready_semaphore = scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = scheduler.CurrentTick();
    SubmitInfo info{};
    scheduler.Flush(info);
    return frame;
}

static vk::Format GetFrameViewFormat(const Libraries::VideoOut::PixelFormat format) {
    switch (format) {
    case Libraries::VideoOut::PixelFormat::A8B8G8R8Srgb:
        return vk::Format::eR8G8B8A8Srgb;
    case Libraries::VideoOut::PixelFormat::A8R8G8B8Srgb:
        return vk::Format::eB8G8R8A8Srgb;
    case Libraries::VideoOut::PixelFormat::A2R10G10B10:
    case Libraries::VideoOut::PixelFormat::A2R10G10B10Srgb:
    case Libraries::VideoOut::PixelFormat::A2R10G10B10Bt2020Pq:
        return vk::Format::eA2R10G10B10UnormPack32;
    default:
        break;
    }
    UNREACHABLE_MSG("Unknown format={}", static_cast<u32>(format));
    return {};
}

Frame* Presenter::PrepareFrame(const Libraries::VideoOut::BufferAttributeGroup& attribute,
                               VAddr cpu_address) {
    auto desc = VideoCore::TextureCache::ImageDesc{attribute, cpu_address};
    const auto image_id = texture_cache.FindImage(desc);
    texture_cache.UpdateImage(image_id);

    Frame* frame = GetRenderFrame();

    const auto frame_subresources = vk::ImageSubresourceRange{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = VK_REMAINING_ARRAY_LAYERS,
    };

    const auto pre_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .image = frame->image,
        .subresourceRange{frame_subresources},
    };

    draw_scheduler.EndRendering();
    const auto cmdbuf = draw_scheduler.CommandBuffer();
    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    VideoCore::ImageViewInfo view_info{};
    view_info.format = GetFrameViewFormat(attribute.attrib.pixel_format);
    // Exclude alpha from output frame to avoid blending with UI.
    view_info.mapping.a = vk::ComponentSwizzle::eOne;

    auto& image = texture_cache.GetImage(image_id);
    vk::ImageView image_view = *image.FindView(view_info).image_view;
    const vk::Extent2D image_size{image.info.size.width, image.info.size.height};
    runtime.Transit(&image, vk::ImageLayout::eShaderReadOnlyOptimal,
                    vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead);
    runtime.FlushBarriers();
    expected_ratio = static_cast<float>(image_size.width) / static_cast<float>(image_size.height);
    if (DcpPresent::g_progress.videoout_images.fetch_add(1, std::memory_order_relaxed) == 0 &&
        DcpPresent::GamescopeSession()) {
        std::printf("Presenter diagnostic: first VideoOut image %ux%u\n", image_size.width, image_size.height);
    }

    // SMAA, FSR 1, RCAS and its strength follow the settings every frame.
    const auto& graphics = DcpSettings::Get();
    // Vulkan has no sRGB variant of the 10-bit format, so an A2R10G10B10Srgb buffer reaches
    // the post process pass still sRGB encoded and has to be decoded there instead.
    pp_settings.srgb_input =
        attribute.attrib.pixel_format == Libraries::VideoOut::PixelFormat::A2R10G10B10Srgb;
    if (graphics.smaa) {
        image_view = smaa_pass.Render(cmdbuf, draw_scheduler, image_view, image_size, !pp_settings.srgb_input);
    }
    // The host's stream is the game's own image at the game's own size: it takes the post-process pass once more into a
    // capture image of the stream's size, before FSR and RCAS (which work at the window's size) and before any overlay or
    // notice (which only the swapchain image gets). The window never decides what is sent.
    DcpStream::HostNoteSource(image_size.width, image_size.height);
    bool stream_recorded = false;
    if (DcpStream::HostWantsFrame()) {
        DcpStreamVulkan::Capture::Target capture_target;
        stream_recorded = stream_capture.Begin(cmdbuf, instance.GetDevice(), instance.GetAllocator(),
                                               swapchain.GetSurfaceFormat().format, draw_scheduler, capture_target);
        if (stream_recorded) {
            Frame capture_frame{};
            capture_frame.width = capture_target.width;
            capture_frame.height = capture_target.height;
            capture_frame.image = capture_target.image;
            capture_frame.image_view = capture_target.view;
            pp_pass.Render(cmdbuf, image_view, image_size, capture_frame, pp_settings);
            stream_capture.End(cmdbuf);
        }
        DcpStream::HostNoteOffer(stream_recorded);
    }
    fsr_settings.enable = graphics.fsr1;
    fsr_settings.use_rcas = graphics.rcas;
    fsr_settings.rcas_attenuation = DcpGraphics::RcasAttenuation(graphics.rcas_strength);
    DcpSettings::Get().image_width = int(image_size.width);
    DcpSettings::Get().image_height = int(image_size.height);
    {
        struct PostProcessReport {
            u32 image_width, image_height, window_width, window_height;
            bool smaa, fsr, rcas;
            bool operator==(const PostProcessReport&) const = default;
        };
        static PostProcessReport reported{};
        const auto plan = DcpGraphics::PlanPostProcess(graphics.smaa, fsr_settings.enable, fsr_settings.use_rcas,
                                                       int(image_size.width), int(image_size.height),
                                                       int(frame->width), int(frame->height));
        const PostProcessReport now{image_size.width, image_size.height, frame->width, frame->height,
                                    plan.smaa, plan.fsr_pass, plan.rcas};
        if (!(now == reported)) {
            reported = now;
            std::printf("GPU: game image %ux%u, window %ux%u, SMAA pass %s, FSR 1 pass %s, RCAS %s\n",
                        now.image_width, now.image_height, now.window_width, now.window_height,
                        plan.smaa ? "on" : "off", plan.fsr_pass ? "on" : "off", plan.rcas ? "on" : "off");
        }
    }
    DcpSettings::Get().window_width = int(frame->width);
    DcpSettings::Get().window_height = int(frame->height);
    DcpSettings::Get().rcas_applied =
        DcpGraphics::PlanPostProcess(graphics.smaa, fsr_settings.enable, fsr_settings.use_rcas,
                                     int(image_size.width), int(image_size.height), int(frame->width),
                                     int(frame->height)).rcas;
    image_view = fsr_pass.Render(cmdbuf, image_view, image_size, {frame->width, frame->height},
                                 fsr_settings, frame->is_hdr);

    pp_pass.Render(cmdbuf, image_view, image_size, *frame, pp_settings);

    // Flush frame creation commands.
    frame->ready_semaphore = draw_scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = draw_scheduler.CurrentTick();
    SubmitInfo info{};
    draw_scheduler.Flush(info);
    if (stream_recorded) {
        stream_capture.Submitted(frame->ready_tick);
    }

    // dcp: the GPU command thread runs at most one guest frame ahead of the GPU. Without the bound it
    // ran ahead and then blocked wherever a resource ran out, so flips (and the game's frame timing)
    // came in bursts.
    if (previous_frame_tick) {
        draw_scheduler.Wait(previous_frame_tick);
    }
    previous_frame_tick = frame->ready_tick;
    // The previous frame's work is done now, and so is its capture.
    stream_capture.Harvest(draw_scheduler, instance.GetAllocator());
    return frame;
}

Frame* Presenter::PrepareBlankFrame(bool present_thread) {
    // Request a free presentation frame.
    Frame* frame = GetRenderFrame();

    auto& scheduler = present_thread ? present_scheduler : draw_scheduler;
    scheduler.EndRendering();

    const auto cmdbuf = scheduler.CommandBuffer();

    constexpr vk::ImageSubresourceRange simple_subresource = {
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .levelCount = 1,
        .layerCount = 1,
    };
    const auto pre_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .image = frame->image,
        .subresourceRange = simple_subresource,
    };

    const auto post_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
        .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .newLayout = vk::ImageLayout::eGeneral,
        .image = frame->image,
        .subresourceRange = simple_subresource,
    };

    const vk::RenderingAttachmentInfo attachment = {
        .imageView = frame->image_view,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    const vk::RenderingInfo rendering_info = {
        .renderArea =
            {
                .extent = {frame->width, frame->height},
            },
        .layerCount = 1,
        .colorAttachmentCount = 1u,
        .pColorAttachments = &attachment,
    };

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    cmdbuf.beginRendering(rendering_info);
    cmdbuf.endRendering();

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &post_barrier,
    });

    // Flush frame creation commands.
    frame->ready_semaphore = scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = scheduler.CurrentTick();
    SubmitInfo info{};
    scheduler.Flush(info);
    return frame;
}

void Presenter::PresentLoadingFrame() {
    // Nothing to show on a minimized or hidden window, and FIFO may block a present to it.
    if (!GateVisibility().Visible() || window.GetWidth() == 0 || window.GetHeight() == 0) {
        return;
    }
    swapchain.UpdateVsync();
    if (window.GetWidth() != swapchain.GetWidth() || window.GetHeight() != swapchain.GetHeight() ||
        swapchain.NeedsRecreation()) {
        if (!swapchain.Recreate(window.GetWidth(), window.GetHeight())) {
            return;
        }
    }
    if (!swapchain.AcquireNextImage()) {
        return;
    }
    const vk::Image image = swapchain.Image();
    const vk::Extent2D extent = swapchain.GetExtent();
    const auto cmdbuf = present_scheduler.CommandBuffer();
    const vk::ImageSubresourceRange range{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .levelCount = 1,
        .layerCount = VK_REMAINING_ARRAY_LAYERS,
    };
    const auto barrier = [&](vk::ImageLayout from, vk::ImageLayout to, vk::AccessFlags src,
                             vk::AccessFlags dst) {
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                               vk::PipelineStageFlagBits::eAllCommands, {}, {}, {},
                               vk::ImageMemoryBarrier{
                                   .srcAccessMask = src,
                                   .dstAccessMask = dst,
                                   .oldLayout = from,
                                   .newLayout = to,
                                   .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .image = image,
                                   .subresourceRange = range,
                               });
    };
    barrier(vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal, {},
            vk::AccessFlagBits::eTransferWrite);
    cmdbuf.clearColorImage(image, vk::ImageLayout::eTransferDstOptimal,
                           vk::ClearColorValue{std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}},
                           range);
    barrier(vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eColorAttachmentOptimal,
            vk::AccessFlagBits::eTransferWrite, vk::AccessFlagBits::eColorAttachmentWrite);
    DcpOverlay::Render(cmdbuf, swapchain.ImageView(), extent);
    barrier(vk::ImageLayout::eColorAttachmentOptimal, vk::ImageLayout::ePresentSrcKHR,
            vk::AccessFlagBits::eColorAttachmentWrite, {});
    SubmitInfo info{};
    info.AddWait(swapchain.GetImageAcquiredSemaphore());
    info.AddSignal(swapchain.GetPresentReadySemaphore());
    present_scheduler.Flush(info);
    bool presented;
    {
        std::scoped_lock submit_lock{Scheduler::submit_mutex};
        presented = swapchain.Present();
    }
    sos_startup_overlay_presented(presented, false);
    // A few frames a second during start-up: waiting keeps semaphores and the swapchain simple.
    present_scheduler.Finish();
}

/// Blacks out the ultrawide side areas of the already-blitted swapchain picture, the real loading or saving fade or
/// the fixed-screen transition fallback asked for it: nothing after this, only the layout transition to present,
/// can put colour back into them. `attachment` must already be bound as colour attachment 0, `eColorAttachmentOptimal`.
void PresentUltrawideSideMask(vk::CommandBuffer cmdbuf, vk::ImageView attachment, s32 width, s32 height,
                              s32 offset_x, s32 offset_y) {
    const bool wanted = g_ultrawide_side_mask.load(std::memory_order_relaxed) && width > 0 && height > 0;
    const auto sides = wanted ? DcpUltrawide::SidesOf({u32(width), u32(height)}) : DcpUltrawide::SideAreas{};
    if (sides.left.Empty()) {
        return;
    }
    const auto to_rect = [&](const DcpUltrawide::Rect& r) {
        return vk::ClearRect{
            .rect = {{offset_x + s32(r.left), offset_y + s32(r.top)}, {r.right - r.left, r.bottom - r.top}},
            .baseArrayLayer = 0,
            .layerCount = 1,
        };
    };
    const vk::ClearColorValue black{std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}};
    const vk::ClearAttachment clear_colour{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .colorAttachment = 0,
        .clearValue = {.color = black},
    };
    const std::array rects{to_rect(sides.left), to_rect(sides.right)};
    const vk::RenderingAttachmentInfo attachment_info{
        .imageView = attachment,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    const vk::RenderingInfo rendering_info{
        .renderArea = {{0, 0}, {u32(offset_x) + u32(width), u32(offset_y) + u32(height)}},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &attachment_info,
    };
    cmdbuf.beginRendering(rendering_info);
    cmdbuf.clearAttachments(std::array{clear_colour}, rects);
    cmdbuf.endRendering();
}

void Presenter::ReportPresentGeometry(const Frame* frame, vk::Extent2D extent, const vk::ImageBlit& blit,
                                      bool stretch, bool repeated) {
    auto& progress = DcpPresent::g_progress;
    const u64 present = progress.blitted.fetch_add(1, std::memory_order_relaxed) + 1;
    const DcpPresent::Size source{u32(DcpSettings::Get().image_width.load()), u32(DcpSettings::Get().image_height.load())};
    const DcpPresent::Region destination{blit.dstOffsets[0].x, blit.dstOffsets[0].y,
                                         u32(blit.dstOffsets[1].x - blit.dstOffsets[0].x),
                                         u32(blit.dstOffsets[1].y - blit.dstOffsets[0].y)};
    progress.source_size = DcpPresent::Pack(source);
    progress.destination_size = DcpPresent::Pack({destination.width, destination.height});
    if (!DcpPresent::GamescopeSession()) {
        return;
    }
    static DcpPresent::GeometryReporter reporter;
    const DcpPresent::PresentGeometry geometry{source,
                                               {frame->width, frame->height},
                                               {extent.width, extent.height},
                                               {u32(window.GetWidth()), u32(window.GetHeight())},
                                               destination,
                                               stretch};
    if (reporter.Observe(present, geometry)) {
        std::printf("Presenter diagnostic: present %llu source=%ux%u frame=%ux%u swapchain=%ux%u destination=%d,%d %ux%u "
                    "mode=%s window_pixels=%ux%u%s\n",
                    static_cast<unsigned long long>(present), source.width, source.height, frame->width, frame->height,
                    extent.width, extent.height, destination.x, destination.y, destination.width, destination.height,
                    stretch ? "stretch" : "fit", geometry.window.width, geometry.window.height,
                    repeated ? " repeated" : "");
    }
}

void Presenter::Present(Frame* frame, bool is_reusing_frame, bool is_game_frame) {
    const bool startup_ready = !is_reusing_frame && is_game_frame && sos_startup_overlay_state() == SOS_OVERLAY_READY;
    // Free the frame for reuse (a reused frame was taken out of the queue by PrepareLastFrame).
    const auto free_frame = [&] {
        std::scoped_lock fl{free_mutex};
        if (!is_reusing_frame) {
            last_submit_frame = frame;
        }
        free_queue.push_back(frame);
        NoteFreeQueue(frame, 'P');
        free_cv.notify_one();
    };
    {
        std::scoped_lock fl{free_mutex};
        CheckFreeQueueFrame(frame, "Present");
    }

    // A minimized or hidden window, or a surface without area (a minimized window on Windows is 0x0 while SDL keeps its
    // last size), gets no acquire, no commands and no present: the frame goes back to the free queue and the guest's
    // flips and vblanks go on. A FIFO present to a hidden window may block, and it would block under the submit lock.
    if (!CanPresent()) {
        free_frame();
        return;
    }

    // Recreate the swapchain if the window was resized, presentation just resumed, or a recreation is pending (one an
    // empty surface or a lost one held back).
    swapchain.UpdateVsync();
    if (window.GetWidth() != swapchain.GetWidth() || window.GetHeight() != swapchain.GetHeight() ||
        swapchain.NeedsRecreation()) {
        if (!RecreateSwapchain()) {
            free_frame();
            return;
        }
    }

    bool acquired;
    {
        DcpStartupWatch::WaitScope wait{DcpStartupWatch::Acquire};
        acquired = swapchain.AcquireNextImage();
    }
    if (!acquired) {
        if (!RecreateSwapchain()) {
            free_frame();
            return;
        }
        if (!swapchain.AcquireNextImage()) {
            // User resizes the window too fast and GPU can't keep up. Skip this frame.
            LOG_WARNING(Render_Vulkan, "Skipping frame!");
            free_frame();
            return;
        }
    }

    // Reset fence for queue submission. Do it here instead of GetRenderFrame() because we may
    // skip frame because of slow swapchain recreation. If a frame skip occurs, we skip signal
    // the frame's present fence and future GetRenderFrame() call will hang waiting for this frame.
    const auto reset_result = instance.GetDevice().resetFences(frame->present_done);
    ASSERT_MSG(reset_result == vk::Result::eSuccess,
               "Unexpected error resetting present done fence: {}", vk::to_string(reset_result));

    // The game frame is blitted (letterboxed) straight into the swapchain image.
    const vk::Image swapchain_image = swapchain.Image();
    auto& scheduler = present_scheduler;
    const auto cmdbuf = scheduler.CommandBuffer();

    if (EmulatorSettings.IsVkHostMarkersEnabled() && DebugLabelsAvailable()) {
        cmdbuf.beginDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
            .pLabelName = "Present",
        });
    }

    bool stream_watching = false;
    {
        const vk::Extent2D extent = swapchain.GetExtent();
        SetExpectedGameSize(s32(extent.width), s32(extent.height));
        // A guest shows the host's picture instead of the local game's frame.
        stream_watching = DcpStream::GuestLive() &&
                          stream_view.Prepare(cmdbuf, instance.GetAllocator(), swapchain.GetSurfaceFormat().format, present_scheduler);
        const vk::ImageSubresourceRange color_range{
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = VK_REMAINING_ARRAY_LAYERS,
        };
        const std::array pre_barriers{
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eNone,
                .dstAccessMask = vk::AccessFlagBits::eTransferWrite,
                .oldLayout = vk::ImageLayout::eUndefined,
                .newLayout = vk::ImageLayout::eTransferDstOptimal,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = swapchain_image,
                .subresourceRange = color_range,
            },
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                .dstAccessMask = vk::AccessFlagBits::eTransferRead,
                .oldLayout = vk::ImageLayout::eGeneral,
                .newLayout = vk::ImageLayout::eTransferSrcOptimal,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = frame->image,
                .subresourceRange = color_range,
            },
        };
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                               vk::PipelineStageFlagBits::eTransfer, vk::DependencyFlagBits::eByRegion,
                               {}, {}, pre_barriers);
        const vk::ClearColorValue black{std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}};
        cmdbuf.clearColorImage(swapchain_image, vk::ImageLayout::eTransferDstOptimal, black, color_range);
        const vk::MemoryBarrier clear_done{
            .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
            .dstAccessMask = vk::AccessFlagBits::eTransferWrite,
        };
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eTransfer,
                               vk::DependencyFlagBits::eByRegion, clear_done, {}, {});
        const bool stretch = DcpSettings::Get().presentation.load() == DcpGraphics::Stretch;
        const u32 shown_width = stream_watching ? stream_view.width() : frame->width;
        const u32 shown_height = stream_watching ? stream_view.height() : frame->height;
        const DcpPresent::Region destination = DcpPresent::DestinationRegion(
            {shown_width, shown_height}, {extent.width, extent.height}, stretch);
        const vk::ImageBlit blit = MakeImageBlit(shown_width, shown_height, s32(destination.width),
                                                 s32(destination.height), destination.x, destination.y);
        cmdbuf.blitImage(stream_watching ? stream_view.image() : frame->image, vk::ImageLayout::eTransferSrcOptimal,
                         swapchain_image, vk::ImageLayout::eTransferDstOptimal, blit, vk::Filter::eLinear);
        ReportPresentGeometry(frame, extent, blit, stretch, is_reusing_frame);
        // The overlay and the ultrawide side mask over the frame, at display resolution: both need the swapchain
        // image as a colour attachment, so every path goes through it now.
        const bool overlay = DcpOverlay::Visible();
        const std::array post_barriers{
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
                .dstAccessMask = vk::AccessFlagBits::eColorAttachmentRead |
                                 vk::AccessFlagBits::eColorAttachmentWrite,
                .oldLayout = vk::ImageLayout::eTransferDstOptimal,
                .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = swapchain_image,
                .subresourceRange = color_range,
            },
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eTransferRead,
                .dstAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                .oldLayout = vk::ImageLayout::eTransferSrcOptimal,
                .newLayout = vk::ImageLayout::eGeneral,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = frame->image,
                .subresourceRange = color_range,
            },
        };
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
                               vk::PipelineStageFlagBits::eAllCommands,
                               vk::DependencyFlagBits::eByRegion, {}, {}, post_barriers);
        PresentUltrawideSideMask(cmdbuf, swapchain.ImageView(), blit.dstOffsets[1].x - blit.dstOffsets[0].x,
                                 blit.dstOffsets[1].y - blit.dstOffsets[0].y, blit.dstOffsets[0].x,
                                 blit.dstOffsets[0].y);
        // A paced local game flips rarely; the online pump keeps the display's rate on the redraws.
        if (is_game_frame && (!is_reusing_frame || sos::local_game::paced.load())) {
            DcpOverlay::LogPresent();
            PublishLocalGame(instance.GetAllocator());
        }
        if (overlay) {
            DcpOverlay::SetContentRegion(float(blit.dstOffsets[0].x), float(blit.dstOffsets[0].y),
                                         float(blit.dstOffsets[1].x), float(blit.dstOffsets[1].y));
            DcpOverlay::Render(cmdbuf, swapchain.ImageView(), extent);
        }
        const vk::ImageMemoryBarrier to_present{
            .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
            .dstAccessMask = vk::AccessFlagBits::eNone,
            .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .newLayout = vk::ImageLayout::ePresentSrcKHR,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = swapchain_image,
            .subresourceRange = color_range,
        };
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
                               vk::PipelineStageFlagBits::eBottomOfPipe,
                               vk::DependencyFlagBits::eByRegion, {}, {}, to_present);
    }
    if (EmulatorSettings.IsVkHostMarkersEnabled() && DebugLabelsAvailable()) {
        cmdbuf.endDebugUtilsLabelEXT();
    }

    // Flush vulkan commands.

    SubmitInfo info{};
    info.AddWait(swapchain.GetImageAcquiredSemaphore());
    info.AddWait(frame->ready_semaphore, frame->ready_tick);
    info.AddSignal(swapchain.GetPresentReadySemaphore());
    info.AddSignal(frame->present_done);
    const u64 submitted_tick = scheduler.CurrentTick();
    scheduler.Flush(info);
    if (stream_watching) stream_view.Submitted(submitted_tick);

    // Present to swapchain. Recreation takes the submit lock itself (Swapchain::Destroy).
    bool presented;
    {
        std::scoped_lock submit_lock{Scheduler::submit_mutex};
        DcpStartupWatch::WaitScope wait{DcpStartupWatch::QueuePresent};
        presented = swapchain.Present();
    }
    if (presented) {
        if (gate.Presented()) {
            LogLifecycle("presenting resumed");
        }
    } else {
        RecreateSwapchain();
    }
    sos_startup_overlay_presented(presented, startup_ready);

    free_frame();
    if (!is_reusing_frame && is_game_frame) {
        DebugState.IncFlipFrameNum();
        DcpWaterDiag::CountFrame();
    }
}

DcpPresent::WindowVisibility Presenter::GateVisibility() const {
    // Gamescope has no minimize of its own to follow: presenting there never pauses for SDL's visibility.
    return DcpPresent::GamescopeSession() ? DcpPresent::WindowVisibility{} : window.Visibility();
}

// Swap thread. Normally two relaxed loads and no Vulkan call: the surface is only queried while presentation is
// suspended or a recreation is pending.
bool Presenter::CanPresent() {
    const bool check_surface = gate.Suspended() || swapchain.NeedsRecreation();
    const auto step = gate.Update({GateVisibility(), u32(std::max(window.GetWidth(), 0)),
                                   u32(std::max(window.GetHeight(), 0)), check_surface && !swapchain.SurfaceHasArea()});
    if (step.transition) {
        if (step.recreate) {
            LogLifecycle("window restored, recreating the swapchain");
        } else {
            char what[96];
            std::snprintf(what, sizeof(what), "window %s, presenting paused", DcpPresent::LifecycleName(step.lifecycle));
            LogLifecycle(what);
        }
    }
    if (step.recreate) {
        swapchain.RequestRecreation();
    }
    return step.present;
}

// False with the frame to be dropped: no window area (the recreation stays pending) or no surface area.
bool Presenter::RecreateSwapchain() {
    if (window.GetWidth() == 0 || window.GetHeight() == 0) {
        swapchain.RequestRecreation();
        return false;
    }
    if (!swapchain.Recreate(window.GetWidth(), window.GetHeight())) {
        if (gate.SurfaceUnavailable().transition) {
            LogLifecycle("window surface has no area, presenting paused");
        }
        return false;
    }
    return true;
}

void Presenter::LogLifecycle(const char* what) {
    switch (lifecycle_log.Observe(true)) {
    case DcpPresent::LifecycleLog::Action::Log:
        std::printf("Presenter: %s (window %dx%d, swapchain %ux%u)\n", what, window.GetWidth(), window.GetHeight(),
                    swapchain.GetExtent().width, swapchain.GetExtent().height);
        break;
    case DcpPresent::LifecycleLog::Action::LastNote:
        std::printf("Presenter: further window lifecycle changes are not logged\n");
        break;
    case DcpPresent::LifecycleLog::Action::None:
        break;
    }
}

void Presenter::RetireFrame(Frame* frame) {
    std::scoped_lock fl{free_mutex};
    CheckFreeQueueFrame(frame, "RetireFrame");
    last_submit_frame = frame;
    free_queue.push_back(frame);
    NoteFreeQueue(frame, 'R');
    free_cv.notify_one();
}

bool Presenter::IsPresentationFrame(const Frame* frame) const {
    const auto at = reinterpret_cast<uintptr_t>(frame);
    const auto first = reinterpret_cast<uintptr_t>(present_frames.data());
    return at >= first && at < first + present_frames.size() * sizeof(Frame) &&
           (at - first) % sizeof(Frame) == 0;
}

void Presenter::NoteFreeQueue(const Frame* frame, char op) {
    free_queue_history[free_queue_history_next++ % free_queue_history.size()] = {
        frame, static_cast<u32>(gettid()), op};
    DcpStartupWatch::SetGauge(DcpStartupWatch::FreeFrames, static_cast<s64>(free_queue.size()));
}

void Presenter::CheckFreeQueueFrame(const Frame* frame, const char* where) {
    if (IsPresentationFrame(frame)) {
        return;
    }
    char entries[256] = "";
    int used = 0;
    for (const Frame* entry : free_queue) {
        if (used >= int(sizeof(entries))) {
            break;
        }
        used += std::snprintf(entries + used, sizeof(entries) - used, " %p", static_cast<const void*>(entry));
    }
    char history[1024] = "";
    used = 0;
    for (u32 i = 0; i < free_queue_history.size() && used < int(sizeof(history)); ++i) {
        const auto& event = free_queue_history[(free_queue_history_next + i) % free_queue_history.size()];
        if (event.op) {
            used += std::snprintf(history + used, sizeof(history) - used, " %c%u:%p", event.op, event.tid,
                                  static_cast<const void*>(event.frame));
        }
    }
    std::printf("Presenter diagnostic: %s on thread %u: frame %p is not one of the %zu presentation frames at %p; "
                "free queue (%zu):%s; history (oldest first; G get, L reuse, P present, R retire):%s\n",
                where, static_cast<u32>(gettid()), static_cast<const void*>(frame), present_frames.size(),
                static_cast<const void*>(present_frames.data()), free_queue.size(), entries, history);
    UNREACHABLE_MSG("Invalid presentation frame in {}", where);
}

Frame* Presenter::GetRenderFrame() {
    // Wait for free presentation frames
    Frame* frame;
    {
        std::unique_lock lock{free_mutex};
        if (free_queue.empty()) {
            DcpStartupWatch::WaitScope wait{DcpStartupWatch::FreeFrame};
            free_cv.wait(lock, [this] { return !free_queue.empty(); });
        }
        LOG_DEBUG(Render_Vulkan, "Got render frame, remaining {}", free_queue.size() - 1);

        // Take the frame from the queue
        frame = free_queue.front();
        free_queue.pop_front();
        NoteFreeQueue(frame, 'G');
        CheckFreeQueueFrame(frame, "GetRenderFrame");
    }

    // Wait for the presentation to be finished so all frame resources are free
    {
        DcpStartupWatch::WaitScope fence_wait{DcpStartupWatch::FrameFence};
        WaitFrameFence(frame, "prsfence");
    }

    const u64 expected_size = expected_frame_size.load(std::memory_order_relaxed);
    const u32 expected_width = u32(expected_size), expected_height = u32(expected_size >> 32);
    if (frame->width != expected_width || frame->height != expected_height ||
        frame->is_hdr != swapchain.GetHDR()) {
        RecreateFrame(frame, expected_width, expected_height);
    }

    return frame;
}

void Presenter::SetExpectedGameSize(s32 width, s32 height) {
    if (width <= 0 || height <= 0) {
        return; // no surface (minimized window): keep the last frame size
    }
    const DcpPresent::Size frame = DcpPresent::GameFrameSize({u32(width), u32(height)},
                                                             expected_ratio.load(std::memory_order_relaxed));
    // Present thread; the GPU thread reads it in GetRenderFrame: one value, never half of an update.
    expected_frame_size.store(u64(frame.width) | u64(frame.height) << 32, std::memory_order_relaxed);
}

} // namespace Vulkan

extern "C" void dcpgpu_ultrawide_side_mask(int wanted) {
    g_ultrawide_side_mask.store(wanted != 0, std::memory_order_relaxed);
}
