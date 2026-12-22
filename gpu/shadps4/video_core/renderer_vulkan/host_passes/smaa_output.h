// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan::HostPasses {

/// The format of SMAA's result. `compact`: the input's own depth, half the memory traffic of the
/// half float one, which mobile GPUs share with everything else.
constexpr vk::Format SmaaOutputFormat(vk::Format input, bool compact) {
    if (compact) {
        switch (input) {
        case vk::Format::eR8G8B8A8Srgb:
        case vk::Format::eB8G8R8A8Srgb:
            return vk::Format::eR8G8B8A8Srgb;
        case vk::Format::eR8G8B8A8Unorm:
        case vk::Format::eB8G8R8A8Unorm:
            return vk::Format::eR8G8B8A8Unorm;
        case vk::Format::eA2B10G10R10UnormPack32:
        case vk::Format::eA2R10G10B10UnormPack32:
            return vk::Format::eA2B10G10R10UnormPack32;
        default:
            break;
        }
    }
    return vk::Format::eR16G16B16A16Sfloat;
}

} // namespace Vulkan::HostPasses
