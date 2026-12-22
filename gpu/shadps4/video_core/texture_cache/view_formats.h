// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <utility>

#include "video_core/renderer_vulkan/vk_common.h"

namespace VideoCore {

/// The format of the same texels with the other transfer function, eUndefined when there is none.
constexpr vk::Format TransferSibling(vk::Format format) {
    constexpr std::array pairs{
        std::pair{vk::Format::eR8Unorm, vk::Format::eR8Srgb},
        std::pair{vk::Format::eR8G8Unorm, vk::Format::eR8G8Srgb},
        std::pair{vk::Format::eR8G8B8A8Unorm, vk::Format::eR8G8B8A8Srgb},
        std::pair{vk::Format::eB8G8R8A8Unorm, vk::Format::eB8G8R8A8Srgb},
        std::pair{vk::Format::eA8B8G8R8UnormPack32, vk::Format::eA8B8G8R8SrgbPack32},
        std::pair{vk::Format::eBc1RgbUnormBlock, vk::Format::eBc1RgbSrgbBlock},
        std::pair{vk::Format::eBc1RgbaUnormBlock, vk::Format::eBc1RgbaSrgbBlock},
        std::pair{vk::Format::eBc2UnormBlock, vk::Format::eBc2SrgbBlock},
        std::pair{vk::Format::eBc3UnormBlock, vk::Format::eBc3SrgbBlock},
        std::pair{vk::Format::eBc7UnormBlock, vk::Format::eBc7SrgbBlock},
    };
    for (const auto& [linear, srgb] : pairs) {
        if (format == linear) {
            return srgb;
        }
        if (format == srgb) {
            return linear;
        }
    }
    return vk::Format::eUndefined;
}

/// The format that reads the same texels with red and blue exchanged, eUndefined when there is none.
constexpr vk::Format RedBlueSwapped(vk::Format format) {
    switch (format) {
    case vk::Format::eB8G8R8A8Unorm:
        return vk::Format::eR8G8B8A8Unorm;
    case vk::Format::eB8G8R8A8Srgb:
        return vk::Format::eR8G8B8A8Srgb;
    case vk::Format::eA2R10G10B10UnormPack32:
        return vk::Format::eA2B10G10R10UnormPack32;
    default:
        return vk::Format::eUndefined;
    }
}

/// The formats an image is created to be viewed with. Mobile drivers store an image whose view
/// formats are not declared without tiling and compression.
class ViewFormats {
public:
    static constexpr std::size_t Capacity = 8;

    ViewFormats() = default;
    ViewFormats(vk::Format format, vk::Format sibling) {
        Add(format, sibling);
    }

    /// Any compatible format: nothing was declared, or more formats than the list holds were.
    bool Any() const {
        return count == 0;
    }

    bool Allows(vk::Format format) const {
        return Any() || Holds(format);
    }

    void Add(vk::Format format, vk::Format sibling) {
        for (const vk::Format added : {format, sibling}) {
            if (overflowed || added == vk::Format::eUndefined || Holds(added)) {
                continue;
            }
            if (count == Capacity) {
                overflowed = true;
                count = 0;
                return;
            }
            formats[count++] = added;
        }
    }

    std::span<const vk::Format> List() const {
        return {formats.data(), count};
    }

private:
    bool Holds(vk::Format format) const {
        const auto list = List();
        return std::ranges::find(list, format) != list.end();
    }

    std::array<vk::Format, Capacity> formats{};
    std::size_t count = 0;
    bool overflowed = false;
};

/// `override_value` is SOS_IMAGE_LAYOUT or, on Android, the debug.sos.image_layout property.
constexpr bool DeclareViewFormats(bool list_supported, bool platform_default,
                                  const char* override_value) {
    if (!list_supported) {
        return false;
    }
    if (override_value && (override_value[0] == '0' || override_value[0] == '1') &&
        override_value[1] == '\0') {
        return override_value[0] == '1';
    }
    return platform_default;
}

} // namespace VideoCore
