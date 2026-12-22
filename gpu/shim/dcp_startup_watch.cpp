// SPDX-License-Identifier: GPL-2.0-or-later
// Presenter progress telemetry for Gamescope sessions (dcp_startup_watch.h).
#include "dcp_startup_watch.h"

#include "common/fault_watch.h"
#include "common/gpu_trace.h"
#include "dcp_first_ops.h"
#include "dcp_present.h"
#include "dcp_rendering_trace.h"
#include "startup_overlay.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace DcpStartupWatch {
namespace {

constexpr std::array<const char*, StageCount> kStageNames{
    "VideoOut open",       "VideoOut buffers", "guest submit", "GPU submission", "stage B packet",
    "flip prepared",       "flip taken",       "present",      "vblank",         "title tick",
};

struct WaitSlot {
    std::atomic<std::int64_t> since_ms{0};
    std::atomic<std::uint32_t> tid{0};
};

std::array<std::atomic<std::uint64_t>, StageCount> counts{};
std::array<std::atomic<std::int64_t>, GaugeCount> gauges{};
std::array<WaitSlot, WaitCount> waits{};
std::atomic<bool> started{false};

std::int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::uint32_t ThreadId() {
    return static_cast<std::uint32_t>(gettid());
}

const char* Blocked(Wait wait, std::int64_t now, char* text, std::size_t size) {
    const auto since = waits[wait].since_ms.load(std::memory_order_relaxed);
    if (!since) {
        return "no";
    }
    std::snprintf(text, size, "yes, %lld ms", static_cast<long long>(now - since));
    return text;
}

void Report(const char* reason, std::int64_t now, std::int64_t stalled_since, const std::array<std::uint64_t, StageCount>& seen) {
    const auto& progress = DcpPresent::g_progress;
    const DcpPresent::Size swapchain = DcpPresent::Unpack(progress.swapchain_size.load());
    char acquire_wait[32], present_wait[32];
    std::printf("Presenter diagnostic: %s for %.1f s, last successful present %llu, last acquire %s, last present %s, "
                "swapchain %ux%u, acquire blocked %s, present blocked %s\n",
                reason, (now - stalled_since) / 1000.0, static_cast<unsigned long long>(progress.presented.load()),
                DcpPresent::ResultName(progress.last_acquire.load()), DcpPresent::ResultName(progress.last_present.load()),
                swapchain.width, swapchain.height, Blocked(Acquire, now, acquire_wait, sizeof(acquire_wait)),
                Blocked(QueuePresent, now, present_wait, sizeof(present_wait)));
    std::printf("Presenter diagnostic: guest submits %llu, flips prepared %llu, flips taken %llu, presenter calls %llu, "
                "vblanks %llu, pending flips %lld, swap queue %lld, free frames %lld\n",
                static_cast<unsigned long long>(seen[GuestSubmit]), static_cast<unsigned long long>(seen[FlipPrepared]),
                static_cast<unsigned long long>(seen[FlipTaken]), static_cast<unsigned long long>(seen[Present]),
                static_cast<unsigned long long>(seen[Vblank]),
                static_cast<long long>(gauges[PendingFlips].load(std::memory_order_relaxed)),
                static_cast<long long>(gauges[SwapQueue].load(std::memory_order_relaxed)),
                static_cast<long long>(gauges[FreeFrames].load(std::memory_order_relaxed)));
}

void WatchLoop() {
    constexpr std::int64_t kStallMs = 3000, kFirstPresentMs = 20000;
    std::array<std::uint64_t, StageCount> seen{};
    std::array<std::int64_t, StageCount> advanced{};
    const std::int64_t start = NowMs();
    advanced.fill(start);
    std::uint64_t presented_seen = 0;
    std::int64_t presented_advanced = start;
    DcpPresent::StallReporter reporter;
    while (true) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        const std::int64_t now = NowMs();
        for (unsigned s = 0; s < StageCount; ++s) {
            const auto count = counts[s].load(std::memory_order_relaxed);
            if (count != seen[s]) {
                seen[s] = count;
                advanced[s] = now;
            }
        }
        const auto& progress = DcpPresent::g_progress;
        if (const auto presented = progress.presented.load(); presented != presented_seen) {
            presented_seen = presented;
            presented_advanced = now;
        }
        const bool submitting = now - advanced[GuestSubmit] < kStallMs;
        const bool active = progress.window_active.load();
        const std::int64_t limit = presented_seen ? kStallMs : kFirstPresentMs;
        const bool stalled = submitting && active && now - presented_advanced >= limit;
        switch (reporter.Update(stalled, now)) {
        case DcpPresent::StallReporter::Action::Report:
            Report(presented_seen ? "no successful present" : "no successful present since start", now,
                   reporter.SinceMs(), seen);
            break;
        case DcpPresent::StallReporter::Action::Resumed:
            std::printf("Presenter diagnostic: presenting resumed, present %llu\n",
                        static_cast<unsigned long long>(presented_seen));
            break;
        case DcpPresent::StallReporter::Action::None:
            break;
        }
    }
}

} // namespace

extern "C" void runtime_history_note(const char* api, const char* library, std::uintptr_t caller);
extern "C" void sos_startup_phase(const char* phase);
extern "C" void sos_startup_milestone(const char* format, ...);
extern "C" void sos_startup_profile_end(void);

void Mark(Stage stage) {
    if (counts[stage].fetch_add(1, std::memory_order_relaxed) == 0) {
        char event[64];
        std::snprintf(event, sizeof(event), "VideoOut stage: %s", kStageNames[stage]);
        runtime_history_note(event, "dcpgpu", 0);
        std::printf("Runtime: first %s\n", kStageNames[stage]);
        if (stage == VideoOutOpen || stage == GpuSubmission) {
            sos_startup_milestone("first %s", kStageNames[stage]);
        }
        // The first frame of the game itself on screen: the start is over (the earlier "first present" is the loading
        // screen drawn while the renderer starts, before guest entry). From here the session is play, not a stage
        // the watchdog may time.
        if (stage == Present) {
            sos_startup_milestone("first game frame presented");
            sos_startup_phase("game running");
        }
    }
}

namespace {
std::atomic<bool> any_present{false};
std::atomic<const void*> first_video_source{nullptr};
enum : int { kNoVideoFrame, kVideoFrameDelivered, kVideoFrameShown };
std::atomic<int> video_frame{kNoVideoFrame};
constexpr unsigned kNumberedVideos = 4;
std::atomic<const void*> playing_video{nullptr};
std::atomic<unsigned> videos{0};
} // namespace

void Presented() {
    if (!any_present.load(std::memory_order_relaxed) && !any_present.exchange(true)) {
        sos_startup_phase("first present");
        sos_startup_milestone("first present");
    }
    int delivered = kVideoFrameDelivered;
    if (video_frame.load(std::memory_order_relaxed) == kVideoFrameDelivered &&
        video_frame.compare_exchange_strong(delivered, kVideoFrameShown)) {
        sos_startup_milestone("first present after the first video frame");
    }
}

} // namespace DcpStartupWatch

extern "C" void dcpgpu_startup_video_requested() {
    using namespace DcpStartupWatch;
    static std::atomic<bool> requested{false};
    if (!requested.exchange(true)) {
        sos_startup_milestone("AvPlayer source requested");
    }
}

extern "C" void dcpgpu_startup_video_source(const void* source) {
    using namespace DcpStartupWatch;
    const void* none = nullptr;
    if (first_video_source.compare_exchange_strong(none, source)) {
        sos_startup_milestone("AvPlayer source ready");
        sos_startup_profile_end();
    }
}

extern "C" void dcpgpu_startup_video_frame(const void* source) {
    using namespace DcpStartupWatch;
    int none = kNoVideoFrame;
    if (video_frame.load(std::memory_order_relaxed) == kNoVideoFrame &&
        first_video_source.load(std::memory_order_relaxed) == source &&
        video_frame.compare_exchange_strong(none, kVideoFrameDelivered)) {
        sos_startup_milestone("first video frame");
    }
    if (playing_video.load(std::memory_order_relaxed) != source && playing_video.exchange(source) != source) {
        sos_startup_overlay_video();
        const unsigned number = videos.fetch_add(1) + 1;
        if (number <= kNumberedVideos) {
            sos_startup_milestone("video %u started", number);
        }
    }
}

extern "C" void dcpgpu_startup_video_ended(const void* source) {
    using namespace DcpStartupWatch;
    const void* playing = source;
    if (playing_video.compare_exchange_strong(playing, nullptr)) {
        sos_startup_overlay_video_ended();
        const unsigned number = videos.load();
        if (number <= kNumberedVideos) {
            sos_startup_milestone("video %u ended", number);
        }
    }
}

extern "C" std::uint64_t dcpgpu_frames_prepared() {
    return DcpPresent::g_progress.videoout_images.load(std::memory_order_acquire);
}

namespace DcpFirstOps {
Tracker& Global() noexcept {
    static constinit Tracker tracker{};
    return tracker;
}
} // namespace DcpFirstOps

// The first GPU operations behind the game's first frame and which one was in flight (crash reports).
extern "C" void dcpgpu_first_ops_summary(char* out, size_t size) {
    DcpFirstOps::Global().Describe(out, size);
}

namespace DcpRendering {
Tracker& Global() noexcept {
    static constinit Tracker tracker{};
    return tracker;
}
} // namespace DcpRendering

extern "C" void dcpgpu_rendering_summary(char* out, size_t size) {
    DcpRendering::Global().Describe(out, size);
}

// The GPU trace (gpu/shim/common/gpu_trace.h) for a fatal signal's best-effort report: printed once per process.
extern "C" void dcpgpu_crash_trace(const char* reason) {
    Common::GpuTrace::Dump(reason);
}

namespace DcpStartupWatch {

extern "C" void dcpgpu_first_frame_summary(char* out, size_t size) {
    if (!out || !size) return;
    std::snprintf(out, size, "VideoOut=%llu buffers=%llu submit=%llu flip_prepare=%llu flip=%llu present=%llu",
                  static_cast<unsigned long long>(counts[VideoOutOpen].load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(counts[BufferRegistration].load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(counts[GpuSubmission].load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(counts[FlipPrepared].load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(counts[FlipTaken].load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(counts[Present].load(std::memory_order_relaxed)));
}

// DEBUG_SAULO: guest frame stall report (src/runtime_stall.c).
extern "C" void dcpgpu_frame_counts(std::uint64_t* flips, std::uint64_t* presents) {
    *flips = counts[FlipPrepared].load(std::memory_order_relaxed);
    *presents = DcpPresent::g_progress.presented.load();
}

extern "C" void dcpgpu_progress_summary(char* out, size_t size) {
    if (!out || !size) return;
    size_t used = 0;
    out[0] = 0;
    for (unsigned s = 0; s < StageCount && used < size; ++s) {
        const int n = std::snprintf(out + used, size - used, "%s%s=%llu", s ? ", " : "", kStageNames[s],
                                    static_cast<unsigned long long>(counts[s].load(std::memory_order_relaxed)));
        if (n < 0) return;
        used += static_cast<size_t>(n);
    }
    if (used >= size) return;
    const auto& progress = DcpPresent::g_progress;
    const std::int64_t now = NowMs();
    char acquire_wait[32], present_wait[32];
    std::snprintf(out + used, size - used,
                  ", pending flips=%lld; presented %llu, last acquire %s, last present %s, acquire blocked %s, "
                  "present blocked %s, window active %d",
                  static_cast<long long>(gauges[PendingFlips].load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(progress.presented.load()),
                  DcpPresent::ResultName(progress.last_acquire.load()),
                  DcpPresent::ResultName(progress.last_present.load()),
                  Blocked(Acquire, now, acquire_wait, sizeof(acquire_wait)),
                  Blocked(QueuePresent, now, present_wait, sizeof(present_wait)),
                  progress.window_active.load() ? 1 : 0);
}

extern "C" void dcpgpu_fault_watch_summary(char* out, size_t size) {
    DcpFaultWatch::Describe(DcpFaultWatch::Global(), DcpFaultWatch::NowMs(), out, size);
}

void SetGauge(Gauge gauge, std::int64_t value) {
    gauges[gauge].store(value, std::memory_order_relaxed);
}

void StartWatch() {
    if (DcpPresent::GamescopeSession() && !started.exchange(true)) {
        std::thread(WatchLoop).detach();
    }
}

WaitScope::WaitScope(Wait wait_) : wait{wait_}, tid{ThreadId()} {
    waits[wait].tid.store(tid, std::memory_order_relaxed);
    waits[wait].since_ms.store(NowMs(), std::memory_order_relaxed);
}

WaitScope::~WaitScope() {
    if (waits[wait].tid.load(std::memory_order_relaxed) == tid) {
        waits[wait].since_ms.store(0, std::memory_order_relaxed);
    }
}

} // namespace DcpStartupWatch

extern "C" void dcpgpu_debug_title_tick(int cursor) {
    using namespace DcpStartupWatch;
    Mark(TitleTick);
    gauges[TitleCursor].store(cursor, std::memory_order_relaxed);
    static std::atomic<bool> reported{false};
    if (cursor < 0 || !DcpPresent::GamescopeSession() || reported.exchange(true)) {
        return;
    }
    const auto& progress = DcpPresent::g_progress;
    const DcpPresent::Size source = DcpPresent::Unpack(progress.source_size.load());
    const DcpPresent::Size destination = DcpPresent::Unpack(progress.destination_size.load());
    std::printf("Presenter diagnostic: title reached, VideoOut images=%llu blitted=%llu presents=%llu source=%ux%u "
                "destination=%ux%u last_acquire=%s last_present=%s\n",
                static_cast<unsigned long long>(progress.videoout_images.load()),
                static_cast<unsigned long long>(progress.blitted.load()),
                static_cast<unsigned long long>(progress.presented.load()), source.width, source.height,
                destination.width, destination.height, DcpPresent::ResultName(progress.last_acquire.load()),
                DcpPresent::ResultName(progress.last_present.load()));
}
