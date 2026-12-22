// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <thread>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#ifndef _WIN32
#include <dlfcn.h>
#endif
#include <functional>

#include "dcp_copy_pool.h"
#include "dcp_milestone.h"
#include "video_core/renderer_vulkan/vk_gpu_profiler.h"
#include "dcp_toggles.h"
#include "video_core/renderer_vulkan/vk_wait_diagnostics.h"
#include "common/assert.h"
#include "common/debug.h"
#include "common/device_lost.h"
#include "common/gpu_trace.h"
#include "common/thread.h"
#include "dcp_rendering_trace.h"
#include "imgui/renderer/texture_manager.h"
#include "startup_phase.h"
#include "video_core/renderer_vulkan/vk_gpu_compat.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pass_merge.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "dcp_cpu.h"
#include "dcp_threads.h"
#include "dcp_adpf_thread.h"
#include "dcp_switch.h"

namespace Vulkan {

std::mutex Scheduler::submit_mutex;

Scheduler::Scheduler(const Instance& instance, bool threaded_recording,
                     Common::DeviceLost::Timeline timeline)
    : instance{instance}, work_semaphore{instance, timeline},
      command_pool{instance, &work_semaphore}, merge_passes{instance.MergesPasses()} {
    if (threaded_recording) {
        record_chunk = AcquireChunk();
        recorder_thread = std::jthread([this](std::stop_token stop) { RecorderThread(stop); });
        recording_threaded = true;
    }
    if (timeline == Common::DeviceLost::Timeline::Draw &&
        DcpSwitch::OnAndroid("SOS_GPU_TIME", "debug.sos.gpu_time")) {
        frame_time = std::make_unique<GpuFrameTime>(instance, work_semaphore);
    }
#if TRACY_GPU_ENABLED
    profiler_scope = reinterpret_cast<tracy::VkCtxScope*>(std::malloc(sizeof(tracy::VkCtxScope)));
#endif
    AllocateWorkerCommandBuffers();
    priority_pending_ops_thread =
        std::jthread([this](std::stop_token stop) { PriorityPendingOpsThread(stop); });
    DCP_GPU_MILESTONE("Command pools and schedulers initialized");
}

Scheduler::~Scheduler() {
    if (recorder_thread.joinable()) {
        SyncRecording();
        recorder_thread.request_stop();
        recorder_cv.notify_all();
        recorder_thread.join();
    }
#if TRACY_GPU_ENABLED
    std::free(profiler_scope);
#endif
}

namespace {
GpuCompat::ClassicPass DescribeClassicPass(const RenderState& state) {
    GpuCompat::ClassicPass pass{};
    pass.color_count = state.num_color_attachments;
    for (u32 i = 0; i < state.num_color_attachments && i < GpuCompat::MaxClassicColorAttachments;
         ++i) {
        const auto& color = state.color_attachments[i];
        if (!color.image_view) {
            continue;
        }
        pass.colors[i] = {
            .format = u32(color.format),
            .samples = u32(color.samples),
            .layout = u32(color.image_layout),
            .load = color.is_clear ? GpuCompat::LoadOp::Clear : GpuCompat::LoadOp::Load,
            .store = GpuCompat::StoreOp::Store,
        };
    }
    const auto& ds = state.depth_stencil_attachment;
    if (ds.has_depth || ds.has_stencil) {
        pass.depth_stencil = {
            .format = u32(ds.format),
            .samples = u32(ds.samples),
            .layout = u32(ds.image_layout),
            .load = ds.has_depth
                        ? ds.depth_clear ? GpuCompat::LoadOp::Clear : GpuCompat::LoadOp::Load
                        : GpuCompat::LoadOp::DontCare,
            .store = ds.has_depth ? GpuCompat::StoreOp::Store : GpuCompat::StoreOp::DontCare,
            .stencil_layout = u32(ds.image_layout),
            .stencil_load = ds.has_stencil
                                ? ds.stencil_clear ? GpuCompat::LoadOp::Clear
                                                   : GpuCompat::LoadOp::Load
                                : GpuCompat::LoadOp::DontCare,
            .stencil_store =
                ds.has_stencil ? GpuCompat::StoreOp::Store : GpuCompat::StoreOp::DontCare,
            .depth_aspect = ds.has_depth,
            .stencil_aspect = ds.has_stencil,
        };
        if (ds.format == vk::Format::eD16UnormS8Uint ||
            ds.format == vk::Format::eD24UnormS8Uint ||
            ds.format == vk::Format::eD32SfloatS8Uint) {
            GpuCompat::PreserveCombinedDepthStencil(pass.depth_stencil);
        }
    }
    return pass;
}
} // namespace

void Scheduler::BeginRendering(const RenderState& new_state) {
    if (IsRenderingWith(new_state)) {
        return;
    }
    EndRendering(DcpStats::PassEnd::Targets);
    DcpStats::passes.fetch_add(1, std::memory_order_relaxed);
    if (pass_serial != 0 && PassMerge::SameTargets(render_state, new_state)) {
        DcpStats::passes_reopened.fetch_add(1, std::memory_order_relaxed);
    }
    is_rendering = true;
    render_state = new_state;
    ++pass_serial;
    if (merge_passes) {
        open_state = PassMerge::WithoutClears(new_state);
    }

    if (instance.UsesClassicRenderPass()) {
        const auto desc = DescribeClassicPass(new_state);
        const bool depth_view_missing =
            desc.depth_stencil.Used() && !new_state.depth_stencil_attachment.image_view;
        if (GpuCompat::ClassicPassComplete(desc) && !depth_view_missing) {
            const auto pass = instance.GetClassicRenderPass(desc);
            const auto indices = GpuCompat::MapClassicAttachments(desc);
            std::array<vk::ImageView, GpuCompat::MaxClassicColorAttachments + 1> views{};
            for (u32 i = 0; i < desc.color_count; ++i) {
                if (indices.colors[i] != GpuCompat::UnusedClassicAttachment) {
                    views[indices.colors[i]] = new_state.color_attachments[i].image_view;
                }
            }
            if (desc.depth_stencil.Used()) {
                views[indices.depth_stencil] = new_state.depth_stencil_attachment.image_view;
            }
            auto framebuffer = Check(instance.GetDevice().createFramebufferUnique({
                .renderPass = pass,
                .attachmentCount = indices.count,
                .pAttachments = views.data(),
                .width = std::max<u32>(new_state.width, 1),
                .height = std::max<u32>(new_state.height, 1),
                .layers = std::max<u32>(new_state.num_layers, 1),
            }));
            const auto handle = *framebuffer;
            DeferOperation(
                [framebuffer = std::move(framebuffer)]() mutable { framebuffer.reset(); });
            Record([this, state = new_state, indices, pass, handle](vk::CommandBuffer cmdbuf) {
                ReplayBeginClassic(cmdbuf, state, indices, pass, handle);
            });
            return;
        }
        static std::atomic<u32> reported{};
        if (reported.fetch_add(1, std::memory_order_relaxed) < 4) {
            LOG_WARNING(Render_Vulkan,
                        "GPU compatibility: Classic Render Pass cannot represent this pass, using "
                        "dynamic rendering (colors={}, depth={}, stencil={})",
                        desc.color_count, desc.depth_aspect(), desc.stencil_aspect());
        }
    }
    Record([this, state = new_state](vk::CommandBuffer cmdbuf) {
        ReplayBeginRendering(cmdbuf, state);
    });
}

namespace {
DcpRendering::Shape RenderingShape(const vk::RenderingInfo& info);
DcpRendering::Shape RenderingShape(const RenderState& state);
DcpRendering::Details RenderingDetails(const RenderState& state, vk::CommandBuffer cmdbuf);
} // namespace

void Scheduler::ReplayBeginRendering(vk::CommandBuffer cmdbuf, const RenderState& state) {
    std::array<vk::RenderingAttachmentInfo, 8> color_attachments{};
    for (u32 i = 0; i < state.num_color_attachments; ++i) {
        const auto& cb = state.color_attachments[i];
        color_attachments[i] = vk::RenderingAttachmentInfo{
            .imageView = cb.image_view,
            .imageLayout = cb.image_layout,
            .loadOp = cb.is_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
            .storeOp = vk::AttachmentStoreOp::eStore,
            .clearValue = vk::ClearValue{.color = vk::ClearColorValue{.uint32 = cb.clear_value}},
        };
    }

    const auto& db = state.depth_stencil_attachment;
    const vk::RenderingAttachmentInfo depth_attachment = {
        .imageView = db.image_view,
        .imageLayout = db.image_layout,
        .loadOp = db.depth_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue =
            vk::ClearValue{.depthStencil = vk::ClearDepthStencilValue{.depth = std::bit_cast<float>(
                                                                          db.clear_value[0])}},
    };
    const vk::RenderingAttachmentInfo stencil_attachment = {
        .imageView = db.image_view,
        .imageLayout = db.image_layout,
        .loadOp = db.stencil_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue = vk::ClearValue{.depthStencil =
                                         vk::ClearDepthStencilValue{.stencil = db.clear_value[1]}},
    };

    const vk::RenderingInfo info = {
        .renderArea =
            {
                .offset = {0, 0},
                .extent = {state.width, state.height},
            },
        .layerCount = state.num_layers,
        .colorAttachmentCount = state.num_color_attachments,
        .pColorAttachments = color_attachments.data(),
        .pDepthAttachment = db.has_depth ? &depth_attachment : nullptr,
        .pStencilAttachment = db.has_stencil ? &stencil_attachment : nullptr,
    };

    OpenReplayRendering(cmdbuf, false);
    auto& trace = DcpRendering::Global();
    trace.Begin(RenderingShape(info), Common::GpuTrace::CurrentThreadId(),
                RenderingDetails(state, cmdbuf));
    cmdbuf.beginRendering(info);
    trace.End();
}

namespace {
enum class RenderingMismatch { EndWithoutBegin, BeginWhileOpen, OpenAtSubmit };

void ReportRenderingMismatch(RenderingMismatch kind) {
    Common::GpuTrace::Record(Common::GpuTrace::Event::RenderingMismatch, u64(kind));
    static std::atomic<u32> reported{};
    if (reported.fetch_add(1, std::memory_order_relaxed) < 4) {
        LOG_WARNING(Render_Vulkan, "Unpaired rendering in the command buffer ({})",
                    kind == RenderingMismatch::EndWithoutBegin  ? "end without begin"
                    : kind == RenderingMismatch::BeginWhileOpen ? "begin while open"
                                                                : "open at submission");
    }
}

DcpRendering::Shape RenderingShape(const vk::RenderingInfo& info) {
    DcpRendering::Shape shape{
        .colors = info.colorAttachmentCount,
        .depth = info.pDepthAttachment != nullptr,
        .stencil = info.pStencilAttachment != nullptr,
        .width = info.renderArea.extent.width,
        .height = info.renderArea.extent.height,
        .layers = info.layerCount,
    };
    for (u32 i = 0; i < info.colorAttachmentCount && i < 8; ++i) {
        if (!info.pColorAttachments[i].imageView) {
            shape.unbound_colors |= 1u << i;
        }
    }
    shape.null_depth_stencil_view = (info.pDepthAttachment && !info.pDepthAttachment->imageView) ||
                                    (info.pStencilAttachment && !info.pStencilAttachment->imageView);
    return shape;
}

DcpRendering::Shape RenderingShape(const RenderState& state) {
    const auto& ds = state.depth_stencil_attachment;
    DcpRendering::Shape shape{
        .colors = state.num_color_attachments,
        .depth = ds.has_depth,
        .stencil = ds.has_stencil,
        .width = state.width,
        .height = state.height,
        .layers = state.num_layers,
    };
    for (u32 i = 0; i < state.num_color_attachments && i < shape.colors; ++i) {
        if (!state.color_attachments[i].image_view) {
            shape.unbound_colors |= 1u << i;
        }
    }
    shape.null_depth_stencil_view =
        (ds.has_depth || ds.has_stencil) && !ds.image_view;
    return shape;
}

DcpRendering::Details RenderingDetails(const RenderState& state, vk::CommandBuffer cmdbuf) {
    DcpRendering::Details details{.command_buffer = reinterpret_cast<uintptr_t>(VkCommandBuffer(cmdbuf))};
    const auto describe = [](const RenderAttachment& attachment, bool clear) {
        return DcpRendering::Attachment{u32(attachment.format), u32(attachment.image_layout),
                                        u32(attachment.samples), clear};
    };
    for (u32 i = 0; i < state.num_color_attachments; ++i) {
        const auto& color = state.color_attachments[i];
        details.colors[i] = describe(color, color.is_clear != 0);
    }
    const auto& ds = state.depth_stencil_attachment;
    if (ds.has_depth) details.depth = describe(ds, ds.depth_clear);
    if (ds.has_stencil) details.stencil = describe(ds, ds.stencil_clear);
    return details;
}
} // namespace

void Scheduler::OpenReplayRendering(vk::CommandBuffer cmdbuf, bool legacy) {
    if (replay_rendering.IsOpen()) {
        ReportRenderingMismatch(RenderingMismatch::BeginWhileOpen);
        ReplayEndRendering(cmdbuf);
    }
    replay_rendering.Begin();
    replay_legacy = legacy;
}

void Scheduler::ReplayBeginClassic(vk::CommandBuffer cmdbuf, const RenderState& state,
                                   const GpuCompat::ClassicAttachmentIndices& indices,
                                   vk::RenderPass pass, vk::Framebuffer framebuffer) {
    std::array<vk::ClearValue, GpuCompat::MaxClassicColorAttachments + 1> clears{};
    for (u32 i = 0; i < state.num_color_attachments; ++i) {
        const u32 index = indices.colors[i];
        if (index == GpuCompat::UnusedClassicAttachment) {
            continue;
        }
        clears[index] = {
            .color = vk::ClearColorValue{.uint32 = state.color_attachments[i].clear_value},
        };
    }
    const auto& ds = state.depth_stencil_attachment;
    if (indices.depth_stencil != GpuCompat::UnusedClassicAttachment) {
        clears[indices.depth_stencil] = {
            .depthStencil =
                vk::ClearDepthStencilValue{
                    .depth = std::bit_cast<float>(ds.clear_value[0]),
                    .stencil = ds.clear_value[1],
                },
        };
    }
    const vk::RenderPassBeginInfo info{
        .renderPass = pass,
        .framebuffer = framebuffer,
        .renderArea = {{0, 0}, {state.width, state.height}},
        .clearValueCount = indices.count,
        .pClearValues = clears.data(),
    };
    OpenReplayRendering(cmdbuf, true);
    auto& trace = DcpRendering::Global();
    trace.Begin(RenderingShape(state), Common::GpuTrace::CurrentThreadId(),
                RenderingDetails(state, cmdbuf), true);
    cmdbuf.beginRenderPass(info, vk::SubpassContents::eInline);
    trace.End();
}

void Scheduler::ReplayEndRendering(vk::CommandBuffer cmdbuf) {
    if (!replay_rendering.End()) {
        ReportRenderingMismatch(RenderingMismatch::EndWithoutBegin);
        return;
    }
    auto& trace = DcpRendering::Global();
    trace.BeginEnd();
    if (replay_legacy) {
        cmdbuf.endRenderPass();
    } else {
        cmdbuf.endRendering();
    }
    trace.End();
}

void Scheduler::EndRendering(DcpStats::PassEnd cause) {
    if (!is_rendering) {
        return;
    }
    DcpStats::pass_ends[static_cast<unsigned>(cause)].fetch_add(1, std::memory_order_relaxed);
    is_rendering = false;
    Record([this](vk::CommandBuffer cmdbuf) { ReplayEndRendering(cmdbuf); });
}

void Scheduler::TraceDirectRecording(void* caller) {
    static const bool enabled = [] {
        const char* env = std::getenv("DCP_RECORDER_TRACE");
        return env && env[0] == '1';
    }();
    if (!enabled) {
        return;
    }
    static std::mutex mutex;
    static std::unordered_map<void*, u64> callers;
    static u64 calls;
    std::scoped_lock lk{mutex};
    ++callers[caller];
    if (++calls % 2000) {
        return;
    }
    std::vector<std::pair<u64, void*>> top;
    for (const auto& [address, count] : callers) {
        top.emplace_back(count, address);
    }
    std::ranges::sort(top, std::greater{});
    for (size_t i = 0; i < std::min<size_t>(top.size(), 8); ++i) {
#ifdef _WIN32
        struct { const char* dli_fname; void* dli_fbase; } info{nullptr, nullptr};
#else
        Dl_info info{};
        dladdr(top[i].second, &info);
#endif
        std::printf("Recorder sync caller: %llu x %s+0x%lx\n",
                    static_cast<unsigned long long>(top[i].first),
                    info.dli_fname ? info.dli_fname : "?",
                    static_cast<unsigned long>(reinterpret_cast<uintptr_t>(top[i].second) -
                                               reinterpret_cast<uintptr_t>(info.dli_fbase)));
    }
    callers.clear();
}

std::unique_ptr<RecordChunk> Scheduler::AcquireChunk() {
    std::scoped_lock lk{recorder_mutex};
    if (free_chunks.empty()) {
        return std::make_unique<RecordChunk>();
    }
    auto chunk = std::move(free_chunks.back());
    free_chunks.pop_back();
    return chunk;
}

void Scheduler::SignalAfterHostCopies(std::function<void()> signal) {
    if (!IsRecordingDeferred()) {
        WaitHostCopies();
        signal();
        return;
    }
    DcpCopyPool::FlushBatch();
    deferred_signals_issued.fetch_add(1, std::memory_order_relaxed);
    Record([signal = std::move(signal), done = deferred_signals_done](vk::CommandBuffer) mutable {
        DcpCopyPool::AfterCopies([signal = std::move(signal), done = std::move(done)] {
            signal();
            done->fetch_add(1, std::memory_order_release);
        });
    });
    KickRecording(true);
}

void Scheduler::WaitDeferredSignals() {
    const u64 issued = deferred_signals_issued.load(std::memory_order_relaxed);
    if (deferred_signals_done->load(std::memory_order_acquire) >= issued ||
        DcpToggle::Disabled(DcpToggle::OrderedGuestWrites)) {
        return;
    }
    DcpStats::WaitTimer timer{DcpStats::host_copies_wait_ns};
    KickRecording(true);
    while (deferred_signals_done->load(std::memory_order_acquire) < issued) {
        // Helps the copy threads the signals wait for.
        DcpCopyPool::WaitAsync();
        std::this_thread::yield();
    }
}

void Scheduler::WaitHostCopies() {
    if (host_copies_done.load(std::memory_order_acquire) < host_copies_issued) {
        DcpStats::WaitTimer timer{DcpStats::host_copies_wait_ns};
        DcpStats::host_copy_waits.fetch_add(1, std::memory_order_relaxed);
        KickRecording(true);
        while (host_copies_done.load(std::memory_order_acquire) < host_copies_issued) {
            std::this_thread::yield();
        }
    }
    DcpStats::WaitTimer timer{DcpStats::copy_threads_wait_ns};
    DcpCopyPool::WaitAsync();
}

void Scheduler::KickRecording(bool force) {
    if (!recording_threaded) {
        return;
    }
    recording_owner.store(std::this_thread::get_id(), std::memory_order_relaxed);
    // Callers kick where nobody holds the raw command buffer: deferral resumes.
    direct_mode = false;
    // Batches of tens of KiB keep the queue handoff cheap relative to the work it carries.
    if (!force && full_chunks.empty() && record_chunk->Size() < 32 * 1024) {
        return;
    }
    if (full_chunks.empty() && record_chunk->Empty()) {
        return;
    }
    // Fault handling records inline on this thread, so the current chunk is never left null.
    std::unique_ptr<RecordChunk> filled;
    if (!record_chunk->Empty()) {
        filled = std::exchange(record_chunk, AcquireChunk());
    }
    bool wake;
    {
        std::scoped_lock lk{recorder_mutex};
        for (auto& chunk : full_chunks) {
            recorder_queue.push_back(std::move(chunk));
        }
        if (filled) {
            recorder_queue.push_back(std::move(filled));
        }
        wake = recorder_sleeping;
        queued_chunks.store(recorder_queue.size(), std::memory_order_release);
    }
    full_chunks.clear();
    // A busy recorder picks the new chunks up by itself: waking it is a syscall per draw.
    if (wake) {
        recorder_cv.notify_one();
    }
}

void Scheduler::SyncRecording() {
    if (!recording_threaded) {
        return;
    }
    KickRecording(true);
    DcpStats::WaitTimer timer{DcpStats::sync_recording_ns};
    std::unique_lock lk{recorder_mutex};
    recorder_idle_cv.wait(lk, [this] { return recorder_queue.empty() && !recorder_busy; });
}

void Scheduler::RecorderThread(std::stop_token stoken) {
    Common::SetCurrentThreadName("dcp:VkRecorder");
    [[maybe_unused]] DcpAdpf::FrameThread adpf_thread;
    DcpStats::recorder_thread.Set();
    while (true) {
        // Spin briefly before sleeping: the next chunk usually follows within microseconds,
        // and a sleeping recorder costs the GPU thread a wake-up syscall per kick. With few
        // hardware threads the spin would take time from guest threads.
        static const auto spin_time = std::chrono::microseconds(
            DcpThreads::Available() >= 12 ? 200 : 20);
        const auto spin_until = std::chrono::steady_clock::now() + spin_time;
        for (u32 spins = 1; queued_chunks.load(std::memory_order_acquire) == 0; ++spins) {
            DcpCpuPause();
            // The clock is read every 256 pauses, not per iteration.
            if (!(spins & 255) &&
                (stoken.stop_requested() || std::chrono::steady_clock::now() >= spin_until)) {
                break;
            }
        }
        std::unique_ptr<RecordChunk> chunk;
        {
            std::unique_lock lk{recorder_mutex};
            recorder_sleeping = true;
            recorder_cv.wait(lk, stoken, [this] { return !recorder_queue.empty(); });
            recorder_sleeping = false;
            if (recorder_queue.empty()) {
                return; // stop requested
            }
            chunk = std::move(recorder_queue.front());
            recorder_queue.pop_front();
            queued_chunks.store(recorder_queue.size(), std::memory_order_release);
            recorder_busy = true;
        }
        // current_cmdbuf only changes after SyncRecording(), which waits for this thread.
        chunk->Execute(current_cmdbuf);
        {
            std::scoped_lock lk{recorder_mutex};
            free_chunks.push_back(std::move(chunk));
            recorder_busy = false;
            if (recorder_queue.empty()) {
                recorder_idle_cv.notify_all();
            }
        }
    }
}

void Scheduler::Flush(SubmitInfo& info) {
    // When flushing, we only send data to the driver; no waiting is necessary.
    SubmitExecution(info);
}

void Scheduler::Flush() {
    SubmitInfo info{};
    Flush(info);
}

void Scheduler::Finish(std::source_location caller) {
    // When finishing, we need to wait for the submission to have executed on the device.
    const u64 presubmit_tick = CurrentTick();
    const bool diagnose = WaitDiagnostics::Enabled();
    const auto start = diagnose ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    SubmitInfo info{};
    SubmitExecution(info);
    const u64 submit_ns = diagnose ? std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - start).count() : 0;
    Wait(presubmit_tick, caller, submit_ns);
}

void Scheduler::WaitSubmitted(std::source_location caller) {
    const u64 tick = CurrentTick();
    if (tick > 1) {
        Wait(tick - 1, caller);
    }
}

void Scheduler::Wait(u64 tick, std::source_location caller, u64 submit_ns) {
    const bool diagnose = WaitDiagnostics::Enabled();
    auto start = diagnose ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    if (tick >= work_semaphore.CurrentTick()) {
        // Make sure we are not waiting for the current tick without signalling
        SubmitInfo info{};
        Flush(info);
    }
    DcpStats::WaitTimer timer{DcpStats::tick_wait_ns};
    const auto submitted = diagnose ? std::chrono::steady_clock::now() : start;
    work_semaphore.Wait(tick);
    if (diagnose) {
        const auto completed = std::chrono::steady_clock::now();
        WaitDiagnostics::Get().Add(caller.file_name(), caller.line(),
            submit_ns + std::chrono::duration_cast<std::chrono::nanoseconds>(submitted - start).count(),
            std::chrono::duration_cast<std::chrono::nanoseconds>(completed - submitted).count());
    }
}

void Scheduler::PopPendingOperations() {
    if (num_pending_ops.load(std::memory_order_acquire) == 0) {
        return; // every draw comes here
    }
    std::unique_lock lk(pending_ops_mutex);
    // dcp: this runs on every draw and dispatch. Querying the timeline semaphore is an
    // ioctl, so it is skipped when nothing waits and done once per 32 calls (~0.3 ms; reading
    // the clock per draw instead was itself a hot spot).
    if (pending_ops.empty()) {
        return;
    }
    if (!work_semaphore.IsFree(pending_ops.front().gpu_tick)) {
        if ((++pending_polls & 31) != 0 && !DcpToggle::Disabled(DcpToggle::PendingPollLimit)) {
            return;
        }
        work_semaphore.Refresh();
    }
    while (!pending_ops.empty() && work_semaphore.IsFree(pending_ops.front().gpu_tick)) {
        pending_ops.front().callback();
        pending_ops.pop();
        num_pending_ops.fetch_sub(1, std::memory_order_release);
    }
}

void Scheduler::AllocateWorkerCommandBuffers() {
    const vk::CommandBufferBeginInfo begin_info = {
        .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
    };

    current_cmdbuf = command_pool.Commit();
    Check(current_cmdbuf.begin(begin_info));
    replay_rendering.Reset();
    if (frame_time) {
        frame_time->BeginBuffer(current_cmdbuf);
    }

    // Invalidate dynamic state so it gets applied to the new command buffer.
    dynamic_state.Invalidate();

#if TRACY_GPU_ENABLED
    auto* profiler_ctx = instance.GetProfilerContext();
    if (profiler_ctx) {
        static const auto scope_loc =
            GPU_SCOPE_LOCATION("Guest Frame", MarkersPalette::GpuMarkerColor);
        new (profiler_scope) tracy::VkCtxScope{profiler_ctx, &scope_loc, current_cmdbuf, true};
    }
#endif
}

void Scheduler::SubmitExecution(SubmitInfo& info) {
    if (Common::DeviceLost::IsLost()) {
        Common::DeviceLost::Global().Observe("vkQueueSubmit");
        return;
    }
    std::scoped_lock lk{submit_mutex};
    const u64 signal_value = work_semaphore.NextTick();

#if TRACY_GPU_ENABLED
    auto* profiler_ctx = instance.GetProfilerContext();
    if (profiler_ctx) {
        profiler_scope->~VkCtxScope();
        TracyVkCollect(profiler_ctx, current_cmdbuf);
    }
#endif

    if (on_submit) {
        on_submit(info);
    }

    EndRendering(DcpStats::PassEnd::Submit);
    if (auto* profiler = GpuProfiler::Get(); profiler && profiler->Records(this)) {
        // Until the next submission's first timestamp: mostly the GPU waiting for it.
        profiler->Mark(0x5B317ull, [] { return std::string{"(between submissions: GPU idle)"}; });
    }
    SyncRecording();
    // Guest memory copies into staging read by this submission (copy threads).
    WaitHostCopies();
    if (replay_rendering.IsOpen()) {
        ReportRenderingMismatch(RenderingMismatch::OpenAtSubmit);
        ReplayEndRendering(current_cmdbuf);
    }
    if (frame_time) {
        frame_time->EndBuffer(current_cmdbuf, signal_value);
    }
    Check(current_cmdbuf.end());

    const vk::Semaphore timeline = work_semaphore.Handle();
    info.AddSignal(timeline, signal_value);

    std::array<vk::PipelineStageFlags, std::tuple_size_v<decltype(info.wait_semas)>>
        wait_stage_masks;
    wait_stage_masks.fill(vk::PipelineStageFlagBits::eAllCommands);

    const vk::TimelineSemaphoreSubmitInfo timeline_si = {
        .waitSemaphoreValueCount = info.num_wait_semas,
        .pWaitSemaphoreValues = info.wait_ticks.data(),
        .signalSemaphoreValueCount = info.num_signal_semas,
        .pSignalSemaphoreValues = info.signal_ticks.data(),
    };

    const vk::SubmitInfo submit_info = {
        .pNext = &timeline_si,
        .waitSemaphoreCount = info.num_wait_semas,
        .pWaitSemaphores = info.wait_semas.data(),
        .pWaitDstStageMask = wait_stage_masks.data(),
        .commandBufferCount = 1U,
        .pCommandBuffers = &current_cmdbuf,
        .signalSemaphoreCount = info.num_signal_semas,
        .pSignalSemaphores = info.signal_semas.data(),
    };

    ImGui::Core::TextureManager::Submit();
    const s32 submit_result = Common::DeviceLost::CallWhileHealthy(
        Common::DeviceLost::Global(), Common::DeviceLost::Operation::QueueSubmit, "submit",
        signal_value, work_semaphore.GetTimeline(), [&] {
            const vk::Result result = instance.GetGraphicsQueue().submit(submit_info, info.fence);
            // Before a loss report: the trace then names the submission that met it.
            Common::GpuTrace::Record(Common::GpuTrace::Event::Submit, signal_value, info.num_wait_semas,
                                     info.num_wait_semas ? info.wait_ticks[0] : 0,
                                     u64(u32(result)) | u64(work_semaphore.GetTimeline()) << 32);
            return result;
        });
    if (submit_result != Common::DeviceLost::Success) {
        Common::GpuTrace::VulkanFailure("submit", submit_result, signal_value, work_semaphore.GetTimeline());
    }
    ASSERT_MSG(submit_result == Common::DeviceLost::Success, "Queue submit failed: {}",
               vk::to_string(vk::Result(submit_result)));
    Common::DeviceLost::Global().NoteSubmitted(work_semaphore.GetTimeline(), signal_value);
    Common::GpuTrace::NoteSubmitted(work_semaphore.GetTimeline(), signal_value);
    if (work_semaphore.GetTimeline() == Common::DeviceLost::Timeline::Draw) {
        Common::GpuTrace::SetPendingWork(num_pending_ops.load(std::memory_order_relaxed),
                                         queued_chunks.load(std::memory_order_relaxed));
    }
    static const bool first_submission = (sos_checkpoint("GPU: first Vulkan queue submission"), true);
    (void)first_submission;

    work_semaphore.Refresh();
    AllocateWorkerCommandBuffers();

    // Apply pending operations
    PopPendingOperations();
}

void Scheduler::PriorityPendingOpsThread(std::stop_token stoken) {
    Common::SetCurrentThreadName("shadPS4:GpuSchedPriorityPendingOpsRunner");

    while (!stoken.stop_requested()) {
        PendingOp op;
        {
            std::unique_lock lk(priority_pending_ops_mutex);
            priority_pending_ops_cv.wait(lk, stoken,
                                         [this] { return !priority_pending_ops.empty(); });
            if (stoken.stop_requested()) {
                break;
            }

            op = std::move(priority_pending_ops.front());
            priority_pending_ops.pop();
        }

        work_semaphore.Wait(op.gpu_tick);
        if (stoken.stop_requested()) {
            break;
        }

        op.callback();
    }
}

void DynamicState::Commit(const Instance& instance, const vk::CommandBuffer& cmdbuf) {
    // A null command buffer only updates the dirty flags, exactly as recording would.
    CommitWith(instance.IsDepthBoundsSupported(), instance.IsDynamicColorWriteMaskSupported(),
               instance.IsAttachmentFeedbackLoopLayoutSupported(),
               instance.IsExtendedDynamicStateSupported(),
               instance.IsExtendedDynamicState2Supported(), [&](auto&& command) {
                   if (cmdbuf) {
                       command(cmdbuf);
                   }
               });
}

} // namespace Vulkan
