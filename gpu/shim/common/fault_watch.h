// DEBUG_SAULO: SOS-8RNBA6 GPU command waits (a guest write fault on GPU-modified memory waits for the GPU
// thread) and draw pipe drains, printed by the guest frame stall report. Read without locks.
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>

namespace DcpFaultWatch {

struct State {
    std::mutex command_mutex;
    std::atomic<int> command_waiters{0};
    std::atomic<std::int64_t> command_wait_since{0};
    std::atomic<std::int64_t> command_taken{0};
    std::atomic<std::uint64_t> commands_run{0};
    std::atomic<std::int64_t> drain_since{0};
};

inline State& Global() noexcept {
    static State state;
    return state;
}

inline std::int64_t NowMs() noexcept {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count();
    return ms > 0 ? ms : 1;
}

class CommandWaitScope {
public:
    explicit CommandWaitScope(State& state = Global()) : state{state} {
        std::scoped_lock lock{state.command_mutex};
        if (state.command_waiters.fetch_add(1, std::memory_order_relaxed) == 0) {
            state.command_wait_since.store(NowMs(), std::memory_order_release);
        }
    }
    ~CommandWaitScope() {
        std::scoped_lock lock{state.command_mutex};
        if (state.command_waiters.fetch_sub(1, std::memory_order_relaxed) == 1) {
            state.command_wait_since.store(0, std::memory_order_release);
        }
    }
    CommandWaitScope(const CommandWaitScope&) = delete;
    CommandWaitScope& operator=(const CommandWaitScope&) = delete;

private:
    State& state;
};

inline void NoteCommandTaken(State& state = Global()) noexcept {
    state.command_taken.store(NowMs(), std::memory_order_relaxed);
    state.commands_run.fetch_add(1, std::memory_order_relaxed);
}

class DrainScope {
public:
    explicit DrainScope(State& state = Global()) noexcept : state{state} {
        state.drain_since.store(NowMs(), std::memory_order_release);
    }
    ~DrainScope() {
        state.drain_since.store(0, std::memory_order_release);
    }
    DrainScope(const DrainScope&) = delete;
    DrainScope& operator=(const DrainScope&) = delete;

private:
    State& state;
};

inline std::int64_t Age(std::int64_t now, std::int64_t since) noexcept {
    return since == 0 ? -1 : (now > since ? now - since : 0);
}

// Flagged only when a thread has waited 2 s for a GPU command and the GPU thread took none since that wait
// began: the GPU thread is not serving the queue at all, which a slow command alone does not show.
inline void Describe(const State& state, std::int64_t now, char* out, std::size_t size) noexcept {
    if (!out || !size) return;
    const std::int64_t waited = Age(now, state.command_wait_since.load(std::memory_order_acquire));
    const std::int64_t drain = Age(now, state.drain_since.load(std::memory_order_acquire));
    const std::int64_t taken = Age(now, state.command_taken.load(std::memory_order_relaxed));
    constexpr std::int64_t stuck_ms = 2000;
    const bool unserved = waited >= stuck_ms && (taken < 0 || taken > waited);
    std::snprintf(out, size, "GPU commands: %d waiting %lld ms, last taken %lld ms ago, %llu run; draw pipe drain %lld ms%s",
                  state.command_waiters.load(std::memory_order_relaxed), static_cast<long long>(waited),
                  static_cast<long long>(taken),
                  static_cast<unsigned long long>(state.commands_run.load(std::memory_order_relaxed)),
                  static_cast<long long>(drain), unserved ? "; GPU COMMANDS NOT TAKEN" : "");
}

} // namespace DcpFaultWatch
