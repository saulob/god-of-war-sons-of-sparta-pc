/* The "Performance:" log lines: what the last 30 seconds of the game cost, from counters that already run. Read on the
 * stall watch thread; a frame only adds to them. */
#ifndef SOS_RUNTIME_PERFORMANCE_H
#define SOS_RUNTIME_PERFORMANCE_H

#include "dcpgpu.h"
#include "guest_cpu.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SOS_PERFORMANCE_WINDOW_MS 30000
#define SOS_PERFORMANCE_SHORT_WINDOW_MS 5000 /* worth a line when the game is hidden before the window ends */
#define SOS_PERFORMANCE_SAMPLE_MS 1000       /* resident memory and the device's clocks within a window */

typedef struct {
    int64_t wall_ns, process_cpu_ns, main_cpu_ns; /* CPU times are -1 when unknown */
    uint64_t resident_bytes, resident_low, resident_high; /* now, and in the window; 0 when unknown */
    GuestCpuStats cpu;
    DcpGpuPerformance gpu;
} SosPerformanceSample;

/* One line for the time from `from` to `to`, whose frame times are the ones in `to`. `device` is the platform's own
 * part (thermal state, clocks) or "". */
void sos_performance_describe(const SosPerformanceSample *from, const SosPerformanceSample *to, const char *device, char *out,
                              size_t size);
/* Thermal state and clocks in words, where the platform gives them without privileges. `out` NULL only samples them. */
void runtime_performance_set_device(void (*describe)(char *out, size_t size));
/* Often, from one thread: a line per window in which the game presented a frame. `paused` ends the window. */
void runtime_performance_poll(uint64_t now_ms, int paused);

#ifdef __cplusplus
}
#endif
#endif
