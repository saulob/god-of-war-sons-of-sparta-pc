#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "runtime_performance.h"

#include "startup_phase.h"
#include "startup_profile.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <unistd.h>
#endif

#define TIMELINE_EVERY_LINES 10

static void (*device_describe)(char *, size_t);

void runtime_performance_set_device(void (*describe)(char *out, size_t size)) {
    __atomic_store_n(&device_describe, describe, __ATOMIC_RELEASE);
}

static int64_t process_cpu_ns(void) {
#ifdef _WIN32
    FILETIME unused, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &unused, &unused, &kernel, &user)) return -1;
    return (int64_t)(((uint64_t)kernel.dwHighDateTime << 32 | kernel.dwLowDateTime) +
                     ((uint64_t)user.dwHighDateTime << 32 | user.dwLowDateTime)) * 100;
#else
    struct timespec used;
    return clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &used) ? -1 : (int64_t)used.tv_sec * 1000000000 + used.tv_nsec;
#endif
}

static uint64_t resident_bytes(void) {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS memory = {0};
    memory.cb = sizeof(memory);
    return K32GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory)) ? memory.WorkingSetSize : 0;
#else
    unsigned long long pages = 0;
    FILE *file = fopen("/proc/self/statm", "r");
    if (!file) return 0;
    if (fscanf(file, "%*u %llu", &pages) != 1) pages = 0;
    fclose(file);
    return (uint64_t)pages * (uint64_t)sysconf(_SC_PAGESIZE);
#endif
}

static void take_sample(SosPerformanceSample *sample) {
    SosCostSnapshot costs;
    sos_cost_snapshot(&costs);
    sample->wall_ns = costs.wall_ns;
    sample->main_cpu_ns = costs.main_cpu_ns;
    sample->process_cpu_ns = process_cpu_ns();
    sample->resident_bytes = resident_bytes();
    guest_cpu_stats(&sample->cpu);
    dcpgpu_performance(&sample->gpu);
}

typedef struct { char *out; size_t size, used; } Line;
static void __attribute__((format(__printf__, 2, 3))) add(Line *line, const char *format, ...) {
    if (line->used + 1 >= line->size) return;
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(line->out + line->used, line->size - line->used, format, args);
    va_end(args);
    if (n > 0) line->used = (size_t)n < line->size - line->used ? line->used + (size_t)n : line->size - 1;
}
static void add_cpu(Line *line, const char *name, int64_t from, int64_t to, double frames) {
    if (from < 0 || to <= 0 || to < from) add(line, "%s unavailable", name);
    else add(line, "%s %.1f", name, (double)(to - from) / 1e6 / frames);
}

static double per_frame_ms(uint64_t from, uint64_t to, double frames) { return (double)(to - from) / 1e6 / frames; }

void sos_performance_describe(const SosPerformanceSample *from, const SosPerformanceSample *to, const char *device, char *out,
                              size_t size) {
    static const char *const kPassEnds[DCP_GPU_PASS_ENDS] = {
        "other targets",    "a target being read", "depth use",    "an image being written", "other barriers", "buffer barriers",
        "buffer copies",    "image copies",        "compute shaders", "submits",             "other"};
    const DcpGpuPerformance *a = &from->gpu, *b = &to->gpu;
    const double seconds = (double)(to->wall_ns > from->wall_ns ? to->wall_ns - from->wall_ns : 1) / 1e9;
    const double frames = b->frames ? (double)b->frames : 1;
    const double mib = 1024.0 * 1024.0;
    Line line = {out, size, 0};
    if (size) out[0] = 0;
    add(&line, "last %.0f s: %.1f FPS presented (%" PRIu64 " frames), frame ms mean %.1f median %.1f p95 %.1f p99 %.1f max %.1f",
        seconds, (double)b->frames / seconds, b->frames, b->mean_ms, b->median_ms, b->p95_ms, b->p99_ms, b->max_ms);
    add(&line, ", shown for 1/2/3/4/more refreshes at 60 Hz: %.0f/%.0f/%.0f/%.0f/%.0f%%", (double)b->refreshes[0] * 100 / frames,
        (double)b->refreshes[1] * 100 / frames, (double)b->refreshes[2] * 100 / frames, (double)b->refreshes[3] * 100 / frames,
        (double)b->refreshes[4] * 100 / frames);
    add(&line, " | CPU ms per frame: ");
    add_cpu(&line, "game main thread", from->main_cpu_ns, to->main_cpu_ns, frames);
    add_cpu(&line, ", GPU command thread", (int64_t)a->command_cpu_ns, (int64_t)b->command_cpu_ns, frames);
    add_cpu(&line, ", draw recording", (int64_t)a->draw_cpu_ns, (int64_t)b->draw_cpu_ns, frames);
    add_cpu(&line, ", Vulkan recorder", (int64_t)a->recorder_cpu_ns, (int64_t)b->recorder_cpu_ns, frames);
    add_cpu(&line, ", all threads", from->process_cpu_ns, to->process_cpu_ns, frames);
    add(&line, " | waits ms per frame: GPU command thread %.1f for draw recording, %.1f for the game; for the GPU %.1f (%.1f for the frame before)",
        per_frame_ms(a->drain_wait_ns, b->drain_wait_ns, frames), per_frame_ms(a->idle_ns, b->idle_ns, frames),
        per_frame_ms(a->gpu_wait_ns, b->gpu_wait_ns, frames), per_frame_ms(a->frame_wait_ns, b->frame_wait_ns, frames));
    const uint64_t measured = b->gpu_time_frames - a->gpu_time_frames;
    if (measured)
        add(&line, " | GPU ms per frame: %.1f, SMAA %.1f of it (%" PRIu64 " frames measured)",
            per_frame_ms(a->gpu_time_ns, b->gpu_time_ns, (double)measured),
            per_frame_ms(a->smaa_time_ns, b->smaa_time_ns, (double)measured), measured);
    else add(&line, " | GPU ms per frame: not measured");
    add(&line, " | per frame: %.1f draws, %.1f dispatches, %.1f submissions, %.1f render passes", (double)(b->draws - a->draws) / frames,
        (double)(b->dispatches - a->dispatches) / frames, (double)(b->submissions - a->submissions) / frames,
        (double)(b->passes - a->passes) / frames);
    add(&line, ", %.1f of them with the targets of the pass before, %.1f draws kept a pass open",
        (double)(b->passes_reopened - a->passes_reopened) / frames, (double)(b->draws_joined - a->draws_joined) / frames);
    const char *separator = " (passes ended by ";
    for (int i = 0; i < DCP_GPU_PASS_ENDS; ++i) {
        const uint64_t ends = b->pass_ends[i] - a->pass_ends[i];
        if (!ends) continue;
        add(&line, "%s%s %.1f", separator, kPassEnds[i], (double)ends / frames);
        separator = ", ";
    }
    if (separator[0] == ',') add(&line, ")");
    if (to->cpu.translated_blocks)
        add(&line, " | guest code translated: %" PRIu64 " blocks, %.0f ms (main thread %.0f ms)",
            to->cpu.translated_blocks - from->cpu.translated_blocks, (double)(to->cpu.translation_ns - from->cpu.translation_ns) / 1e6,
            (double)(to->cpu.main_translation_ns - from->cpu.main_translation_ns) / 1e6);
    add(&line, " | memory: ");
    if (to->resident_bytes)
        add(&line, "%.0f MiB resident (%.0f to %.0f)", (double)to->resident_bytes / mib, (double)to->resident_low / mib,
            (double)to->resident_high / mib);
    else add(&line, "resident unavailable");
    if (b->device_memory)
        add(&line, ", GPU %.0f MiB held, %.0f of it free, images evicted above %.0f in use", (double)b->device_memory / mib,
            (double)b->device_memory_free / mib, (double)b->device_memory_limit / mib);
    add(&line, ", %" PRIu64 " images evicted, %" PRIu64 " needed again, %" PRIu64 " recreated", b->images_evicted - a->images_evicted,
        b->images_returned - a->images_returned, b->images_recreated - a->images_recreated);
    if (device && device[0]) add(&line, " | %s", device);
}

void runtime_performance_poll(uint64_t now_ms, int paused) {
    static SosPerformanceSample last, now;
    static uint64_t window_start_ms, sampled_ms, low, high;
    static size_t timeline_length;
    static unsigned lines;
    void (*const describe)(char *, size_t) = __atomic_load_n(&device_describe, __ATOMIC_ACQUIRE);
    if (!window_start_ms) {
        if (paused) return;
        window_start_ms = sampled_ms = now_ms;
        take_sample(&last);
        low = high = last.resident_bytes;
        return;
    }
    if (now_ms - sampled_ms >= SOS_PERFORMANCE_SAMPLE_MS) {
        sampled_ms = now_ms;
        const uint64_t resident = resident_bytes();
        if (resident && resident < low) low = resident;
        if (resident > high) high = resident;
        if (describe) describe(NULL, 0);
    }
    const uint64_t length_ms = now_ms - window_start_ms;
    if (length_ms < SOS_PERFORMANCE_WINDOW_MS && !paused) return;
    window_start_ms = paused ? 0 : now_ms;
    if (length_ms < SOS_PERFORMANCE_SHORT_WINDOW_MS) return;
    take_sample(&now);
    now.resident_low = now.resident_bytes < low ? now.resident_bytes : low;
    now.resident_high = now.resident_bytes > high ? now.resident_bytes : high;
    low = high = now.resident_bytes;
    if (now.gpu.frames) {
        char line[2048], device[256] = "";
        if (describe) describe(device, sizeof(device));
        sos_performance_describe(&last, &now, device, line, sizeof(line));
        printf("Performance: %s\n", line);
        const size_t length = sos_startup_timeline(line, sizeof(line));
        if (length && (length != timeline_length || lines % TIMELINE_EVERY_LINES == 0)) printf("Performance timeline: %s\n", line);
        timeline_length = length;
        ++lines;
    }
    last = now;
}
