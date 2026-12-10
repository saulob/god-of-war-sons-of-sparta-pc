// SPDX-License-Identifier: GPL-2.0-or-later
// The host's capture plan, free of Vulkan: the size of the captured picture and the readback slots. The picture is sized from
// the game's own image through the stream profile, so the window, the swapchain and the display never take part. Pure.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace DcpStreamCapture {

struct Extent {
    uint32_t width = 0;
    uint32_t height = 0;
    bool operator==(const Extent&) const = default;
};

inline constexpr uint32_t kMinSide = 64;
inline constexpr Extent kMaxExtent{3840, 2160};

// What the rate control asked for, with even sides: the encoders take no odd size.
inline Extent CaptureExtent(uint32_t width, uint32_t height) {
    return {std::clamp<uint32_t>(width & ~1u, kMinSide, kMaxExtent.width), std::clamp<uint32_t>(height & ~1u, kMinSide, kMaxExtent.height)};
}

// Readback slots. A slot is busy from the start of its recording until its pixels were handed to the encoder; every finished
// slot is handed over, oldest first, so a late GPU never turns two captures into one.
template <size_t N>
class SlotRing {
public:
    static constexpr size_t kNone = N;

    size_t Acquire() const {
        for (size_t i = 0; i < N; ++i) {
            if (!slots_[i].busy) return i;
        }
        return kNone;
    }

    void Begin(size_t index) { slots_[index] = {true, 0}; }
    void Submitted(size_t index, uint64_t tick) { slots_[index].tick = tick; }
    void Abandon(size_t index) { slots_[index] = {}; }

    uint64_t NewestTick() const {
        uint64_t newest = 0;
        for (const Slot& slot : slots_) {
            if (slot.busy) newest = std::max(newest, slot.tick);
        }
        return newest;
    }

    // `finished(tick)` tells whether the GPU is done with a submission; `take(index)` reads the slot. Returns how many were taken.
    template <class Finished, class Take>
    size_t Harvest(Finished&& finished, Take&& take) {
        std::array<size_t, N> ready{};
        size_t count = 0;
        for (size_t i = 0; i < N; ++i) {
            if (slots_[i].busy && slots_[i].tick != 0 && finished(slots_[i].tick)) ready[count++] = i;
        }
        std::sort(ready.begin(), ready.begin() + count, [&](size_t a, size_t b) { return slots_[a].tick < slots_[b].tick; });
        for (size_t k = 0; k < count; ++k) {
            take(ready[k]);
            slots_[ready[k]] = {};
        }
        return count;
    }

    void Reset() { slots_ = {}; }

private:
    struct Slot {
        bool busy = false;
        uint64_t tick = 0;
    };
    std::array<Slot, N> slots_{};
};

} // namespace DcpStreamCapture
