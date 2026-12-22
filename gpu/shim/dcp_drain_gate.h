// SPDX-License-Identifier: GPL-2.0-or-later
// dcp: lets one thread sleep until another has consumed a ring up to a position.
#pragma once

#include <atomic>
#include <cstdint>

class DcpDrainGate {
public:
    /// Waiter: returns once `consumed` reached `target` (not 0), or early; the caller checks again.
    void Sleep(const std::atomic<std::uint64_t>& consumed, std::uint64_t target) {
        wanted.store(target, std::memory_order_seq_cst);
        const std::uint32_t seen = passed.load(std::memory_order_seq_cst);
        if (consumed.load(std::memory_order_seq_cst) < target) {
            passed.wait(seen, std::memory_order_seq_cst);
        }
        wanted.store(0, std::memory_order_relaxed);
    }

    /// Consumer: everything before `at` is done. Ordered against Sleep: it sees `at`, or this sees `wanted`.
    void Consume(std::atomic<std::uint64_t>& consumed, std::uint64_t at) {
        consumed.store(at, std::memory_order_seq_cst);
        const std::uint64_t target = wanted.load(std::memory_order_seq_cst);
        if (target != 0 && at >= target) {
            passed.fetch_add(1, std::memory_order_seq_cst);
            passed.notify_one();
        }
    }

private:
    alignas(64) std::atomic<std::uint64_t> wanted{0};
    std::atomic<std::uint32_t> passed{0};
};
