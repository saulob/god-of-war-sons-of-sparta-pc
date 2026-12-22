// SPDX-License-Identifier: GPL-2.0-or-later
// dcp: how the image collector reads memory use on an integrated GPU, and how old an image must be to go.
#pragma once

#include <algorithm>
#include <array>

#include "common/types.h"

namespace VideoCore {

/// The allocator keeps the blocks freed images were in, so `held` does not fall when they go. New
/// images take that room first.
constexpr u64 MemoryInUse(u64 held, u64 free_in_blocks) noexcept {
    return held - std::min(held, free_in_blocks);
}

/// Frames without use after which an image is evicted. `returned`: images evicted while there was
/// room were needed again lately.
constexpr u64 EvictionAge(bool aggressive, bool pressured, bool returned) noexcept {
    return aggressive ? 16 : pressured ? 80 : returned ? 640 : 160;
}

/// The images evicted last, by a hash of what they were.
class EvictedImages {
public:
    static constexpr u64 Key(u64 address, u64 size, u32 format) noexcept {
        u64 key = address ^ (size * 0x9E3779B97F4A7C15ull) ^ (u64(format) << 40);
        key = (key ^ (key >> 33)) * 0xFF51AFD7ED558CCDull;
        key = (key ^ (key >> 33)) * 0xC4CEB9FE1A85EC53ull;
        return (key ^ (key >> 33)) | 1;
    }

    void Add(u64 key) noexcept {
        keys[(key >> 32) % keys.size()] = key;
    }

    /// Whether an image that is created now was evicted before; true once per eviction.
    bool Take(u64 key) noexcept {
        u64& slot = keys[(key >> 32) % keys.size()];
        return slot == key && (slot = 0, true);
    }

private:
    std::array<u64, 1024> keys{};
};

} // namespace VideoCore
