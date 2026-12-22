// SPDX-License-Identifier: GPL-2.0-or-later
// dcp: the GPU's busy time out of the timestamps around each command buffer of a frame.
#pragma once

#include <algorithm>
#include <cstdint>
#include <span>

namespace DcpGpuTime {

/// Ticks from `begin` to `end` of a counter with `bits` valid bits.
constexpr std::uint64_t Ticks(std::uint64_t begin, std::uint64_t end, std::uint32_t bits) {
    return (end - begin) & (bits >= 64 ? ~0ull : (1ull << bits) - 1);
}

/// `stamps` holds a begin and an end per command buffer, in submission order; an overlap counts once.
constexpr std::uint64_t Busy(std::span<const std::uint64_t> stamps, std::uint32_t bits) {
    std::uint64_t total = 0, reached = 0;
    for (std::size_t i = 0; i + 1 < stamps.size(); i += 2) {
        const std::uint64_t begin = Ticks(stamps[0], stamps[i], bits);
        const std::uint64_t end = Ticks(stamps[0], stamps[i + 1], bits);
        const std::uint64_t from = std::max(begin, reached);
        if (end > from) {
            total += end - from;
            reached = end;
        }
    }
    return total;
}

} // namespace DcpGpuTime
