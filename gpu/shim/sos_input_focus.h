// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <atomic>
#include <cstdint>

namespace SosInputFocus {

// The low bit is the focus; the rest counts changes, so a reader sees a loss that came back between two reads.
inline void Set(std::atomic<std::uint32_t>& state, bool focused) {
    const std::uint32_t previous = state.load(std::memory_order_relaxed);
    if ((previous & 1u) != static_cast<std::uint32_t>(focused))
        state.store(((previous & ~1u) + 2u) | static_cast<std::uint32_t>(focused), std::memory_order_release);
}

} // namespace SosInputFocus
