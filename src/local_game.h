// This PC's own game while it shows a friend's: its frames are paced down at the title, and counted for the log.
// Header only, so the GPU library and the runtime share one state without a link dependency.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>

namespace sos::local_game {

inline std::atomic<bool> paced{false};
inline std::atomic<uint64_t> frames{0};           // frames the game submitted
inline std::atomic<uint64_t> gpu_bytes{0};        // device-local memory in use, 0 when the renderer cannot say
inline std::atomic<uint64_t> host_pictures{0};    // pictures of the friend's game shown

inline constexpr std::chrono::milliseconds kPacedFrame{100};

inline std::chrono::steady_clock::duration PaceWait(bool on, std::chrono::steady_clock::time_point previous,
                                                    std::chrono::steady_clock::time_point now) {
    if (!on || now - previous >= kPacedFrame) return {};
    return previous + kPacedFrame - now;
}

// On the game's own frame-submitting thread, before it takes any emulator lock: waiting here is only a slower frame.
inline void SubmitFrame() {
    thread_local std::chrono::steady_clock::time_point previous{};
    const auto wait = PaceWait(paced.load(), previous, std::chrono::steady_clock::now());
    if (wait.count() > 0) std::this_thread::sleep_for(wait);
    previous = std::chrono::steady_clock::now();
    frames.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace sos::local_game
