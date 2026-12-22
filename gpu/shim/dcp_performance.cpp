#include "dcp_performance.h"
#include "dcp_background.h"
#include "dcp_cpu.h"
#include "dcp_toggles.h"
#include "dcpgpu.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <ctime>
#include <pthread.h>
#endif

namespace {

// The CPU time of a thread that runs until the game ends; 0 when unknown.
std::uint64_t CpuNs([[maybe_unused]] int clock, [[maybe_unused]] unsigned long id) {
#ifdef _WIN32
    const HANDLE thread = id ? OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, id) : nullptr;
    if (!thread) {
        return 0;
    }
    FILETIME created, exited, kernel, user;
    const bool known = GetThreadTimes(thread, &created, &exited, &kernel, &user);
    CloseHandle(thread);
    if (!known) {
        return 0;
    }
    const auto ns = [](const FILETIME& t) {
        return ((static_cast<std::uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime) * 100;
    };
    return ns(kernel) + ns(user);
#else
    timespec used{};
    if (clock == -1 || clock_gettime(static_cast<clockid_t>(clock), &used) != 0) {
        return 0;
    }
    return static_cast<std::uint64_t>(used.tv_sec) * 1'000'000'000 + static_cast<std::uint64_t>(used.tv_nsec);
#endif
}

std::uint64_t CpuNs(const DcpStats::ThreadCpu& thread) {
    return CpuNs(thread.clock.load(), thread.id.load());
}

} // namespace

void DcpStats::ThreadCpu::Set() noexcept {
#ifdef _WIN32
    id.store(GetCurrentThreadId());
#else
    if (clockid_t own; pthread_getcpuclockid(pthread_self(), &own) == 0) {
        clock.store(static_cast<int>(own));
    }
#endif
}

static_assert(DCP_GPU_PASS_ENDS == static_cast<int>(DcpStats::PassEnd::Count));

extern "C" int dcpgpu_paused(void) {
    return DcpBackground::Paused();
}

extern "C" void dcpgpu_performance(DcpGpuPerformance* out) {
    const DcpPerformance::FrameSummary frames = DcpPerformance::g_frames.Take();
    *out = {};
    out->frames = frames.frames;
    out->mean_ms = frames.mean_ms;
    out->median_ms = frames.median_ms;
    out->p95_ms = frames.p95_ms;
    out->p99_ms = frames.p99_ms;
    out->max_ms = frames.max_ms;
    static_assert(std::tuple_size_v<decltype(frames.refreshes)> == DCP_GPU_REFRESH_STEPS);
    std::copy(frames.refreshes.begin(), frames.refreshes.end(), out->refreshes);
    out->draws = DcpStats::draws.load(std::memory_order_relaxed);
    out->dispatches = DcpStats::dispatches.load(std::memory_order_relaxed);
    out->submissions = DcpStats::submissions.load(std::memory_order_relaxed);
    out->passes = DcpStats::passes.load(std::memory_order_relaxed);
    for (int i = 0; i < DCP_GPU_PASS_ENDS; ++i) {
        out->pass_ends[i] = DcpStats::pass_ends[i].load(std::memory_order_relaxed);
    }
    out->passes_reopened = DcpStats::passes_reopened.load(std::memory_order_relaxed);
    out->draws_joined = DcpStats::draws_joined.load(std::memory_order_relaxed);
    out->gpu_wait_ns = DcpStats::tick_wait_ns.load(std::memory_order_relaxed);
    out->frame_wait_ns = DcpStats::frame_wait_ns.load(std::memory_order_relaxed);
    out->drain_wait_ns = static_cast<std::uint64_t>(
        static_cast<double>(DcpStats::drain_ticks.load(std::memory_order_relaxed)) * 1e9 / DcpCpuTickHz());
    out->idle_ns = DcpStats::gpu_idle_ns.load(std::memory_order_relaxed);
    out->gpu_time_ns = DcpStats::gpu_time_ns.load(std::memory_order_relaxed);
    out->smaa_time_ns = DcpStats::smaa_time_ns.load(std::memory_order_relaxed);
    out->gpu_time_frames = DcpStats::gpu_time_frames.load(std::memory_order_relaxed);
    out->command_cpu_ns = CpuNs(DcpStats::gpu_thread_clock.load(), DcpStats::gpu_thread_id.load());
    out->draw_cpu_ns = CpuNs(DcpStats::draw_thread);
    out->recorder_cpu_ns = CpuNs(DcpStats::recorder_thread);
    out->device_memory = DcpStats::device_memory.load(std::memory_order_relaxed);
    out->device_memory_limit = DcpStats::device_memory_limit.load(std::memory_order_relaxed);
    out->images_evicted = DcpStats::images_evicted.load(std::memory_order_relaxed);
    out->device_memory_free = DcpStats::device_memory_free.load(std::memory_order_relaxed);
    out->images_recreated = DcpStats::images_recreated.load(std::memory_order_relaxed);
    out->images_returned = DcpStats::images_returned.load(std::memory_order_relaxed);
}
