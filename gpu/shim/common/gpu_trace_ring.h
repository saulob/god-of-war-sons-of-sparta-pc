// dcp: the event ring of the GPU trace (gpu_trace.h). It keeps the newest `Capacity` events whatever the order their
// writers finish in: an event is filled in a cell of its own and then swapped into its slot, unless the slot already
// holds a newer one. Nothing waits for another writer, so one stopped anywhere holds back neither writers nor the dump.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <iterator>
#include <utility>
#include "common/gpu_trace.h"

namespace Common::GpuTrace {

enum class RingStep { Numbered, Filled, Found };

struct NoRingSteps {
    static void At(RingStep, u64) noexcept {}
};

// Writers: how many threads may be inside Write at once; an event beyond that is dropped, never waited for.
// Steps::At is called between the steps of an access, for tests that stop one there.
template <u32 Capacity, u32 Writers, typename Steps = NoRingSteps>
class EventRing {
public:
    constexpr EventRing() noexcept
        : slots(OwnCells(std::make_index_sequence<Capacity>{})), spares(SpareCells(std::make_index_sequence<Writers>{})) {}

    bool Write(Event event, u32 thread, const u64 (&args)[4]) noexcept {
        const u64 seq = next_seq.fetch_add(1, std::memory_order_relaxed);
        Steps::At(RingStep::Numbered, seq);
        Spare* const spare = Claim(thread);
        if (!spare) {
            return false;
        }
        Cell& cell = cells[spare->cell];
        // Pairs with the fence in ReadOne: a reader that sees any of these stores also sees that the cell left its slot.
        std::atomic_thread_fence(std::memory_order_release);
        cell.event.store(u32(event), std::memory_order_relaxed);
        cell.thread.store(thread, std::memory_order_relaxed);
        for (u32 i = 0; i < 4; ++i) {
            cell.args[i].store(args[i], std::memory_order_relaxed);
        }
        Steps::At(RingStep::Filled, seq);
        std::atomic<u64>& slot = slots[seq % Capacity];
        const u64 filled = Pack(seq, spare->cell);
        u64 held = slot.load(std::memory_order_relaxed);
        // Every failed exchange means a newer event took the slot, so this ends.
        while (SeqOf(held) < seq) {
            if (slot.compare_exchange_strong(held, filled, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                spare->cell = CellOf(held);
                break;
            }
        }
        spare->taken.store(false, std::memory_order_release);
        return true;
    }

    // The newest events, oldest first, without the ones not finished yet.
    u32 Read(EventRecord* out, u32 capacity) const noexcept {
        const u64 last = next_seq.load(std::memory_order_acquire) - 1;
        const u64 window = std::min<u64>(capacity, Capacity);
        const u64 first = last >= window ? last - window + 1 : 1;
        u32 count = 0;
        for (u64 seq = first; seq <= last && count < capacity; ++seq) {
            if (ReadOne(seq, out[count])) {
                ++count;
            }
        }
        return count;
    }

private:
    struct Cell {
        std::atomic<u32> event{};
        std::atomic<u32> thread{};
        std::atomic<u64> args[4]{};
    };
    struct alignas(64) Spare {
        std::atomic<bool> taken{};
        u32 cell{}; // of whoever holds `taken`
    };

    static constexpr u32 CellBits = 10;
    static_assert(Capacity + Writers <= (1u << CellBits));
    static_assert(std::atomic<u64>::is_always_lock_free && std::atomic<bool>::is_always_lock_free);
    static constexpr u64 Pack(u64 seq, u32 cell) noexcept { return seq << CellBits | cell; }
    static constexpr u64 SeqOf(u64 held) noexcept { return held >> CellBits; }
    static constexpr u32 CellOf(u64 held) noexcept { return u32(held & ((1u << CellBits) - 1)); }

    template <size_t... I>
    static constexpr std::array<std::atomic<u64>, Capacity> OwnCells(std::index_sequence<I...>) noexcept {
        return {{std::atomic<u64>(Pack(0, u32(I)))...}};
    }
    template <size_t... I>
    static constexpr std::array<Spare, Writers> SpareCells(std::index_sequence<I...>) noexcept {
        return {{Spare{{}, u32(Capacity + I)}...}};
    }

    Spare* Claim(u32 thread) noexcept {
        const u32 home = thread + thread / 4; // Windows thread ids are multiples of 4
        for (u32 i = 0; i < Writers; ++i) {
            Spare& spare = spares[(home + i) % Writers];
            if (!spare.taken.exchange(true, std::memory_order_acquire)) {
                return &spare;
            }
        }
        return nullptr;
    }

    bool ReadOne(u64 seq, EventRecord& out) const noexcept {
        const std::atomic<u64>& slot = slots[seq % Capacity];
        const u64 held = slot.load(std::memory_order_acquire);
        if (SeqOf(held) != seq) {
            return false;
        }
        Steps::At(RingStep::Found, seq);
        const Cell& cell = cells[CellOf(held)];
        const u32 event = cell.event.load(std::memory_order_relaxed);
        const u32 thread = cell.thread.load(std::memory_order_relaxed);
        u64 args[4];
        for (u32 i = 0; i < 4; ++i) {
            args[i] = cell.args[i].load(std::memory_order_relaxed);
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        if (slot.load(std::memory_order_relaxed) != held || event >= u32(Event::Count)) {
            return false;
        }
        out.seq = seq;
        out.event = Event(event);
        out.thread = thread;
        std::copy(std::begin(args), std::end(args), out.args);
        return true;
    }

    std::atomic<u64> next_seq{1};
    std::array<std::atomic<u64>, Capacity> slots; // the sequence number and the cell of the event each slot holds
    std::array<Spare, Writers> spares;
    std::array<Cell, Capacity + Writers> cells{};
};

} // namespace Common::GpuTrace
