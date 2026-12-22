// SPDX-License-Identifier: GPL-2.0-or-later
// dcp: capability-driven renderer routes, kept free of Vulkan headers so they can be tested headless
// (tests/gpu_compat_tests.cpp).
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <compare>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace Vulkan::GpuCompat {

struct Capabilities {
    std::uint32_t vendor_id{};
    bool nvidia_proprietary{};
    bool amd_explicit_vertex_parameter{};
    bool fragment_shader_barycentric{};
    bool mixed_depth_samples{};
    bool provoking_vertex{};
};

enum class Interpolation { AmdExplicit, NativeBarycentric, Fallback };

struct InterpolationRoute {
    Interpolation interpolation{};
    bool manual_interpolation{};
    bool integer_fix{};
};

/// AMD explicit vertex parameter first (Steam Deck / RADV, AMD Windows), then native barycentrics,
/// else the driver's own interpolation. NVIDIA proprietary with barycentrics interpolates manually.
constexpr InterpolationRoute ChooseInterpolation(const Capabilities& caps) {
    InterpolationRoute route{};
    if (caps.amd_explicit_vertex_parameter) {
        route.interpolation = Interpolation::AmdExplicit;
    } else if (caps.fragment_shader_barycentric) {
        route.interpolation = Interpolation::NativeBarycentric;
    } else {
        route.interpolation = Interpolation::Fallback;
    }
    route.manual_interpolation =
        route.interpolation == Interpolation::NativeBarycentric && caps.nvidia_proprietary;
    // Only GCN-style interpolation (AMD) and the manual FMA path reproduce equal vertex values
    // exactly; Vulkan leaves driver interpolation precision implementation-defined.
    route.integer_fix =
        route.interpolation != Interpolation::AmdExplicit && !route.manual_interpolation;
    return route;
}

/// VkAttachmentSampleCountInfoAMD is only chained when some attachment really differs from the
/// rasterization sample count (0 counts as 1x). Uniform pipelines must not carry it: Steam's
/// Fossilize layer on SteamOS (RADV) rejects the struct.
constexpr bool NeedsMixedSamplesInfo(bool supported, std::uint32_t rasterization_samples,
                                     const std::uint32_t* color_samples,
                                     std::uint32_t color_attachment_count, bool has_depth_stencil,
                                     std::uint32_t depth_samples) {
    if (!supported) {
        return false;
    }
    const std::uint32_t raster = rasterization_samples ? rasterization_samples : 1u;
    for (std::uint32_t i = 0; i < color_attachment_count; ++i) {
        const std::uint32_t samples = color_samples[i] ? color_samples[i] : 1u;
        if (samples != raster) {
            return true;
        }
    }
    if (has_depth_stencil) {
        const std::uint32_t depth = depth_samples ? depth_samples : 1u;
        if (depth != raster) {
            return true;
        }
    }
    return false;
}

constexpr std::uint64_t ClampStorageBufferRange(std::uint64_t requested, std::uint64_t buffer_size,
                                                std::uint64_t offset_aligned,
                                                std::uint64_t max_storage_buffer_range) noexcept {
    if (buffer_size <= offset_aligned || requested == 0) {
        return 0;
    }
    const std::uint64_t avail = buffer_size - offset_aligned;
    const std::uint64_t limit = max_storage_buffer_range >= 4 ? max_storage_buffer_range : 4;
    const std::uint64_t capped = avail < limit ? avail : limit;
    return requested < capped ? requested : capped;
}

constexpr std::uint32_t ResolveIndirectDrawCount(std::uint32_t raw_count,
                                                 std::uint32_t max_count) noexcept {
    return raw_count < max_count ? raw_count : max_count;
}

enum class TargetSampleAction {
    NormalSample,
    StorageGeneral,
    FeedbackLoopLayout,
    SnapshotCopy,
};

// Without VK_EXT_attachment_feedback_loop_layout, sampling an active color attachment in GENERAL
// layout is undefined behavior (and breaks TBDR tile memory coherency). Sample a pre-draw copy.
constexpr TargetSampleAction ChooseTargetSampleAction(bool feedback_loop, bool is_target,
                                                      bool is_storage, bool force_general,
                                                      bool is_depth) {
    if (is_storage) {
        return TargetSampleAction::StorageGeneral;
    }
    if (is_depth) {
        return TargetSampleAction::NormalSample;
    }
    if (is_target && !force_general) {
        return feedback_loop ? TargetSampleAction::FeedbackLoopLayout
                             : TargetSampleAction::SnapshotCopy;
    }
    if (force_general) {
        return TargetSampleAction::StorageGeneral;
    }
    return TargetSampleAction::NormalSample;
}

constexpr bool UsesFeedbackLoopAttachment(bool feedback_loop, bool is_bound,
                                          bool sampled_snapshot) {
    return feedback_loop ? is_bound : (is_bound && !sampled_snapshot);
}

constexpr bool NeedsProvokingVertexPassBreak(bool provoking_supported, bool per_pipeline_supported,
                                             bool active_rendering, bool current_last,
                                             bool next_last) {
    return provoking_supported && !per_pipeline_supported && active_rendering &&
           current_last != next_last;
}

constexpr const char* InterpolationName(Interpolation interpolation) {
    switch (interpolation) {
    case Interpolation::AmdExplicit:
        return "amd_explicit";
    case Interpolation::NativeBarycentric:
        return "native_barycentric";
    case Interpolation::Fallback:
        return "fallback";
    }
    return "unknown";
}

inline std::string Summary(const Capabilities& caps) {
    const InterpolationRoute route = ChooseInterpolation(caps);
    char line[256];
    std::snprintf(line, sizeof(line),
                  "GPU: compatibility vendor=%#06x interpolation=%s manual_interpolation=%s "
                  "integer_fix=%s mixed_samples=%s provoking_vertex=%s",
                  static_cast<unsigned>(caps.vendor_id), InterpolationName(route.interpolation),
                  route.manual_interpolation ? "on" : "off", route.integer_fix ? "on" : "off",
                  caps.mixed_depth_samples ? "yes" : "no", caps.provoking_vertex ? "yes" : "no");
    return line;
}

/// VK_KHR_pipeline_binary is used only with VK_KHR_maintenance5 and both features reported.
constexpr bool PipelineBinariesUsable(bool maintenance5_extension, bool maintenance5_feature,
                                      bool pipeline_binaries_feature) {
    return maintenance5_extension && maintenance5_feature && pipeline_binaries_feature;
}

constexpr bool IsIntelGen9Device(std::uint32_t device) {
    switch (device) {
    case 0x1902: case 0x1906: case 0x190b: case 0x1912: case 0x1916: case 0x191b:
    case 0x191d: case 0x191e: case 0x1926: case 0x1927: case 0x1932: case 0x193b:
    case 0x5912: case 0x5916: case 0x591b: case 0x591e: case 0x5921: case 0x5923:
    case 0x5926: case 0x5927: case 0x593b:
    case 0x3e91: case 0x3e92: case 0x3e93: case 0x3e96: case 0x3e98: case 0x3e9b:
    case 0x3ea0: case 0x3ea5: case 0x3ea6: case 0x3ea7: case 0x3ea8:
    case 0x3184: case 0x3185: case 0x3195:
    case 0x9b21: case 0x9b41: case 0x9ba0: case 0x9ba2: case 0x9ba4: case 0x9ba5:
    case 0x9ba8: case 0x9baa: case 0x9bab: case 0x9bac: case 0x9bc0: case 0x9bc2:
    case 0x9bc4: case 0x9bc5: case 0x9bc6: case 0x9bc8: case 0x9bca: case 0x9bcb:
    case 0x9bcc: case 0x9be6: case 0x9bf6:
        return true;
    default:
        return false;
    }
}

constexpr bool IsIntelGen9WindowsDriver(std::uint32_t driver_version) {
    return (driver_version >> 14) == 101u;
}

constexpr bool NeedsClassicRenderPass(std::uint32_t vendor, std::uint32_t device,
                                      bool intel_windows, std::uint32_t driver_version) {
    return vendor == 0x8086 && intel_windows && IsIntelGen9Device(device) &&
           IsIntelGen9WindowsDriver(driver_version);
}

/// SOS_EMULATE_GPU=intel-gen9 gives any device the extensions and format features the legacy Intel
/// Windows driver (101.2115 on HD 530, 101.2135 on UHD 630) reports, and its Classic Render Pass.
constexpr bool EmulatesIntelGen9(const char* value) {
    return value && std::string_view{value} == "intel-gen9";
}

inline constexpr std::array<std::string_view, 17> IntelGen9DeviceExtensions{
    "VK_KHR_swapchain",
    "VK_KHR_push_descriptor",
    "VK_EXT_vertex_attribute_divisor",
    "VK_EXT_robustness2",
    "VK_EXT_custom_border_color",
    "VK_EXT_depth_clip_control",
    "VK_EXT_depth_clip_enable",
    "VK_EXT_vertex_input_dynamic_state",
    "VK_EXT_primitive_topology_list_restart",
    "VK_EXT_provoking_vertex",
    "VK_EXT_shader_stencil_export",
    "VK_EXT_shader_atomic_float",
    "VK_EXT_shader_atomic_float2",
    "VK_KHR_workgroup_memory_explicit_layout",
    "VK_EXT_image_2d_view_of_3d",
    "VK_EXT_memory_budget",
    "VK_KHR_shader_clock",
};

constexpr bool IntelGen9HasExtension(std::string_view name) {
    return std::find(IntelGen9DeviceExtensions.begin(), IntelGen9DeviceExtensions.end(), name) !=
           IntelGen9DeviceExtensions.end();
}

/// VkFormatFeatureFlagBits2 values.
namespace FormatFeature {
constexpr std::uint64_t SampledImage = 0x1;
constexpr std::uint64_t StorageImage = 0x2;
constexpr std::uint64_t VertexBuffer = 0x40;
constexpr std::uint64_t ColorAttachment = 0x80;
constexpr std::uint64_t DepthStencilAttachment = 0x200;
constexpr std::uint64_t TransferSrc = 0x4000;
constexpr std::uint64_t TransferDst = 0x8000;
constexpr std::uint64_t StorageReadWithoutFormat = 0x80000000;
constexpr std::uint64_t StorageWriteWithoutFormat = 0x100000000;
} // namespace FormatFeature

/// The features both Intel logs report missing, by VkFormat value.
constexpr std::uint64_t IntelGen9MissingFeatures(std::uint32_t format) {
    using namespace FormatFeature;
    constexpr std::uint64_t storage =
        StorageImage | StorageReadWithoutFormat | StorageWriteWithoutFormat;
    constexpr std::uint64_t render = SampledImage | ColorAttachment | TransferSrc | TransferDst;
    switch (format) {
    case 15:  // R8Srgb
    case 22:  // R8G8Srgb
        return render;
    case 122: // B10G11R11UfloatPack32
        return VertexBuffer;
    case 65:  // A2B10G10R10SnormPack32
    case 69:  // A2B10G10R10SintPack32
        return render | storage;
    case 3:   // B4G4R4A4UnormPack16
    case 4:   // R5G6B5UnormPack16
    case 6:   // R5G5B5A1UnormPack16
    case 8:   // A1R5G5B5UnormPack16
        return storage;
    case 128: // D16UnormS8Uint
        return DepthStencilAttachment;
    default:
        return 0;
    }
}

constexpr std::uint32_t MaxClassicColorAttachments = 8;
constexpr std::uint32_t ColorAttachmentOptimal = 2;
constexpr std::uint32_t DepthStencilAttachmentOptimal = 3;

enum class LoadOp : std::uint32_t { Load = 0, Clear = 1, DontCare = 2 };
enum class StoreOp : std::uint32_t { Store = 0, DontCare = 1 };

struct ClassicAttachment {
    std::uint32_t format{};
    std::uint32_t samples{1};
    std::uint32_t layout{};
    LoadOp load{LoadOp::DontCare};
    StoreOp store{StoreOp::DontCare};
    std::uint32_t stencil_layout{};
    LoadOp stencil_load{LoadOp::DontCare};
    StoreOp stencil_store{StoreOp::DontCare};
    bool depth_aspect{};
    bool stencil_aspect{};

    [[nodiscard]] constexpr bool Used() const {
        return format != 0;
    }

    auto operator<=>(const ClassicAttachment&) const = default;
};

constexpr void PreserveCombinedDepthStencil(ClassicAttachment& attachment) {
    // A classic subpass's depth/stencil reference cannot mask out either aspect.
    if (!attachment.depth_aspect) {
        attachment.load = LoadOp::Load;
        attachment.store = StoreOp::Store;
    }
    if (!attachment.stencil_aspect) {
        attachment.stencil_load = LoadOp::Load;
        attachment.stencil_store = StoreOp::Store;
    }
}

struct ClassicPass {
    std::array<ClassicAttachment, MaxClassicColorAttachments> colors{};
    ClassicAttachment depth_stencil{};
    std::uint32_t color_count{};
    bool compatible_only{};

    [[nodiscard]] constexpr bool SeparateStencilLayout() const {
        return depth_aspect() && stencil_aspect() &&
               depth_stencil.stencil_layout != depth_stencil.layout;
    }

    [[nodiscard]] constexpr bool depth_aspect() const {
        return depth_stencil.depth_aspect;
    }

    [[nodiscard]] constexpr bool stencil_aspect() const {
        return depth_stencil.stencil_aspect;
    }

    auto operator<=>(const ClassicPass&) const = default;
};

constexpr std::uint32_t UnusedClassicAttachment = ~std::uint32_t{};

struct ClassicAttachmentIndices {
    std::array<std::uint32_t, MaxClassicColorAttachments> colors{};
    std::uint32_t depth_stencil{UnusedClassicAttachment};
    std::uint32_t count{};
};

constexpr ClassicAttachmentIndices MapClassicAttachments(const ClassicPass& pass) {
    ClassicAttachmentIndices indices;
    indices.colors.fill(UnusedClassicAttachment);
    for (std::uint32_t i = 0; i < std::min(pass.color_count, MaxClassicColorAttachments); ++i) {
        if (pass.colors[i].Used()) {
            indices.colors[i] = indices.count++;
        }
    }
    if (pass.depth_stencil.Used()) {
        indices.depth_stencil = indices.count++;
    }
    return indices;
}

/// Every used slot names a real format and sample count. Unused color slots are legal and become
/// VK_ATTACHMENT_UNUSED, so a pass with fewer bound targets than the shader's MRT mask still works.
constexpr bool ClassicPassComplete(const ClassicPass& pass) {
    if (pass.color_count > MaxClassicColorAttachments) {
        return false;
    }
    for (std::uint32_t i = 0; i < pass.color_count; ++i) {
        if (pass.colors[i].Used() && (!pass.colors[i].samples || !pass.colors[i].format)) {
            return false;
        }
    }
    if ((pass.depth_aspect() || pass.stencil_aspect()) &&
        (!pass.depth_stencil.format || !pass.depth_stencil.samples)) {
        return false;
    }
    return true;
}

/// The pass that only fixes formats and sample counts. Pipeline compatibility ignores layouts and
/// load/store operations.
constexpr ClassicPass ClassicPassCompatibleOnly(const ClassicPass& desc) {
    ClassicPass out{};
    out.compatible_only = true;
    out.color_count = desc.color_count < MaxClassicColorAttachments ? desc.color_count
                                                                    : MaxClassicColorAttachments;
    for (std::uint32_t i = 0; i < out.color_count; ++i) {
        if (!desc.colors[i].Used()) {
            continue;
        }
        out.colors[i] = {.format = desc.colors[i].format,
                         .samples = desc.colors[i].samples,
                         .layout = ColorAttachmentOptimal,
                         .load = LoadOp::DontCare,
                         .store = StoreOp::DontCare};
    }
    if (desc.depth_aspect() || desc.stencil_aspect()) {
        out.depth_stencil = {.format = desc.depth_stencil.format,
                             .samples = desc.depth_stencil.samples,
                             .layout = DepthStencilAttachmentOptimal,
                             .load = LoadOp::DontCare,
                             .store = StoreOp::DontCare,
                             .stencil_layout = DepthStencilAttachmentOptimal,
                             .stencil_load = LoadOp::DontCare,
                             .stencil_store = StoreOp::DontCare,
                             .depth_aspect = desc.depth_aspect(),
                             .stencil_aspect = desc.stencil_aspect()};
    }
    return out;
}

/// Vulkan render pass compatibility: matching formats and sample counts per attachment reference,
/// unused slots matching unused slots.
constexpr bool ClassicPassCompatible(const ClassicPass& a, const ClassicPass& b) {
    const std::uint32_t count = std::min(
        a.color_count > b.color_count ? a.color_count : b.color_count, MaxClassicColorAttachments);
    for (std::uint32_t i = 0; i < count; ++i) {
        const ClassicAttachment none{};
        const ClassicAttachment& x = i < a.color_count ? a.colors[i] : none;
        const ClassicAttachment& y = i < b.color_count ? b.colors[i] : none;
        if (x.Used() != y.Used() || (x.Used() && (x.format != y.format || x.samples != y.samples))) {
            return false;
        }
    }
    const ClassicAttachment& x = a.depth_stencil;
    const ClassicAttachment& y = b.depth_stencil;
    return x.Used() == y.Used() && (!x.Used() || (x.format == y.format && x.samples == y.samples));
}

/// The buffer cache binds its arenas with sparse residency: the device needs sparseBinding and
/// sparseResidencyBuffer, and the queue it submits on needs VK_QUEUE_SPARSE_BINDING_BIT.
constexpr bool SparseBuffersSupported(bool sparse_binding, bool sparse_residency_buffer,
                                      bool queue_sparse_binding) {
    return sparse_binding && sparse_residency_buffer && queue_sparse_binding;
}

/// What is missing for sparse buffers, "" when nothing is.
inline std::string MissingSparseRequirements(bool sparse_binding, bool sparse_residency_buffer,
                                             bool queue_sparse_binding) {
    std::string missing;
    const auto add = [&](const char* what) {
        if (!missing.empty()) {
            missing += ", ";
        }
        missing += what;
    };
    if (!sparse_binding) {
        add("feature sparseBinding");
    }
    if (!sparse_residency_buffer) {
        add("feature sparseResidencyBuffer");
    }
    if (!queue_sparse_binding) {
        add("VK_QUEUE_SPARSE_BINDING_BIT on the graphics queue");
    }
    return missing;
}

/// A heap's label in memory diagnostics. On a UMA device (Steam Deck) the device-local heap is a
/// carve-out of system RAM and often host-visible; "system" is a heap without DEVICE_LOCAL.
constexpr const char* HeapKindName(bool device_local, bool has_host_visible_type) {
    if (!device_local) {
        return "system";
    }
    return has_host_visible_type ? "device-local, host-visible" : "device-local";
}

/// Remembers which heaps are over their budget. Note() is true once per heap, the first time it
/// crosses its budget: a heap hovering at the budget does not flood the log. A heap counts as back
/// within budget only below 90% of it.
class HeapBudgetTracker {
public:
    static constexpr std::uint32_t MaxHeaps = 16; // VK_MAX_MEMORY_HEAPS

    bool Note(std::uint32_t heap, std::uint64_t used, std::uint64_t budget) noexcept {
        if (heap >= MaxHeaps || budget == 0) {
            return false;
        }
        const bool was_over = over[heap].load(std::memory_order_relaxed);
        const bool now_over = was_over ? used > budget - budget / 10 : used > budget;
        if (now_over == was_over) {
            return false;
        }
        over[heap].store(now_over, std::memory_order_relaxed);
        return now_over && !reported[heap].exchange(true, std::memory_order_relaxed);
    }

    [[nodiscard]] bool IsOver(std::uint32_t heap) const noexcept {
        return heap < MaxHeaps && over[heap].load(std::memory_order_relaxed);
    }

private:
    std::atomic<bool> over[MaxHeaps]{};
    std::atomic<bool> reported[MaxHeaps]{};
};

} // namespace Vulkan::GpuCompat
