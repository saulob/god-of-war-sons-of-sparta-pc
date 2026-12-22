// Draws that share a render pass (video_core/renderer_vulkan/vk_pass_merge.h), the image collector's reading of memory
// (texture_cache/gc_pressure.h), the sleeping wait for the draw recording thread (gpu/shim/dcp_drain_gate.h), the GPU
// time of a frame (dcp_gpu_time.h), SMAA's output format, and the renderer's use of them. No Vulkan device is used.
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "dcp_drain_gate.h"
#include "dcp_gpu_time.h"
#include "dcp_switch.h"
#include "video_core/renderer_vulkan/host_passes/smaa_output.h"
#include "video_core/renderer_vulkan/vk_pass_merge.h"
#include "video_core/texture_cache/gc_pressure.h"

#define SOS_STRING_(x) #x
#define SOS_STRING(x) SOS_STRING_(x)

namespace {

using namespace Vulkan;
using DcpStats::PassEnd;
using Access = vk::AccessFlagBits2;
using Layout = vk::ImageLayout;

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const char* label) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("  [fail] %s\n", label);
    }
}

std::string Source(const char* relative) {
    std::ifstream in(std::filesystem::path(SOS_STRING(SOS_SOURCE_DIR)) / relative, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    std::string text = out.str();
    std::erase(text, '\r');
    return text;
}

bool Has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

bool InOrder(const std::string& text, std::initializer_list<const char*> parts) {
    std::size_t at = 0;
    for (const char* part : parts) {
        at = text.find(part, at);
        if (at == std::string::npos) {
            return false;
        }
        at += std::string(part).size();
    }
    return true;
}

/// The body of a function up to the closing brace in the first column.
std::string Body(const std::string& text, const char* signature) {
    const std::size_t begin = text.find(signature);
    return begin == std::string::npos ? "" : text.substr(begin, text.find("\n}\n", begin) - begin);
}

// Handles are only compared.
vk::ImageView View(std::uintptr_t value) { return vk::ImageView{reinterpret_cast<VkImageView>(value)}; }

RenderAttachment Attachment(std::uintptr_t view, Layout layout, vk::Format format) {
    RenderAttachment out{};
    out.image_view = View(view);
    out.image_layout = layout;
    out.format = format;
    out.samples = vk::SampleCountFlagBits::e1;
    return out;
}

RenderState Pass(std::initializer_list<std::uintptr_t> colors, std::uintptr_t depth) {
    RenderState out{};
    out.width = 1696;
    out.height = 728;
    out.num_layers = 1;
    for (const auto view : colors) {
        auto& slot = out.color_attachments[out.num_color_attachments++];
        if (view != 0) {
            slot = Attachment(view, Layout::eColorAttachmentOptimal, vk::Format::eR8G8B8A8Unorm);
        }
    }
    if (depth != 0) {
        auto& slot = out.depth_stencil_attachment;
        slot = Attachment(depth, Layout::eDepthStencilAttachmentOptimal, vk::Format::eD32SfloatS8Uint);
        slot.has_depth = slot.has_stencil = true;
    }
    return out;
}

bool Joins(const RenderState& open, const RenderState& next, bool untouched = true) {
    return PassMerge::CanJoin(open, next, [&](u32) { return untouched; });
}

void TestJoining() {
    const RenderState open = Pass({1, 2}, 9);
    Check(Joins(open, open) && Joins(open, Pass({1}, 9)) && Joins(open, Pass({1, 2}, 0)) && Joins(open, Pass({}, 9)) &&
              Joins(open, Pass({0, 2}, 9)),
          "a draw with some of the pass's targets records into it");
    Check(!Joins(open, Pass({1}, 9), false) && Joins(open, open, false),
          "a target the draw uses in another way ends the pass, unless the draw attaches it too");
    std::vector<u32> asked;
    PassMerge::CanJoin(open, Pass({1}, 0), [&](u32 slot) {
        asked.push_back(slot);
        return true;
    });
    Check(asked == std::vector<u32>({1, PassMerge::DepthSlot}), "every target the draw leaves out is asked about");
    Check(!Joins(open, Pass({3, 2}, 9)) && !Joins(open, Pass({1, 2}, 8)) && !Joins(open, Pass({1, 2, 3}, 9)) &&
              !Joins(Pass({1}, 0), Pass({1}, 9)) && !Joins(Pass({1, 0}, 9), Pass({1, 2}, 9)),
          "a target the pass does not have starts another pass");
    Check(!Joins(open, Pass({}, 0)), "a draw without targets does not join");

    for (const int field : {0, 1, 2}) {
        RenderState other = open;
        (field == 0 ? other.width : field == 1 ? other.height : other.num_layers) += 1;
        Check(!Joins(open, other), "another render area starts another pass");
    }
    RenderState cleared = open;
    cleared.color_attachments[0].is_clear = 1;
    Check(!Joins(open, cleared), "a clear starts another pass");
    cleared = open;
    cleared.depth_stencil_attachment.depth_clear = true;
    Check(!Joins(open, cleared), "a depth clear starts another pass");
    RenderState read_only = open;
    read_only.depth_stencil_attachment.image_layout = Layout::eDepthStencilReadOnlyOptimal;
    Check(!Joins(open, read_only), "a target in another layout starts another pass");
    RenderState multisampled = open;
    multisampled.color_attachments[1].samples = vk::SampleCountFlagBits::e4;
    Check(!Joins(multisampled, Pass({1}, 9)), "a multisampled target is never left out");
}

void TestClears() {
    RenderState state = Pass({1, 2}, 9);
    state.color_attachments[1].is_clear = 1;
    state.color_attachments[1].clear_value = {1, 2, 3, 4};
    auto& depth = state.depth_stencil_attachment;
    depth.depth_clear = depth.stencil_clear = true;
    depth.clear_value = {5, 6};
    Check(PassMerge::WithoutClears(state) == Pass({1, 2}, 9), "the draws after the first find the pass without its clears");
    Check(PassMerge::SameTargets(state, Pass({1, 2}, 9)) && !PassMerge::SameTargets(state, Pass({1, 3}, 9)) &&
              !PassMerge::SameTargets(state, Pass({1, 2}, 8)) && !PassMerge::SameTargets(state, Pass({1}, 9)),
          "a pass with the targets of the one before is recognized");
}

void TestDepthUse() {
    using namespace PassMerge;
    const ImageUse written = WritableDepth(true), read = SharedReadDepth(), sampled_once{Layout::eGeneral};
    Check(DepthTargetUse(true, true, false, written) == written && DepthTargetUse(true, false, false, written) == written,
          "a draw that only tests keeps the depth target where the draws that write it have it");
    Check(DepthTargetUse(true, true, false, read) == written, "a draw that writes depth never has it read-only");
    Check(DepthTargetUse(true, false, true, written) == read && DepthTargetUse(true, false, false, read) == read,
          "a depth target that is sampled too is read-only, and stays so until a write");
    Check(DepthTargetUse(false, false, false, sampled_once).layout == Layout::eDepthAttachmentOptimal &&
              written.layout == Layout::eDepthStencilAttachmentOptimal,
          "a format without stencil has no stencil layout");
    Check(bool(read.access & Access::eShaderRead) && bool(read.access & Access::eDepthStencilAttachmentRead) &&
              !(read.access & Access::eDepthStencilAttachmentWrite) && bool(written.access & Access::eDepthStencilAttachmentWrite),
          "the read-only use covers the test and the shader and no write");
}

vk::ImageMemoryBarrier2 Barrier(vk::AccessFlags2 from, vk::AccessFlags2 to) {
    vk::ImageMemoryBarrier2 out{};
    out.srcAccessMask = from;
    out.dstAccessMask = to;
    return out;
}

void TestCauses() {
    const auto cause = [](std::vector<vk::ImageMemoryBarrier2> images) { return PassMerge::BarrierCause(images); };
    const auto sampled = Barrier(Access::eColorAttachmentWrite, Access::eShaderRead);
    const auto target = Barrier(Access::eShaderRead, Access::eColorAttachmentWrite);
    const auto depth = Barrier(Access::eDepthStencilAttachmentWrite, Access::eDepthStencilAttachmentRead);
    const auto first = Barrier({}, Access::eShaderRead);
    Check(cause({}) == PassEnd::Memory && cause({sampled}) == PassEnd::Sampled && cause({target}) == PassEnd::Written &&
              cause({depth}) == PassEnd::DepthUse && cause({first}) == PassEnd::Barrier,
          "each kind of barrier has its own cause");
    Check(cause({first, target, sampled}) == PassEnd::Sampled && cause({target, depth}) == PassEnd::DepthUse,
          "several barriers count once, under the first cause of the list");
}

void TestSwitch() {
    using DcpSwitch::Choose;
    Check(Choose(true, nullptr) && !Choose(false, nullptr), "without an override the platform decides");
    Check(!Choose(true, "0") && Choose(false, "1"), "an override decides for a comparison");
    Check(Choose(true, "") && Choose(true, "2") && Choose(true, "00") && !Choose(false, "10"), "any other text is no override");
}

void TestDrainGate() {
    DcpDrainGate gate;
    std::atomic<std::uint64_t> consumed{0};
    std::atomic<bool> late{false};
    constexpr std::uint64_t kPackets = 20000;
    std::thread consumer([&] {
        for (std::uint64_t at = 1; at <= kPackets; ++at) {
            if (at % 512 == 0) {
                std::this_thread::sleep_for(std::chrono::microseconds(100));
            }
            gate.Consume(consumed, at);
        }
    });
    std::thread([] {
        std::this_thread::sleep_for(std::chrono::seconds(10));
        std::printf("  [fail] a wake-up got lost\n");
        std::fflush(stdout);
        std::_Exit(2);
    }).detach();
    for (std::uint64_t target = 1; target <= kPackets; target += target % 7 + 1) {
        while (consumed.load() < target) {
            gate.Sleep(consumed, target);
        }
        late = late || consumed.load() < target;
    }
    consumer.join();
    gate.Sleep(consumed, kPackets);
    Check(!late, "the waiter goes on once its position is consumed, and does not sleep when it already is");
}

void TestGpuTime() {
    using namespace DcpGpuTime;
    const std::array<std::uint64_t, 6> apart{100, 200, 250, 300, 1000, 1100};
    const std::array<std::uint64_t, 4> overlapping{100, 200, 150, 260};
    const std::array<std::uint64_t, 4> inside{100, 400, 150, 260};
    Check(Busy(apart, 64) == 250 && Busy({}, 64) == 0, "the time between command buffers is not GPU time");
    Check(Busy(overlapping, 64) == 160 && Busy(inside, 64) == 300, "command buffers that overlap count once");
    const std::array<std::uint64_t, 2> wrapped{(1ull << 48) - 10, 30};
    Check(Busy(wrapped, 48) == 40 && Ticks(~0ull, 4, 64) == 5, "a counter that starts over in between still gives the time");
}

void TestCollector() {
    using namespace VideoCore;
    constexpr u64 MiB = 1ull << 20;
    Check(MemoryInUse(1156 * MiB, 266 * MiB) == 890 * MiB && MemoryInUse(100, 0) == 100 && MemoryInUse(100, 200) == 0,
          "the room freed images left is not in use");
    Check(EvictionAge(true, true, true) == 16 && EvictionAge(false, true, true) == 80,
          "images needed again do not hold the collector back under pressure");
    Check(EvictionAge(false, false, false) == 160 && EvictionAge(false, false, true) > 160,
          "without pressure they keep images longer");

    EvictedImages evicted;
    const u64 key = EvictedImages::Key(0x9200000000, 4 * MiB, 37);
    Check(!evicted.Take(key), "a new image was not evicted before");
    evicted.Add(key);
    Check(!evicted.Take(EvictedImages::Key(0x9200000000, 4 * MiB, 43)) && !evicted.Take(EvictedImages::Key(0x9200400000, 4 * MiB, 37)) &&
              !evicted.Take(EvictedImages::Key(0x9200000000, 2 * MiB, 37)),
          "another format, address or size is another image");
    Check(evicted.Take(key) && !evicted.Take(key), "an evicted image that comes back counts once");
    int found = 0;
    for (u64 i = 0; i < 256; ++i) evicted.Add(EvictedImages::Key(0x9200000000 + i * 0x10000, 0x10000, 37));
    for (u64 i = 0; i < 256; ++i) found += evicted.Take(EvictedImages::Key(0x9200000000 + i * 0x10000, 0x10000, 37));
    Check(found > 192, "neighbouring images rarely share a slot");
}

void TestSmaaOutput() {
    using enum vk::Format;
    using HostPasses::SmaaOutputFormat;
    for (const auto input : {eUndefined, eR8G8B8A8Srgb, eA2B10G10R10UnormPack32}) {
        Check(SmaaOutputFormat(input, false) == eR16G16B16A16Sfloat, "the desktop output stays half float");
    }
    Check(SmaaOutputFormat(eR8G8B8A8Srgb, true) == eR8G8B8A8Srgb && SmaaOutputFormat(eB8G8R8A8Srgb, true) == eR8G8B8A8Srgb,
          "linear values from an sRGB image are stored with the sRGB curve, not in eight linear bits");
    Check(SmaaOutputFormat(eR8G8B8A8Unorm, true) == eR8G8B8A8Unorm &&
              SmaaOutputFormat(eA2R10G10B10UnormPack32, true) == eA2B10G10R10UnormPack32,
          "encoded values keep their bits per channel");
    Check(SmaaOutputFormat(eR16G16B16A16Sfloat, true) == eR16G16B16A16Sfloat && SmaaOutputFormat(eB10G11R11UfloatPack32, true) == eR16G16B16A16Sfloat,
          "any other input keeps the half float output");
}

void TestUse() {
    const std::string instance = Source("gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp");
    Check(InOrder(instance, {"merges_passes = DcpSwitch::OnAndroid(\"SOS_PASS_MERGE\", \"debug.sos.pass_merge\");", "modern && merges_passes &&",
                             ".dynamicRenderingUnusedAttachments &&", "add_extension(VK_EXT_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_EXTENSION_NAME);"}),
          "leaving attachments out needs the driver's extension and feature");
    Check(InOrder(Source("gpu/shim/dcp_switch.h"), {"#ifdef __ANDROID__", "return Choose(true, override_value);", "#else",
                                                    "return Choose(false, override_value);"}),
          "the changes are on by default on Android only");

    const std::string rasterizer = Source("gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp");
    const std::string join = Body(rasterizer, "void Rasterizer::JoinOpenPass(");
    Check(InOrder(join, {"!instance.IsUnusedAttachmentsSupported()", "attachment_feedback_loop", "num_samples != 1",
                         "pass_images.serial != scheduler.PassSerial()", "pass_images.generation != texture_cache.RegistryGeneration()",
                         "return;", "PassMerge::CanJoin(*open, state, untouched)", "state = *open;"}),
          "a draw joins only the pass whose images are known and still registered");
    Check(InOrder(join, {"image.binding.is_bound", "image.backing == pass_images.backings[slot]", "image.backing->state.layout == layout"}),
          "a target left out is neither bound, replaced nor in another layout");
    for (const char* draw : {"void Rasterizer::DrawRecord(", "void Rasterizer::DrawIndirectRecord("}) {
        Check(InOrder(Body(rasterizer, draw), {"runtime.FlushBarriers();", "JoinOpenPass(pipeline, state);", "scheduler.BeginRendering(state);",
                                               "NotePassImages(state);"}),
              "a draw's barriers come before the choice of its pass");
    }
    for (const char* dispatch : {"void Rasterizer::DispatchRecord(", "void Rasterizer::DispatchIndirectRecord("}) {
        Check(InOrder(Body(rasterizer, dispatch), {"scheduler.EndRendering(DcpStats::PassEnd::Compute);", "runtime.FlushBarriers();", "dispatch"}),
              "a compute shader ends the pass itself, not through its barriers");
    }
    const std::string sampled = Body(rasterizer, "PassMerge::ImageUse Rasterizer::SampledUse(");
    Check(InOrder(sampled, {"is_depth && instance.MergesPasses()", "!(image.binding.is_target && depth_target_writes)",
                            "return PassMerge::SharedReadDepth();", "vk::ImageLayout::eShaderReadOnlyOptimal", "vk::AccessFlagBits2::eShaderRead"}),
          "sampled images keep the layouts and stages of the desktop");

    const std::string scheduler = Source("gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp");
    Check(InOrder(Body(scheduler, "void Scheduler::BeginRendering("), {"if (IsRenderingWith(new_state)) {", "EndRendering(DcpStats::PassEnd::Targets);",
                                                                       "++pass_serial;", "open_state = PassMerge::WithoutClears(new_state);"}),
          "a new pass has a new number and remembers its state without the clears");
    Check(InOrder(Body(Source("gpu/shadps4/video_core/renderer_vulkan/vk_runtime.cpp"), "void Runtime::FlushBarriers("),
                  {"scheduler.EndRendering(PassMerge::BarrierCause(", "scheduler.Record("}),
          "every barrier is still recorded, outside a pass");

    const std::string cache = Source("gpu/shadps4/video_core/texture_cache/texture_cache.cpp");
    Check(InOrder(cache, {"if (instance.IsIntegrated()) {", "critical_gc_memory = budget / 100 * 95;", "free_block_memory = instance.GetFreeBlockMemory();",
                          "in_use() < trigger_gc_memory && total_used_memory < critical_gc_memory",
                          "in_use() >= pressure_gc_memory || total_used_memory >= critical_gc_memory",
                          "allow_aggressive && total_used_memory >= critical_gc_memory"}),
          "room in the allocator's blocks counts for eviction, the held memory still for the critical limit");

    const std::string pipe = Source("gpu/shadps4/video_core/renderer_vulkan/vk_draw_pipe.h");
    Check(InOrder(pipe, {"sleeps_in_drain ? DcpCpuTicks() - start < drain_spin_ticks : spins < 4096", "drain_gate.Sleep(consumed, head);",
                         "std::this_thread::yield();"}) &&
              InOrder(pipe, {"void Consume(u64 at) {", "drain_gate.Consume(consumed, at);", "consumed.store(at, std::memory_order_release);"}) &&
              Has(rasterizer, "DcpSwitch::OnAndroid(\"SOS_DRAIN_SLEEP\", \"debug.sos.drain_sleep\")"),
          "the wait for the draw recording thread sleeps on Android and spins elsewhere");

    const std::string time = Source("gpu/shadps4/video_core/renderer_vulkan/vk_gpu_frame_time.cpp");
    Check(InOrder(time, {"semaphore.IsFree(pending_tick)", "Collect();", "vk::QueryResultFlagBits::e64"}) &&
              !Has(time, "QueryResultFlagBits::eWait") && !Has(time, ".Wait(") && !Has(time, "waitIdle"),
          "GPU times are read once the frame is done, nothing waits for them");

    const std::string smaa = Source("gpu/shadps4/video_core/renderer_vulkan/host_passes/smaa_pass.cpp");
    Check(InOrder(smaa, {"DcpSwitch::OnAndroid(\"SOS_SMAA_COMPACT\", \"debug.sos.smaa_compact\")", "SmaaOutputFormat(input_format, compact_output)",
                         "DeferDestroy(scheduler, std::move(pipelines[2]))", "CreateBlendPipeline(format);", "CreateTarget(output, output_format, size,"}),
          "the output, its pipeline and its format change together, the old ones once the GPU is done");
    Check(Has(smaa, ".loadOp = pass == 0 ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eDontCare,"),
          "the edges are cleared, the passes that write every pixel load nothing");

    const std::string warmup = Source("gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_serialization.cpp");
    Check(InOrder(Body(warmup, "void PipelineCache::StopWarmUp() {"), {"std::scoped_lock lock{idle_pump_mutex};", "idle_pump = false;", "stopping"}) &&
              InOrder(Body(warmup, "bool PipelineCache::PumpIdle() {"), {"std::scoped_lock lock{idle_pump_mutex};", "if (!idle_pump) {", "return false;",
                                                                         "PumpWarmUp();", "background->finished"}),
          "the warm-up is not pumped once it is stopped or finished");
    const std::string liverpool = Source("gpu/shadps4/video_core/amdgpu/liverpool.cpp");
    Check(InOrder(liverpool, {"while (started && rasterizer && !woken() && !stoken.stop_requested()) {", "lk.unlock();", "rasterizer->PumpIdle();",
                              "lk.lock();", "submit_cv.wait_for(lk, std::chrono::milliseconds(10), woken);", "Common::CondvarWait(submit_cv, lk, stoken, woken);"}),
          "the GPU thread pumps the warm-up only while the game submits nothing, without the queue's lock");
    const std::size_t counted = liverpool.find("DcpStats::submissions.fetch_add(1");
    Check(counted != std::string::npos && !Has(liverpool.substr(counted > 120 ? counted - 120 : 0, 120), "DcpStats::enabled"),
          "submissions are counted without the frame statistics");
}

} // namespace

int main() {
    TestJoining();
    TestClears();
    TestDepthUse();
    TestCauses();
    TestSwitch();
    TestDrainGate();
    TestGpuTime();
    TestCollector();
    TestSmaaOutput();
    TestUse();
    std::printf("pass merge tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
