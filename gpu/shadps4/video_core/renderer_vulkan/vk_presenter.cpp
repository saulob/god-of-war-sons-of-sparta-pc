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
#include "runtime_online.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/texture_cache/image.h"
#include <sirit/sirit.h>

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
#include <utility>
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
#include "video_core/renderer_vulkan/vk_pixel_diag.h"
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
    DestroyPreRotatePass();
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
        .flags = instance.DeclaresViewFormats() ? vk::ImageCreateFlags{}
                                                : vk::ImageCreateFlagBits::eMutableFormat,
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
    auto cmdbuf = draw_scheduler.CommandBuffer();
    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    VideoCore::ImageViewInfo view_info{};
    const vk::Format frame_format = GetFrameViewFormat(attribute.attrib.pixel_format);
    view_info.format = frame_format;
    // Exclude alpha from output frame to avoid blending with UI.
    view_info.mapping.a = vk::ComponentSwizzle::eOne;

    auto& image = texture_cache.GetImage(image_id);
    // A BGRA view would cost the game's final image its tiling; the swizzle reads the same texels.
    if (const auto swapped = VideoCore::RedBlueSwapped(frame_format);
        swapped != vk::Format::eUndefined && !image.view_formats.Any() &&
        !image.view_formats.Allows(frame_format) && image.view_formats.Allows(swapped)) {
        view_info.format = swapped;
        view_info.mapping.r = vk::ComponentSwizzle::eB;
        view_info.mapping.b = vk::ComponentSwizzle::eR;
    }
    vk::ImageView image_view = *image.FindView(view_info).image_view;
    const vk::Extent2D image_size{image.info.size.width, image.info.size.height};
    runtime.Transit(&image, vk::ImageLayout::eShaderReadOnlyOptimal,
                    vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead);
    runtime.FlushBarriers();

    double diag_elapsed = 0.0;
    const int diag_slot = PixelDiag::BeginFlipSample(&diag_elapsed);
    frame->diag_sample_index = diag_slot;
    frame->diag_elapsed_sec = diag_elapsed;
    if (diag_slot >= 0) {
        // Read in the frame view's channel order: A8R8G8B8 buffers keep RGBA storage.
        PixelDiag::CaptureImage(instance, draw_scheduler, DcpPixelDiag::Stage::VideoOutSource, diag_slot,
                                diag_elapsed, image.GetImage(), frame_format, image_size,
                                vk::ImageLayout::eShaderReadOnlyOptimal, cpu_address, image_id.index);
        cmdbuf = draw_scheduler.CommandBuffer();
    }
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
    auto* const frame_time = draw_scheduler.FrameTime();
    if (graphics.smaa) {
        if (frame_time) frame_time->MarkSmaa(cmdbuf, false);
        image_view = smaa_pass.Render(cmdbuf, draw_scheduler, image_view, view_info.format, image_size,
                                      !pp_settings.srgb_input);
        if (frame_time) frame_time->MarkSmaa(cmdbuf, true);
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

    if (diag_slot >= 0) {
        PixelDiag::CaptureImage(instance, draw_scheduler, DcpPixelDiag::Stage::PostProcessOutput, diag_slot,
                                diag_elapsed, frame->image, swapchain.GetSurfaceFormat().format,
                                {frame->width, frame->height}, vk::ImageLayout::eGeneral, cpu_address, frame->id);
    }

    // Flush frame creation commands.
    frame->ready_semaphore = draw_scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = draw_scheduler.CurrentTick();
    SubmitInfo info{};
    if (frame_time) frame_time->EndFrame();
    draw_scheduler.Flush(info);
    if (stream_recorded) {
        stream_capture.Submitted(frame->ready_tick);
    }

    // dcp: the GPU command thread runs at most one guest frame ahead of the GPU. Without the bound it
    // ran ahead and then blocked wherever a resource ran out, so flips (and the game's frame timing)
    // came in bursts.
    if (previous_frame_tick) {
        DcpStats::WaitTimer timer{DcpStats::frame_wait_ns};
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
    ReleaseReplacedSurface();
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
    DcpOverlay::Render(cmdbuf, swapchain.ImageView(), extent, swapchain.GetDisplayExtent(),
                       static_cast<u32>(swapchain.GetTransform()));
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

namespace {
std::vector<u32> BuildPreRotateVertSpv() {
    Sirit::Module m{0x00010300};
    m.AddCapability(spv::Capability::Shader);
    m.SetMemoryModel(spv::AddressingModel::Logical, spv::MemoryModel::GLSL450);

    const auto void_t = m.TypeVoid();
    const auto u32_t = m.TypeUInt(32);
    const auto f32_t = m.TypeFloat(32);
    const auto v2_t = m.TypeVector(f32_t, 2);
    const auto v4_t = m.TypeVector(f32_t, 4);

    const auto vid_var =
        m.AddGlobalVariable(m.TypePointer(spv::StorageClass::Input, u32_t), spv::StorageClass::Input);
    m.Decorate(vid_var, spv::Decoration::BuiltIn, spv::BuiltIn::VertexIndex);

    const auto pos_var = m.AddGlobalVariable(m.TypePointer(spv::StorageClass::Output, v4_t),
                                             spv::StorageClass::Output);
    m.Decorate(pos_var, spv::Decoration::BuiltIn, spv::BuiltIn::Position);

    const auto uv_var = m.AddGlobalVariable(m.TypePointer(spv::StorageClass::Output, v2_t),
                                            spv::StorageClass::Output);
    m.Decorate(uv_var, spv::Decoration::Location, 0u);

    const auto fn = m.OpFunction(void_t, spv::FunctionControlMask::MaskNone, m.TypeFunction(void_t));
    m.AddLabel(m.OpLabel());

    const auto vid = m.OpLoad(u32_t, vid_var);
    const auto x_u = m.OpBitwiseAnd(u32_t, m.OpShiftLeftLogical(u32_t, vid, m.Constant(u32_t, 1u)),
                                    m.Constant(u32_t, 2u));
    const auto y_u = m.OpBitwiseAnd(u32_t, vid, m.Constant(u32_t, 2u));
    const auto x = m.OpConvertUToF(f32_t, x_u);
    const auto y = m.OpConvertUToF(f32_t, y_u);
    const auto uv = m.OpCompositeConstruct(v2_t, x, y);
    const auto c2 = m.Constant(f32_t, 2.0f);
    const auto c1 = m.Constant(f32_t, 1.0f);
    const auto c0 = m.Constant(f32_t, 0.0f);
    const auto ndc_x = m.OpFSub(f32_t, m.OpFMul(f32_t, x, c2), c1);
    const auto ndc_y = m.OpFSub(f32_t, m.OpFMul(f32_t, y, c2), c1);
    const auto pos = m.OpCompositeConstruct(v4_t, ndc_x, ndc_y, c0, c1);
    m.OpStore(uv_var, uv);
    m.OpStore(pos_var, pos);
    m.OpReturn();
    m.OpFunctionEnd();

    m.AddEntryPoint(spv::ExecutionModel::Vertex, fn, "main", vid_var, pos_var, uv_var);
    return m.Assemble();
}

std::vector<u32> BuildPreRotateFragSpv() {
    Sirit::Module m{0x00010300};
    m.AddCapability(spv::Capability::Shader);
    m.SetMemoryModel(spv::AddressingModel::Logical, spv::MemoryModel::GLSL450);

    const auto void_t = m.TypeVoid();
    const auto b_t = m.TypeBool();
    const auto u32_t = m.TypeUInt(32);
    const auto f32_t = m.TypeFloat(32);
    const auto v2_t = m.TypeVector(f32_t, 2);
    const auto v4_t = m.TypeVector(f32_t, 4);
    const auto img_t = m.TypeImage(f32_t, spv::Dim::Dim2D, 0, 0, 0, 1, spv::ImageFormat::Unknown);
    const auto samp_img_t = m.TypeSampledImage(img_t);

    const auto uv_var =
        m.AddGlobalVariable(m.TypePointer(spv::StorageClass::Input, v2_t), spv::StorageClass::Input);
    m.Decorate(uv_var, spv::Decoration::Location, 0u);

    const auto out_var = m.AddGlobalVariable(m.TypePointer(spv::StorageClass::Output, v4_t),
                                             spv::StorageClass::Output);
    m.Decorate(out_var, spv::Decoration::Location, 0u);

    const auto tex_var = m.AddGlobalVariable(
        m.TypePointer(spv::StorageClass::UniformConstant, samp_img_t),
        spv::StorageClass::UniformConstant);
    m.Decorate(tex_var, spv::Decoration::DescriptorSet, 0u);
    m.Decorate(tex_var, spv::Decoration::Binding, 0u);

    const auto pc_struct = m.TypeStruct(u32_t);
    m.Decorate(pc_struct, spv::Decoration::Block);
    m.MemberDecorate(pc_struct, 0u, spv::Decoration::Offset, 0u);
    const auto pc_var = m.AddGlobalVariable(
        m.TypePointer(spv::StorageClass::PushConstant, pc_struct), spv::StorageClass::PushConstant);

    const auto fn = m.OpFunction(void_t, spv::FunctionControlMask::MaskNone, m.TypeFunction(void_t));
    m.AddLabel(m.OpLabel());

    const auto uv = m.OpLoad(v2_t, uv_var);
    const auto u = m.OpCompositeExtract(f32_t, uv, 0u);
    const auto v = m.OpCompositeExtract(f32_t, uv, 1u);
    const auto c1 = m.Constant(f32_t, 1.0f);
    const auto inv_u = m.OpFSub(f32_t, c1, u);
    const auto inv_v = m.OpFSub(f32_t, c1, v);

    const auto rot_ptr =
        m.OpAccessChain(m.TypePointer(spv::StorageClass::PushConstant, u32_t), pc_var,
                        m.Constant(u32_t, 0u));
    const auto rot = m.OpLoad(u32_t, rot_ptr);

    const auto is_90 = m.OpIEqual(b_t, rot, m.Constant(u32_t, 1u));
    const auto is_180 = m.OpIEqual(b_t, rot, m.Constant(u32_t, 2u));
    const auto is_270 = m.OpIEqual(b_t, rot, m.Constant(u32_t, 3u));

    const auto su_270 = m.OpSelect(f32_t, is_270, inv_v, u);
    const auto sv_270 = m.OpSelect(f32_t, is_270, u, v);
    const auto su_180 = m.OpSelect(f32_t, is_180, inv_u, su_270);
    const auto sv_180 = m.OpSelect(f32_t, is_180, inv_v, sv_270);
    const auto su = m.OpSelect(f32_t, is_90, v, su_180);
    const auto sv = m.OpSelect(f32_t, is_90, inv_u, sv_180);

    const auto sample_uv = m.OpCompositeConstruct(v2_t, su, sv);
    const auto sampled = m.OpLoad(samp_img_t, tex_var);
    const auto color = m.OpImageSampleImplicitLod(v4_t, sampled, sample_uv);
    m.OpStore(out_var, color);
    m.OpReturn();
    m.OpFunctionEnd();

    m.AddEntryPoint(spv::ExecutionModel::Fragment, fn, "main", uv_var, out_var);
    m.AddExecutionMode(fn, spv::ExecutionMode::OriginUpperLeft);
    return m.Assemble();
}
} // namespace

void Presenter::DestroyPreRotatePass() {
    const vk::Device device = instance.GetDevice();
    if (pre_rotate.pipeline) {
        device.destroyPipeline(pre_rotate.pipeline);
        pre_rotate.pipeline = nullptr;
    }
    if (pre_rotate.vert_module) {
        device.destroyShaderModule(pre_rotate.vert_module);
        pre_rotate.vert_module = nullptr;
    }
    if (pre_rotate.frag_module) {
        device.destroyShaderModule(pre_rotate.frag_module);
        pre_rotate.frag_module = nullptr;
    }
    if (pre_rotate.pipeline_layout) {
        device.destroyPipelineLayout(pre_rotate.pipeline_layout);
        pre_rotate.pipeline_layout = nullptr;
    }
    if (pre_rotate.set_layout) {
        device.destroyDescriptorSetLayout(pre_rotate.set_layout);
        pre_rotate.set_layout = nullptr;
    }
    if (pre_rotate.sampler) {
        device.destroySampler(pre_rotate.sampler);
        pre_rotate.sampler = nullptr;
    }
    pre_rotate.format = vk::Format::eUndefined;
}

bool Presenter::EnsurePreRotatePass(vk::Format color_format) {
    if (pre_rotate.pipeline && pre_rotate.format == color_format) {
        return true;
    }
    const vk::Device device = instance.GetDevice();
    if (pre_rotate.pipeline) {
        device.destroyPipeline(pre_rotate.pipeline);
        pre_rotate.pipeline = nullptr;
    }
    if (!pre_rotate.sampler) {
        auto [sres, samp] = device.createSampler(vk::SamplerCreateInfo{
            .magFilter = vk::Filter::eLinear,
            .minFilter = vk::Filter::eLinear,
            .mipmapMode = vk::SamplerMipmapMode::eNearest,
            .addressModeU = vk::SamplerAddressMode::eClampToEdge,
            .addressModeV = vk::SamplerAddressMode::eClampToEdge,
            .addressModeW = vk::SamplerAddressMode::eClampToEdge,
        });
        if (sres != vk::Result::eSuccess) {
            return false;
        }
        pre_rotate.sampler = samp;
    }
    if (!pre_rotate.set_layout) {
        const vk::DescriptorSetLayoutBinding binding{
            .binding = 0,
            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment,
        };
        auto [lres, sl] = device.createDescriptorSetLayout(vk::DescriptorSetLayoutCreateInfo{
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
            .bindingCount = 1,
            .pBindings = &binding,
        });
        if (lres != vk::Result::eSuccess) {
            return false;
        }
        pre_rotate.set_layout = sl;
    }
    if (!pre_rotate.pipeline_layout) {
        const vk::PushConstantRange push{vk::ShaderStageFlagBits::eFragment, 0, sizeof(u32)};
        auto [plres, pl] = device.createPipelineLayout(vk::PipelineLayoutCreateInfo{
            .setLayoutCount = 1,
            .pSetLayouts = &pre_rotate.set_layout,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &push,
        });
        if (plres != vk::Result::eSuccess) {
            return false;
        }
        pre_rotate.pipeline_layout = pl;
    }
    if (!pre_rotate.vert_module) {
        pre_rotate.vert_module = CompileSPV(BuildPreRotateVertSpv(), device);
    }
    if (!pre_rotate.frag_module) {
        pre_rotate.frag_module = CompileSPV(BuildPreRotateFragSpv(), device);
    }
    const std::array stages = {
        vk::PipelineShaderStageCreateInfo{
            .stage = vk::ShaderStageFlagBits::eVertex,
            .module = pre_rotate.vert_module,
            .pName = "main",
        },
        vk::PipelineShaderStageCreateInfo{
            .stage = vk::ShaderStageFlagBits::eFragment,
            .module = pre_rotate.frag_module,
            .pName = "main",
        },
    };
    const vk::PipelineVertexInputStateCreateInfo vertex_input{};
    const vk::PipelineInputAssemblyStateCreateInfo input_assembly{
        .topology = vk::PrimitiveTopology::eTriangleList,
    };
    const vk::PipelineViewportStateCreateInfo viewport_info{
        .viewportCount = 1,
        .scissorCount = 1,
    };
    const vk::PipelineRasterizationStateCreateInfo raster{
        .polygonMode = vk::PolygonMode::eFill,
        .cullMode = vk::CullModeFlagBits::eNone,
        .frontFace = vk::FrontFace::eCounterClockwise,
        .lineWidth = 1.0f,
    };
    const vk::PipelineMultisampleStateCreateInfo multisampling{
        .rasterizationSamples = vk::SampleCountFlagBits::e1,
    };
    const vk::PipelineDepthStencilStateCreateInfo depth_stencil{};
    const vk::PipelineColorBlendAttachmentState blend_att{
        .blendEnable = false,
        .colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
                          vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA,
    };
    const vk::PipelineColorBlendStateCreateInfo blending{
        .attachmentCount = 1,
        .pAttachments = &blend_att,
    };
    const std::array dyn_states = {vk::DynamicState::eViewport, vk::DynamicState::eScissor};
    const vk::PipelineDynamicStateCreateInfo dyn_info{
        .dynamicStateCount = static_cast<u32>(dyn_states.size()),
        .pDynamicStates = dyn_states.data(),
    };
    const vk::PipelineRenderingCreateInfo rendering{
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &color_format,
    };
    auto [pres, pipe] = device.createGraphicsPipeline(
        VK_NULL_HANDLE, vk::GraphicsPipelineCreateInfo{
                            .pNext = &rendering,
                            .stageCount = static_cast<u32>(stages.size()),
                            .pStages = stages.data(),
                            .pVertexInputState = &vertex_input,
                            .pInputAssemblyState = &input_assembly,
                            .pViewportState = &viewport_info,
                            .pRasterizationState = &raster,
                            .pMultisampleState = &multisampling,
                            .pDepthStencilState = &depth_stencil,
                            .pColorBlendState = &blending,
                            .pDynamicState = &dyn_info,
                            .layout = pre_rotate.pipeline_layout,
                        });
    if (pres != vk::Result::eSuccess) {
        LOG_WARNING(Render_Vulkan, "Pre-rotate present pipeline creation failed: {}",
                    vk::to_string(pres));
        return false;
    }
    pre_rotate.pipeline = pipe;
    pre_rotate.format = color_format;
    return true;
}

void Presenter::DrawPreRotatedFrame(vk::CommandBuffer cmdbuf, vk::ImageView source, vk::ImageView dst_view,
                                    vk::Extent2D swap_extent, DcpPresent::Region dst_rect, u32 pre_transform) {
    const vk::RenderingAttachmentInfo color_att{
        .imageView = dst_view,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear,
        .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue = {vk::ClearColorValue{std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}}},
    };
    cmdbuf.beginRendering(vk::RenderingInfo{
        .renderArea = {{0, 0}, swap_extent},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &color_att,
    });
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, pre_rotate.pipeline);
    const vk::Viewport viewport{
        .x = static_cast<float>(dst_rect.x),
        .y = static_cast<float>(dst_rect.y),
        .width = static_cast<float>(dst_rect.width),
        .height = static_cast<float>(dst_rect.height),
        .minDepth = 0.0f,
        .maxDepth = 1.0f,
    };
    const vk::Rect2D scissor{{dst_rect.x, dst_rect.y}, {dst_rect.width, dst_rect.height}};
    cmdbuf.setViewport(0, 1, &viewport);
    cmdbuf.setScissor(0, 1, &scissor);
    const vk::DescriptorImageInfo image_info{
        .sampler = pre_rotate.sampler,
        .imageView = source,
        .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
    };
    const vk::WriteDescriptorSet write{
        .dstSet = VK_NULL_HANDLE,
        .dstBinding = 0,
        .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .pImageInfo = &image_info,
    };
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eGraphics, pre_rotate.pipeline_layout, 0, 1,
                                &write);
    const u32 rot_mode = DcpPresent::PreRotateMode(pre_transform);
    cmdbuf.pushConstants(pre_rotate.pipeline_layout, vk::ShaderStageFlagBits::eFragment, 0,
                         sizeof(rot_mode), &rot_mode);
    cmdbuf.draw(3, 1, 0, 0);
    cmdbuf.endRendering();
}

/// Blacks out the ultrawide side areas of the already-blitted swapchain picture, the real loading or saving fade or
/// the fixed-screen transition fallback asked for it: nothing after this, only the layout transition to present,
/// can put colour back into them. `attachment` must already be bound as colour attachment 0, `eColorAttachmentOptimal`.
void PresentUltrawideSideMask(vk::CommandBuffer cmdbuf, vk::ImageView attachment, s32 width, s32 height,
                              s32 offset_x, s32 offset_y, vk::Extent2D display, vk::Extent2D swap_extent,
                              u32 pre_transform) {
    const bool wanted = g_ultrawide_side_mask.load(std::memory_order_relaxed) && width > 0 && height > 0;
    const auto sides = wanted ? DcpUltrawide::SidesOf({u32(width), u32(height)}) : DcpUltrawide::SideAreas{};
    if (sides.left.Empty()) {
        return;
    }
    const auto to_rect = [&](const DcpUltrawide::Rect& r) {
        const DcpPresent::Region area = DcpPresent::OrientRegion(
            {offset_x + s32(r.left), offset_y + s32(r.top), r.right - r.left, r.bottom - r.top},
            {display.width, display.height}, pre_transform);
        return vk::ClearRect{
            .rect = {{area.x, area.y}, {area.width, area.height}},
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
        .renderArea = {{0, 0}, swap_extent},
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
    // The online session goes on while nothing is shown: Android's game screen in the background, a minimized window.
    // A paced local game flips rarely; the online pump keeps the display's rate on the redraws.
    const bool pumps_online = is_game_frame && (!is_reusing_frame || sos::local_game::paced.load());
    const auto skip_frame = [&] {
        if (pumps_online) runtime_online_pump();
        free_frame();
    };
    if (!CanPresent()) {
        skip_frame();
        return;
    }

    // Recreate the swapchain if the window was resized, presentation just resumed, or a recreation is pending (one an
    // empty surface or a lost one held back).
    swapchain.UpdateVsync();
    if (window.GetWidth() != swapchain.GetWidth() || window.GetHeight() != swapchain.GetHeight() ||
        swapchain.NeedsRecreation()) {
        if (!RecreateSwapchain()) {
            skip_frame();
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
            skip_frame();
            return;
        }
        if (!swapchain.AcquireNextImage()) {
            // User resizes the window too fast and GPU can't keep up. Skip this frame.
            LOG_WARNING(Render_Vulkan, "Skipping frame!");
            skip_frame();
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
    bool waits_submitted = false;
    {
        // `extent` is the upright picture the game, the overlay and the destination rectangle are laid out in; the
        // swapchain image is `swap_extent`, turned by `transform` when Android pre-rotation is in use.
        const vk::Extent2D extent = swapchain.GetDisplayExtent();
        const vk::Extent2D swap_extent = swapchain.GetExtent();
        const u32 transform = static_cast<u32>(swapchain.GetTransform());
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
        const bool stretch = DcpSettings::Get().presentation.load() == DcpGraphics::Stretch;
        const u32 shown_width = stream_watching ? stream_view.width() : frame->width;
        const u32 shown_height = stream_watching ? stream_view.height() : frame->height;
        const DcpPresent::Region destination = DcpPresent::DestinationRegion(
            {shown_width, shown_height}, {extent.width, extent.height}, stretch);
        const vk::ImageBlit blit = MakeImageBlit(shown_width, shown_height, s32(destination.width),
                                                 s32(destination.height), destination.x, destination.y);
        const vk::Format swap_format =
            swapchain.GetHDR() ? vk::Format::eA2B10G10R10UnormPack32 : swapchain.GetSurfaceFormat().format;
        const bool pre_rotated = transform != DcpPresent::kTransformIdentity && EnsurePreRotatePass(swap_format);
        if (pre_rotated) {
            // The shown image is sampled once into the turned swapchain image: no copy beyond the blit it replaces.
            const vk::Image source = stream_watching ? stream_view.image() : frame->image;
            const vk::ImageLayout source_layout =
                stream_watching ? vk::ImageLayout::eTransferSrcOptimal : vk::ImageLayout::eGeneral;
            const std::array pre_barriers{
                vk::ImageMemoryBarrier{
                    .srcAccessMask = vk::AccessFlagBits::eNone,
                    .dstAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                    .oldLayout = vk::ImageLayout::eUndefined,
                    .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = swapchain_image,
                    .subresourceRange = color_range,
                },
                vk::ImageMemoryBarrier{
                    .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite | vk::AccessFlagBits::eTransferWrite,
                    .dstAccessMask = vk::AccessFlagBits::eShaderRead,
                    .oldLayout = source_layout,
                    .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = source,
                    .subresourceRange = color_range,
                },
            };
            cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                                   vk::PipelineStageFlagBits::eColorAttachmentOutput |
                                       vk::PipelineStageFlagBits::eFragmentShader,
                                   vk::DependencyFlagBits::eByRegion, {}, {}, pre_barriers);
            const DcpPresent::Region rotated = DcpPresent::OrientRegion(destination, {extent.width, extent.height}, transform);
            DrawPreRotatedFrame(cmdbuf, stream_watching ? stream_view.view() : frame->image_view, swapchain.ImageView(),
                                swap_extent, rotated, transform);
            const vk::ImageMemoryBarrier source_back{
                .srcAccessMask = vk::AccessFlagBits::eShaderRead,
                .dstAccessMask = vk::AccessFlagBits::eColorAttachmentWrite | vk::AccessFlagBits::eTransferRead,
                .oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                .newLayout = source_layout,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = source,
                .subresourceRange = color_range,
            };
            cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eFragmentShader, vk::PipelineStageFlagBits::eAllCommands,
                                   vk::DependencyFlagBits::eByRegion, {}, {}, source_back);
            const vk::MemoryBarrier drawn{
                .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                .dstAccessMask = vk::AccessFlagBits::eColorAttachmentRead | vk::AccessFlagBits::eColorAttachmentWrite,
            };
            cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
                                   vk::PipelineStageFlagBits::eColorAttachmentOutput, vk::DependencyFlagBits::eByRegion,
                                   drawn, {}, {});
        } else {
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
            cmdbuf.blitImage(stream_watching ? stream_view.image() : frame->image, vk::ImageLayout::eTransferSrcOptimal,
                             swapchain_image, vk::ImageLayout::eTransferDstOptimal, blit, vk::Filter::eLinear);
            // The overlay and the ultrawide side mask over the frame, at display resolution: both need the swapchain
            // image as a colour attachment, so every path goes through it now.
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
        }
        ReportPresentGeometry(frame, extent, blit, stretch, is_reusing_frame);
        PixelDiag::LogPresentGeometry(swap_extent, swap_format, transform, extent, shown_width, shown_height,
                                      blit.dstOffsets[0].x, blit.dstOffsets[0].y,
                                      u32(blit.dstOffsets[1].x - blit.dstOffsets[0].x),
                                      u32(blit.dstOffsets[1].y - blit.dstOffsets[0].y));
        const bool overlay = DcpOverlay::Visible();
        PresentUltrawideSideMask(cmdbuf, swapchain.ImageView(), blit.dstOffsets[1].x - blit.dstOffsets[0].x,
                                 blit.dstOffsets[1].y - blit.dstOffsets[0].y, blit.dstOffsets[0].x,
                                 blit.dstOffsets[0].y, extent, swap_extent, transform);
        if (pumps_online) {
            DcpOverlay::LogPresent();
            PublishLocalGame(instance.GetAllocator());
        }
        if (overlay) {
            DcpOverlay::SetContentRegion(float(blit.dstOffsets[0].x), float(blit.dstOffsets[0].y),
                                         float(blit.dstOffsets[1].x), float(blit.dstOffsets[1].y));
            DcpOverlay::Render(cmdbuf, swapchain.ImageView(), swap_extent, extent, transform);
        }
        // The final image is read after everything drawn over it and before the layout change for presenting.
        if (is_game_frame && !is_reusing_frame && !stream_watching && frame->diag_sample_index >= 0) {
            const int sample = std::exchange(frame->diag_sample_index, -1);
            SubmitInfo draw_wait{};
            draw_wait.AddWait(swapchain.GetImageAcquiredSemaphore());
            draw_wait.AddWait(frame->ready_semaphore, frame->ready_tick);
            scheduler.Flush(draw_wait);
            waits_submitted = true;
            PixelDiag::CaptureImage(instance, scheduler, DcpPixelDiag::Stage::SwapchainPrePresent, sample,
                                    frame->diag_elapsed_sec, swapchain_image, swapchain.GetSurfaceFormat().format,
                                    swap_extent, vk::ImageLayout::eColorAttachmentOptimal, 0, frame->id);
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
        scheduler.CommandBuffer().pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
                                                  vk::PipelineStageFlagBits::eBottomOfPipe,
                                                  vk::DependencyFlagBits::eByRegion, {}, {}, to_present);
    }
    if (EmulatorSettings.IsVkHostMarkersEnabled() && DebugLabelsAvailable()) {
        scheduler.CommandBuffer().endDebugUtilsLabelEXT();
    }

    // Flush vulkan commands.

    SubmitInfo info{};
    if (!waits_submitted) {
        info.AddWait(swapchain.GetImageAcquiredSemaphore());
        info.AddWait(frame->ready_semaphore, frame->ready_tick);
    }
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

void Presenter::ReleaseReplacedSurface() {
#ifdef __ANDROID__
    if (swapchain.SurfaceReplaced()) {
        swapchain.ReleaseSurface();
    }
#endif
}

DcpPresent::WindowVisibility Presenter::GateVisibility() const {
    // Gamescope has no minimize of its own to follow: presenting there never pauses for SDL's visibility.
    return DcpPresent::GamescopeSession() ? DcpPresent::WindowVisibility{} : window.Visibility();
}

// Swap thread. Normally two relaxed loads and no Vulkan call: the surface is only queried while presentation is
// suspended or a recreation is pending.
bool Presenter::CanPresent() {
    ReleaseReplacedSurface();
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
