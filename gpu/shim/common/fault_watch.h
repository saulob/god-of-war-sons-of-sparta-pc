// DEBUG_SAULO: SOS-8RNBA6 GPU command waits (a guest write fault on GPU-modified memory waits for the GPU
// thread) and draw pipe drains, and SOS-76NZYH the WAIT_REG_MEM a GPU queue spins on, printed by the guest frame
// stall report. Read without locks.
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>

namespace DcpFaultWatch {

enum QueueKind : int { GraphicsQueue = 0, ComputeQueue = 1, QueueKinds = 2 };

struct QueueWaitInfo {
    std::uint32_t queue;
    std::uint64_t address; // a register index when !memory
    bool memory, flip_label;
    std::uint32_t reference, mask, function;
};

struct QueueWait {
    std::atomic<std::uint64_t> owner{0};
    std::atomic<std::int64_t> since{0};
    std::atomic<std::uint64_t> address{0};
    std::atomic<std::uint32_t> queue{0}, reference{0}, mask{0}, function{0}, value{0};
    std::atomic<bool> memory{false}, flip_label{false};
};

struct State {
    std::mutex command_mutex;
    std::atomic<int> command_waiters{0};
    std::atomic<std::int64_t> command_wait_since{0};
    std::atomic<std::int64_t> command_taken{0};
    std::atomic<std::uint64_t> commands_run{0};
    std::atomic<std::int64_t> drain_since{0};
    QueueWait queue_waits[QueueKinds];
    std::atomic<std::uint64_t> queue_wait_tokens{0};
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

// One slot per queue kind: overlapping waits of one kind show the latest, and only its owner clears it.
class QueueWaitScope {
public:
    QueueWaitScope(QueueKind kind, const QueueWaitInfo& info, std::uint32_t value, State& state = Global()) noexcept
        : slot{state.queue_waits[kind]},
          token{state.queue_wait_tokens.fetch_add(1, std::memory_order_relaxed) + 1} {
        slot.since.store(0, std::memory_order_release);
        slot.owner.store(token, std::memory_order_release);
        slot.queue.store(info.queue, std::memory_order_relaxed);
        slot.address.store(info.address, std::memory_order_relaxed);
        slot.memory.store(info.memory, std::memory_order_relaxed);
        slot.flip_label.store(info.flip_label, std::memory_order_relaxed);
        slot.reference.store(info.reference, std::memory_order_relaxed);
        slot.mask.store(info.mask, std::memory_order_relaxed);
        slot.function.store(info.function, std::memory_order_relaxed);
        slot.value.store(value, std::memory_order_relaxed);
        slot.since.store(NowMs(), std::memory_order_release);
    }
    ~QueueWaitScope() {
        std::uint64_t mine = token;
        if (slot.owner.compare_exchange_strong(mine, 0, std::memory_order_acq_rel)) {
            slot.since.store(0, std::memory_order_release);
        }
    }
    void Saw(std::uint32_t value) noexcept {
        if (slot.owner.load(std::memory_order_acquire) == token) {
            slot.value.store(value, std::memory_order_relaxed);
        }
    }
    QueueWaitScope(const QueueWaitScope&) = delete;
    QueueWaitScope& operator=(const QueueWaitScope&) = delete;

private:
    QueueWait& slot;
    std::uint64_t token;
};

inline std::int64_t Age(std::int64_t now, std::int64_t since) noexcept {
    return since == 0 ? -1 : (now > since ? now - since : 0);
}

inline std::size_t DescribeQueueWaits(const State& state, std::int64_t now, char* out, std::size_t size) noexcept {
    static constexpr const char* kKinds[QueueKinds] = {"graphics", "compute"};
    static constexpr const char* kTests[8] = {"always", "<", "<=", "==", "!=", ">=", ">", "reserved"};
    std::size_t used = 0;
    for (int kind = 0; kind < QueueKinds && used < size; ++kind) {
        const QueueWait& wait = state.queue_waits[kind];
        const std::int64_t waited = Age(now, wait.since.load(std::memory_order_acquire));
        if (waited < 0) continue;
        const bool memory = wait.memory.load(std::memory_order_relaxed);
        const int n = std::snprintf(
            out + used, size - used, "; %s queue %u waits %lld ms on %s 0x%llx%s: value 0x%x & 0x%x %s 0x%x", kKinds[kind],
            wait.queue.load(std::memory_order_relaxed), static_cast<long long>(waited), memory ? "memory" : "register",
            static_cast<unsigned long long>(wait.address.load(std::memory_order_relaxed)),
            wait.flip_label.load(std::memory_order_relaxed) ? " (flip label)" : "", wait.value.load(std::memory_order_relaxed),
            wait.mask.load(std::memory_order_relaxed), kTests[wait.function.load(std::memory_order_relaxed) & 7],
            wait.reference.load(std::memory_order_relaxed));
        if (n < 0) break;
        used += static_cast<std::size_t>(n);
    }
    return used;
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
    const int n = std::snprintf(out, size, "GPU commands: %d waiting %lld ms, last taken %lld ms ago, %llu run; draw pipe drain %lld ms%s",
                                state.command_waiters.load(std::memory_order_relaxed), static_cast<long long>(waited),
                                static_cast<long long>(taken),
                                static_cast<unsigned long long>(state.commands_run.load(std::memory_order_relaxed)),
                                static_cast<long long>(drain), unserved ? "; GPU COMMANDS NOT TAKEN" : "");
    if (n > 0 && static_cast<std::size_t>(n) < size) {
        DescribeQueueWaits(state, now, out + n, size - static_cast<std::size_t>(n));
    }
}

} // namespace DcpFaultWatch
