/* SPDX-License-Identifier: GPL-2.0-or-later
 * Thermal state and clocks for the "Performance:" log lines, from what an ordinary app may read. A source the phone
 * refuses once is not asked again. */
#include "dcp_device_state.h"

#include <dlfcn.h>
#include <stdio.h>
#include <unistd.h>

typedef struct AThermalManager AThermalManager;

static long read_number(const char *path) {
    long value = -1;
    FILE *file = fopen(path, "r");
    if (!file) return -1;
    if (fscanf(file, "%ld", &value) != 1) value = -1;
    fclose(file);
    return value;
}

static const char *thermal_status(void) {
    static const char *const kNames[] = {"none", "light", "moderate", "severe", "critical", "emergency", "shutdown"};
    static int looked;
    static AThermalManager *manager;
    static int (*status_of)(AThermalManager *);
    if (!looked) {
        looked = 1;
        void *library = dlopen("libandroid.so", RTLD_NOW);
        AThermalManager *(*acquire)(void) = NULL;
        if (library) {
            *(void **)&acquire = dlsym(library, "AThermal_acquireManager");
            *(void **)&status_of = dlsym(library, "AThermal_getCurrentThermalStatus");
        }
        if (acquire && status_of) manager = acquire();
    }
    if (!manager) return "unavailable";
    const int status = status_of(manager);
    return status >= 0 && status < (int)(sizeof(kNames) / sizeof(*kNames)) ? kNames[status] : "unavailable";
}

static long gpu_figure(const char *name, int *refused) {
    char path[96];
    if (*refused) return -1;
    snprintf(path, sizeof(path), "/sys/class/kgsl/kgsl-3d0/%s", name);
    const long value = read_number(path);
    if (value < 0) *refused = 1;
    return value;
}

/* Each call adds a sample of the CPU's clock; one with `out` ends the window. */
void dcp_device_state_describe(char *out, size_t size) {
    static int busy_refused, clock_refused, cpu_refused;
    static long lowest, highest, total, samples;
    char gpu_busy[32] = "unavailable", gpu_clock[32] = "unavailable", cpu_clock[64] = "unavailable";
    if (!cpu_refused) {
        long fastest = -1;
        const long cores = sysconf(_SC_NPROCESSORS_CONF);
        for (long core = 0; core < cores && core < 16; ++core) {
            char path[96];
            snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%ld/cpufreq/scaling_cur_freq", core);
            const long khz = read_number(path);
            if (khz > fastest) fastest = khz;
        }
        if (fastest > 0) {
            const long mhz = fastest / 1000;
            if (!samples || mhz < lowest) lowest = mhz;
            if (!samples || mhz > highest) highest = mhz;
            total += mhz;
            ++samples;
        } else cpu_refused = 1;
    }
    if (!out) return;
    const long busy = gpu_figure("gpu_busy_percentage", &busy_refused);
    const long clock = gpu_figure("gpuclk", &clock_refused);
    if (busy >= 0) snprintf(gpu_busy, sizeof(gpu_busy), "%ld%% (now)", busy);
    if (clock >= 0) snprintf(gpu_clock, sizeof(gpu_clock), "%ld MHz", clock / 1000000);
    if (samples) snprintf(cpu_clock, sizeof(cpu_clock), "%ld MHz on average (%ld to %ld)", total / samples, lowest, highest);
    total = samples = 0;
    snprintf(out, size, "thermal %s, GPU busy %s, clocks: GPU %s, fastest CPU core %s", thermal_status(), gpu_busy, gpu_clock,
             cpu_clock);
}
