// Times between presented game frames since the last reading: one clock read and one counter per frame, no lock, no log.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace DcpPerformance {

struct FrameSummary {
    std::uint64_t frames = 0;
    double mean_ms = 0, median_ms = 0, p95_ms = 0, p99_ms = 0, max_ms = 0;
    /// Frames shown for one, two, three, four and more refreshes of a 60 Hz screen.
    std::array<std::uint64_t, 5> refreshes{};
};

/// 0.25 ms steps to 100 ms, 10 ms steps to 1 s, then one bucket.
class FrameTimes {
public:
    static constexpr std::size_t kFine = 400, kCoarse = 90, kBuckets = kFine + kCoarse + 1;

    static constexpr std::size_t Bucket(std::uint64_t ns) noexcept {
        if (ns < 100'000'000) {
            return static_cast<std::size_t>(ns / 250'000);
        }
        return ns < 1'000'000'000 ? kFine + static_cast<std::size_t>((ns - 100'000'000) / 10'000'000)
                                  : kBuckets - 1;
    }

    void Add(std::uint64_t ns) noexcept {
        buckets[Bucket(ns)].fetch_add(1, std::memory_order_relaxed);
        total_ns.fetch_add(ns, std::memory_order_relaxed);
        std::uint64_t seen = longest_ns.load(std::memory_order_relaxed);
        while (ns > seen && !longest_ns.compare_exchange_weak(seen, ns, std::memory_order_relaxed)) {
        }
    }

    FrameSummary Take() noexcept {
        std::array<std::uint32_t, kBuckets> counts;
        FrameSummary out;
        for (std::size_t i = 0; i < kBuckets; ++i) {
            counts[i] = buckets[i].exchange(0, std::memory_order_relaxed);
            out.frames += counts[i];
            const double held = Middle(i, 1000.0) * 60.0 / 1000.0;
            out.refreshes[static_cast<std::size_t>(std::clamp(std::lround(held), 1l, 5l) - 1)] += counts[i];
        }
        const double total = static_cast<double>(total_ns.exchange(0, std::memory_order_relaxed));
        out.max_ms = static_cast<double>(longest_ns.exchange(0, std::memory_order_relaxed)) / 1e6;
        if (out.frames == 0) {
            return {};
        }
        out.mean_ms = total / 1e6 / static_cast<double>(out.frames);
        const auto percentile = [&](double part) {
            const auto rank = std::max<std::uint64_t>(
                1, static_cast<std::uint64_t>(std::ceil(part * static_cast<double>(out.frames))));
            std::uint64_t below = 0;
            for (std::size_t i = 0; i < kBuckets; ++i) {
                below += counts[i];
                if (below >= rank) {
                    return std::min(Middle(i, out.max_ms), out.max_ms);
                }
            }
            return out.max_ms;
        };
        out.median_ms = percentile(0.50);
        out.p95_ms = percentile(0.95);
        out.p99_ms = percentile(0.99);
        return out;
    }

private:
    static constexpr double Middle(std::size_t bucket, double longest) noexcept {
        if (bucket < kFine) {
            return (static_cast<double>(bucket) + 0.5) * 0.25;
        }
        return bucket == kBuckets - 1 ? longest : 100.0 + (static_cast<double>(bucket - kFine) + 0.5) * 10.0;
    }

    std::array<std::atomic<std::uint32_t>, kBuckets> buckets{};
    std::atomic<std::uint64_t> total_ns{0}, longest_ns{0};
};

inline FrameTimes g_frames;

/// A longer gap is the game away from the screen, not a frame.
inline constexpr std::int64_t kAwayNs = 10'000'000'000;

inline std::atomic<std::int64_t> g_last_present{0};

/// The game waits, hidden: the time to its next frame is not a frame time.
inline void OnPause() noexcept {
    g_last_present.store(0, std::memory_order_relaxed);
}

inline void OnPresent() noexcept {
    const std::int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::steady_clock::now().time_since_epoch())
                                 .count();
    const std::int64_t previous = g_last_present.exchange(now, std::memory_order_relaxed);
    if (previous != 0 && now > previous && now - previous < kAwayNs) {
        g_frames.Add(static_cast<std::uint64_t>(now - previous));
    }
}

} // namespace DcpPerformance
