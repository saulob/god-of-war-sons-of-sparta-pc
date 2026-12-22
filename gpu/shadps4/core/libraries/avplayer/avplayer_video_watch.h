// SPDX-License-Identifier: GPL-2.0-or-later
// Who owns each guest video buffer, seen from the GPU's image uploads: the "AvPlayer stats" line counts uploads that read
// a buffer the game had moved past (kept from the decoder) and uploads that read one the decoder owned or had refilled.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>

namespace Libraries::AvPlayer::VideoWatch {

enum class State : std::uint32_t {
    Decoder, ///< free or being written: an upload reads a frame the game was not given
    Queued,  ///< decoded, not handed out yet: same
    Shown,   ///< the frame the game took last
    Held,    ///< the game took a newer frame; kept until the GPU has prepared the frames that may still draw this one
};

struct Slot {
    std::atomic<std::uint64_t> begin{0};
    std::atomic<std::uint64_t> end{0};
    std::atomic<State> state{State::Decoder};
};

struct Counters {
    std::atomic<std::uint64_t> uploads{0}, held_uploads{0}, reused_uploads{0};
};

inline std::array<Slot, 32> g_slots{};
inline std::atomic<int> g_registered{0};
inline Counters g_counters{};

inline void Register(std::uint64_t begin, std::uint64_t size) {
    for (Slot& slot : g_slots) {
        std::uint64_t empty = 0;
        if (slot.begin.load(std::memory_order_relaxed) == 0 &&
            slot.begin.compare_exchange_strong(empty, ~std::uint64_t{0}, std::memory_order_acq_rel)) {
            slot.state.store(State::Decoder, std::memory_order_relaxed);
            slot.end.store(begin + size, std::memory_order_relaxed);
            slot.begin.store(begin, std::memory_order_release);
            g_registered.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
}

inline void Unregister(std::uint64_t begin) {
    for (Slot& slot : g_slots) {
        if (slot.begin.load(std::memory_order_acquire) == begin) {
            slot.begin.store(0, std::memory_order_release);
            g_registered.fetch_sub(1, std::memory_order_relaxed);
            return;
        }
    }
}

inline void Set(std::uint64_t begin, State state) {
    for (Slot& slot : g_slots) {
        if (slot.begin.load(std::memory_order_acquire) == begin) {
            slot.state.store(state, std::memory_order_release);
            return;
        }
    }
}

/// The buffer cache, as it copies guest memory for an image upload.
inline void NoteUpload(std::uint64_t address, std::uint64_t size) {
    if (g_registered.load(std::memory_order_relaxed) == 0) {
        return;
    }
    for (Slot& slot : g_slots) {
        const std::uint64_t begin = slot.begin.load(std::memory_order_acquire);
        if (begin == 0 || begin == ~std::uint64_t{0} || address >= slot.end.load(std::memory_order_relaxed) ||
            address + size <= begin) {
            continue;
        }
        g_counters.uploads.fetch_add(1, std::memory_order_relaxed);
        const State state = slot.state.load(std::memory_order_acquire);
        if (state == State::Held) {
            g_counters.held_uploads.fetch_add(1, std::memory_order_relaxed);
        } else if (state != State::Shown) {
            g_counters.reused_uploads.fetch_add(1, std::memory_order_relaxed);
        }
        return;
    }
}

} // namespace Libraries::AvPlayer::VideoWatch
