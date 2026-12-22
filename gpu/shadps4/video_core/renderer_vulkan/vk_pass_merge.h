// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <span>

#include "dcp_toggles.h"
#include "video_core/renderer_vulkan/vk_render_state.h"

/// Keeps consecutive draws in one render pass: a tiled GPU stores and loads every attachment each
/// time a pass ends.
namespace Vulkan::PassMerge {

struct ImageUse {
    vk::ImageLayout layout{};
    vk::PipelineStageFlags2 stages{};
    vk::AccessFlags2 access{};

    bool operator==(const ImageUse&) const = default;
};

/// A depth target the draw can test, write and use the stencil of, whatever it enables.
constexpr ImageUse WritableDepth(bool has_stencil) {
    return {has_stencil ? vk::ImageLayout::eDepthStencilAttachmentOptimal
                        : vk::ImageLayout::eDepthAttachmentOptimal,
            vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                vk::PipelineStageFlagBits2::eLateFragmentTests,
            vk::AccessFlagBits2::eDepthStencilAttachmentWrite |
                vk::AccessFlagBits2::eDepthStencilAttachmentRead};
}

/// A depth target that is sampled and tested, and written by neither.
constexpr ImageUse SharedReadDepth() {
    return {vk::ImageLayout::eDepthStencilReadOnlyOptimal,
            vk::PipelineStageFlagBits2::eAllCommands,
            vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eDepthStencilAttachmentRead};
}

/// How a draw attaches a depth image that is `current`ly in some use. A draw that writes nothing
/// leaves an image that was sampled where it is.
constexpr ImageUse DepthTargetUse(bool has_stencil, bool writes, bool sampled,
                                  const ImageUse& current) {
    const bool shared = !writes && (sampled || current == SharedReadDepth());
    return shared ? SharedReadDepth() : WritableDepth(has_stencil);
}

/// The state later draws of the pass have: its clears are done.
inline RenderState WithoutClears(RenderState state) {
    for (auto& color : state.color_attachments) {
        color.is_clear = 0;
        color.clear_value = {};
    }
    auto& depth = state.depth_stencil_attachment;
    depth.depth_clear = false;
    depth.stencil_clear = false;
    depth.clear_value = {};
    return state;
}

/// Why barriers on these images, none for buffers only, end the open pass.
inline DcpStats::PassEnd BarrierCause(std::span<const vk::ImageMemoryBarrier2> images) {
    using DcpStats::PassEnd;
    const auto attached = [](vk::AccessFlags2 access) {
        return bool(access & (vk::AccessFlagBits2::eColorAttachmentWrite |
                              vk::AccessFlagBits2::eDepthStencilAttachmentWrite));
    };
    const auto depth = [](vk::AccessFlags2 access) {
        return bool(access & (vk::AccessFlagBits2::eDepthStencilAttachmentWrite |
                              vk::AccessFlagBits2::eDepthStencilAttachmentRead));
    };
    if (images.empty()) {
        return PassEnd::Memory;
    }
    auto cause = PassEnd::Barrier;
    for (const auto& image : images) {
        if (depth(image.srcAccessMask) && depth(image.dstAccessMask)) {
            cause = std::min(cause, PassEnd::DepthUse);
        } else if (attached(image.srcAccessMask) && !attached(image.dstAccessMask)) {
            cause = std::min(cause, PassEnd::Sampled);
        } else if (attached(image.dstAccessMask) ||
                   image.dstAccessMask & vk::AccessFlagBits2::eShaderStorageWrite) {
            cause = std::min(cause, PassEnd::Written);
        }
    }
    return cause;
}

/// Whether two passes draw into the same views.
inline bool SameTargets(const RenderState& a, const RenderState& b) {
    if (a.num_color_attachments != b.num_color_attachments ||
        a.depth_stencil_attachment.image_view != b.depth_stencil_attachment.image_view) {
        return false;
    }
    for (u32 slot = 0; slot < a.num_color_attachments; ++slot) {
        if (a.color_attachments[slot].image_view != b.color_attachments[slot].image_view) {
            return false;
        }
    }
    return true;
}

inline constexpr u32 DepthSlot = 8;

/// Whether a draw with the state `next` can record into the pass that is `open`, as left by
/// WithoutClears. An attachment the draw does not have stays attached only where
/// `untouched(slot)` says that the draw does not use its image in another way.
template <typename Untouched>
bool CanJoin(const RenderState& open, const RenderState& next, Untouched&& untouched) {
    if (next.width != open.width || next.height != open.height ||
        next.num_layers != open.num_layers ||
        next.num_color_attachments > open.num_color_attachments) {
        return false;
    }
    bool shares_target = false;
    const auto serves = [&](const RenderAttachment& have, const RenderAttachment& want, u32 slot) {
        if (want.image_view) {
            shares_target = true;
            return std::memcmp(&have, &want, sizeof(have)) == 0;
        }
        return !have.image_view ||
               (have.samples == vk::SampleCountFlagBits::e1 && untouched(slot));
    };
    for (u32 slot = 0; slot < open.num_color_attachments; ++slot) {
        if (!serves(open.color_attachments[slot], next.color_attachments[slot], slot)) {
            return false;
        }
    }
    return serves(open.depth_stencil_attachment, next.depth_stencil_attachment, DepthSlot) &&
           shares_target;
}

} // namespace Vulkan::PassMerge
