/* SPDX-License-Identifier: GPL-2.0-or-later
 * The Android game boot: SoS's desktop loader (src/loader.c, entry sos_loader_main) runs on the game thread with the
 * same patches and hooks as on the desktop. Guest code runs on FEXCore (natively on x86-64 development packages). A
 * stop returns the report to the game screen instead of ending the process. */
#define _GNU_SOURCE
#include "game_boot.h"

#include "dcp_adpf.h"
#include "dcp_android_log.h"
#include "game_import.h"
#include "dcp_device_state.h"
#include "guest_cpu.h"
#include "runtime_performance.h"
#include "runtime_stall.h"
#include "runtime.h"
#include "runtime_online.h"
#include "startup_overlay.h"
#include "startup_phase.h"
#ifdef SOS_ANDROID_GPU
#include "dcp_keys.h"
#include "dcpgpu.h"
#include "game_surface.h"
#include "vulkan_driver.h"
#endif

#include <inttypes.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

int sos_loader_main(int argc, char **argv);

typedef struct {
    char *buf;
    size_t size, used;
} Out;

static void say(Out *o, const char *format, ...) {
    if (o->used + 1 >= o->size) return;
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(o->buf + o->used, o->size - o->used, format, args);
    va_end(args);
    if (n < 0) return;
    o->used = (size_t)n >= o->size - o->used ? o->size - 1 : o->used + (size_t)n;
}

static uint64_t mono_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

typedef enum { STOP_NONE, STOP_GUEST_FAULT, STOP_RUNTIME_STOP, STOP_GUEST_EXIT, STOP_CANCELLED, STOP_RETURNED } StopKind;

typedef struct {
    pthread_mutex_t lock;
    int active, guest_started;
    char phase[128], last_milestone[160];
    uint64_t started_ms, milestone_ms;
    StopKind stop_kind;
    int stop_code;
    char stop_reason[256], stop_thread[40];
    uint32_t fault_trap, fault_error;
    uint64_t fault_rip, fault_rsp, fault_rbp, fault_rax, fault_rdi;
} BootState;

static BootState g_boot = {.lock = PTHREAD_MUTEX_INITIALIZER};
static volatile int g_cancel_flag;
static volatile int g_gpu_active;
static _Atomic uint64_t g_last_pss_kib;
static int g_cancel_pending, g_exit_game, g_exit_frozen;
static sigjmp_buf g_boot_jump;
static int g_loader_ran; /* the loader maps the guest image at fixed addresses once per process */
static volatile int g_boot_jump_armed;
static __thread int t_boot_thread, t_guest_depth;

int dcp_game_gpu_active(void) { return g_gpu_active; }
uint64_t dcp_game_last_pss_kib(void) { return atomic_load_explicit(&g_last_pss_kib, memory_order_relaxed); }

static void set_milestone(const char *phase, const char *milestone) {
    pthread_mutex_lock(&g_boot.lock);
    if (phase) snprintf(g_boot.phase, sizeof(g_boot.phase), "%s", phase);
    if (milestone) snprintf(g_boot.last_milestone, sizeof(g_boot.last_milestone), "%s", milestone);
    g_boot.milestone_ms = mono_ms();
    pthread_mutex_unlock(&g_boot.lock);
    dcp_log("game boot: [%s] %s", phase ? phase : "", milestone ? milestone : "");
}

/* DCP_GPU_MILESTONE (gpu/shim/dcp_milestone.h): video core steps really reached, kept as the last milestone. */
void dcp_record_gpu_milestone(const char *text) {
    if (!text || !text[0]) return;
    set_milestone(NULL, text);
    printf("GPU milestone: %s\n", text);
    fflush(stdout);
}

void dcp_game_boot_guest_section(int entering) {
    if (!t_boot_thread) return;
    t_guest_depth += entering ? 1 : -1;
    if (entering) {
        pthread_mutex_lock(&g_boot.lock);
        g_boot.guest_started = 1;
        pthread_mutex_unlock(&g_boot.lock);
        set_milestone("guest code", "linked modules and the game entry run");
    }
}

static void stop_guest_threads(void) {
    guest_cpu_halt(); /* first: a wait the flag ends must not return into guest code */
    g_cancel_flag = 1;
    runtime_umtx_cancel_all();
}

/* Wakes blocked guest threads until they have left, for at most five seconds; returns those that did not. A thread that
 * never reaches a host call stays: only ending the game process stops it. */
static size_t drain_guest_threads(void) {
    size_t active = 0;
    for (int attempt = 0; attempt < 100; ++attempt) {
        runtime_thread_counts(NULL, NULL, &active);
        if (!active) break;
        stop_guest_threads();
        usleep(50000);
    }
    return active;
}

static void record_stop(StopKind kind, const char *reason, int code) {
    pthread_mutex_lock(&g_boot.lock);
    if (g_boot.stop_kind == STOP_NONE) {
        g_boot.stop_kind = kind;
        g_boot.stop_code = code;
        snprintf(g_boot.stop_reason, sizeof(g_boot.stop_reason), "%s", reason ? reason : "");
        const char *name = runtime_thread_current_name();
        snprintf(g_boot.stop_thread, sizeof(g_boot.stop_thread), "%s", name ? name : "host");
    }
    pthread_mutex_unlock(&g_boot.lock);
    stop_guest_threads();
}

static void on_runtime_stop(const char *reason, int code) {
    dcp_log("game boot: runtime stop (%d): %s", code, reason ? reason : "");
    const int clean = reason && (strstr(reason, "guest requested exit") || strstr(reason, "guest requested _exit"));
    record_stop(clean ? STOP_GUEST_EXIT : STOP_RUNTIME_STOP, reason, code);
}

static void on_guest_thread_fault(const char *thread_name, uint32_t trap, uint32_t error, uint64_t rip, uint64_t rsp,
                                  uint64_t rbp, uint64_t rax, uint64_t rdi) {
    pthread_mutex_lock(&g_boot.lock);
    if (g_boot.stop_kind == STOP_NONE) {
        g_boot.stop_kind = STOP_GUEST_FAULT;
        snprintf(g_boot.stop_thread, sizeof(g_boot.stop_thread), "%s", thread_name ? thread_name : "guest");
        g_boot.fault_trap = trap;
        g_boot.fault_error = error;
        g_boot.fault_rip = rip;
        g_boot.fault_rsp = rsp;
        g_boot.fault_rbp = rbp;
        g_boot.fault_rax = rax;
        g_boot.fault_rdi = rdi;
        snprintf(g_boot.stop_reason, sizeof(g_boot.stop_reason), "guest exception trap=0x%x error=0x%x on thread '%s'",
                 trap, error, g_boot.stop_thread);
    }
    pthread_mutex_unlock(&g_boot.lock);
    dcp_log("game boot: STOP guest fault on '%s' trap=0x%x error=0x%x rip=0x%" PRIx64 " rsp=0x%" PRIx64,
            thread_name ? thread_name : "guest", trap, error, rip, rsp);
    stop_guest_threads();
}

static void guest_code_invalidate(uintptr_t address, uint64_t size) { guest_cpu_invalidate_code((uint64_t)address, size); }

/* The desktop loader ends the process on every stop; here the boot thread returns to dcp_game_boot, natively from any
 * depth and under FEX only outside guest code (no jump may cross translated frames). Other threads never resume. */
void runtime_android_exit(int status) {
    if (g_boot.active) {
        char reason[96];
        snprintf(reason, sizeof(reason), "the runtime ended the game (status %d)", status);
        record_stop(status == 0 ? STOP_GUEST_EXIT : STOP_RUNTIME_STOP, reason, status);
        if (t_boot_thread && g_boot_jump_armed && (t_guest_depth == 0 || guest_cpu_backend() == GUEST_CPU_NATIVE))
            siglongjmp(g_boot_jump, 1);
        const char *name = runtime_thread_current_name();
        dcp_log("game boot: thread '%s' stays parked after the stop", name ? name : "host");
        for (;;) pause();
    }
    fflush(NULL);
    _Exit(status);
}

typedef struct {
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    int started, stop;
} Heartbeat;

/* Reserved versus resident memory in MiB: VmSize is what the guest and the driver reserve, Rss* is what is held. The
 * proportional share walks every page of the process with its memory map locked, so it is not read at every report. */
static void log_process_memory(int with_pss) {
    static const char *const kKeys[] = {"VmSize", "VmRSS", "RssAnon", "RssFile", "RssShmem"};
    uint64_t kib[5] = {0}, pss_kib = 0;
    char line[160];
    FILE *status = fopen("/proc/self/status", "r");
    if (status) {
        while (fgets(line, sizeof(line), status)) {
            for (size_t i = 0; i < 5; ++i) {
                const size_t n = strlen(kKeys[i]);
                if (strncmp(line, kKeys[i], n) == 0 && line[n] == ':') kib[i] = strtoull(line + n + 1, NULL, 10);
            }
        }
        fclose(status);
    }
    char pss[32] = "";
    FILE *rollup = with_pss ? fopen("/proc/self/smaps_rollup", "r") : NULL;
    if (rollup) {
        while (fgets(line, sizeof(line), rollup))
            if (strncmp(line, "Pss:", 4) == 0) pss_kib = strtoull(line + 4, NULL, 10);
        fclose(rollup);
        atomic_store_explicit(&g_last_pss_kib, pss_kib, memory_order_relaxed);
        snprintf(pss, sizeof(pss), ", pss %" PRIu64 " MiB", pss_kib >> 10);
    }
    dcp_log("game boot memory: reserved %" PRIu64 " MiB | resident %" PRIu64 " MiB (anon %" PRIu64 ", file %" PRIu64
            ", shmem %" PRIu64 ")%s",
            kib[0] >> 10, kib[1] >> 10, kib[2] >> 10, kib[3] >> 10, kib[4] >> 10, pss);
}

/* The end of the run logs it too; a crash leaves only these. */
static void log_performance_hints(void) {
    char hints[DCP_ADPF_DESCRIBE_SIZE];
    dcp_adpf_describe(hints, sizeof(hints));
    dcp_log("%s", hints);
}

/* Every 5 s, never per instruction or per system call. */
static void *heartbeat_main(void *arg) {
    Heartbeat *hb = (Heartbeat *)arg;
    int threads_dumped = 0;
    unsigned beats = 0;
    pthread_mutex_lock(&hb->lock);
    while (!hb->stop) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        ts.tv_sec += 5;
        pthread_cond_timedwait(&hb->cond, &hb->lock, &ts);
        if (hb->stop) break;
        pthread_mutex_unlock(&hb->lock);
        size_t created = 0, exited = 0, active = 0, opens = 0, reads = 0, missing = 0;
        uint64_t bytes = 0;
        runtime_thread_counts(&created, &exited, &active);
        runtime_file_counts(&opens, &reads, &bytes, &missing);
        char phase[128], milestone[160];
        pthread_mutex_lock(&g_boot.lock);
        snprintf(phase, sizeof(phase), "%s", g_boot.phase);
        snprintf(milestone, sizeof(milestone), "%s", g_boot.last_milestone);
        const int started = g_boot.guest_started;
        const uint64_t now = mono_ms();
        const uint64_t since_ms = now >= g_boot.milestone_ms ? now - g_boot.milestone_ms : 0;
        pthread_mutex_unlock(&g_boot.lock);
#ifdef SOS_ANDROID_GPU
        if (g_gpu_active) {
            uint64_t flips = 0, presents = 0;
            dcpgpu_frame_counts(&flips, &presents);
            DcpGpuDiagCounters gpu_c;
            dcpgpu_diag_counters(&gpu_c);
            char non_black[64];
            if (gpu_c.pixel_diag_enabled)
                snprintf(non_black, sizeof(non_black), "(guest %" PRIu64 ", final %" PRIu64 ")",
                         gpu_c.guest_non_black_samples, gpu_c.final_non_black_samples);
            else
                snprintf(non_black, sizeof(non_black), "off (pixel diagnostics disabled)");
            dcp_log("game boot heartbeat: video: %" PRIu64 " guest flips, %" PRIu64 " presented | draws=%" PRIu64
                    " shaders=%" PRIu64 " pipes=%" PRIu64 " tex=%" PRIu64 " bc=%" PRIu64 " non_black=%s",
                    flips, presents, gpu_c.draw_calls, gpu_c.shaders_translated, gpu_c.pipelines_created,
                    gpu_c.texture_uploads, gpu_c.bc_uploads, non_black);
        }
#endif
        dcp_log("game boot heartbeat: phase='%s', guest_started=%s, threads=%zu active (%zu created), files=%zu opened / "
                "%zu reads (%.1f MiB), last='%s' (%.1f s ago)",
                phase, started ? "yes" : "no", active, created, opens, reads, (double)bytes / (double)(1u << 20),
                milestone, (double)since_ms / 1000.0);
        if (++beats % 6 == 0) {
            log_process_memory(beats == 6 || beats % 60 == 0);
            guest_cpu_keep_translated(0);
        }
        if (beats == 6 || beats % 60 == 0) log_performance_hints();
        if (!threads_dumped && started && since_ms >= 15000) {
            threads_dumped = 1;
            char summary[768];
            const size_t listed = runtime_thread_dump_summary(summary, sizeof(summary));
            dcp_log("game boot threads (%zu active listed): %s", listed, summary[0] ? summary : "none");
        }
        pthread_mutex_lock(&hb->lock);
    }
    pthread_mutex_unlock(&hb->lock);
    return NULL;
}

static void heartbeat_start(Heartbeat *hb) {
    memset(hb, 0, sizeof(*hb));
    pthread_mutex_init(&hb->lock, NULL);
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&hb->cond, &attr);
    pthread_condattr_destroy(&attr);
    if (pthread_create(&hb->thread, NULL, heartbeat_main, hb) == 0) hb->started = 1;
}

static void heartbeat_stop(Heartbeat *hb) {
    if (!hb->started) return;
    pthread_mutex_lock(&hb->lock);
    hb->stop = 1;
    pthread_cond_broadcast(&hb->cond);
    pthread_mutex_unlock(&hb->lock);
    pthread_join(hb->thread, NULL);
    hb->started = 0;
}

/* A stop lets a save the game is writing finish first, for at most this long. */
#define SAVE_STOP_WAIT_MS 5000

static void *cancel_after_save(void *arg) {
    (void)arg;
    const uint64_t started = mono_ms();
    int waited = 0;
    while (runtime_savedata_writing() && mono_ms() - started < SAVE_STOP_WAIT_MS) {
        if (!waited) dcp_log("game boot: stop waits for the save in progress");
        waited = 1;
        usleep(20000);
    }
    dcp_log("game boot: save shutdown: waited %llu ms, %s", (unsigned long long)(mono_ms() - started),
            runtime_savedata_writing() ? "save still busy; stopping anyway (the previous save survives)"
                                       : "no save in progress");
    runtime_online_leave();
    record_stop(STOP_CANCELLED,
                __atomic_load_n(&g_exit_game, __ATOMIC_ACQUIRE) ? "Exit Game chosen" : "cancelled by the user", -1);
    __atomic_store_n(&g_cancel_pending, 0, __ATOMIC_RELEASE);
    return NULL;
}

int dcp_game_save_busy(void) { return runtime_savedata_writing(); }

int dcp_game_background_blocked(void) { return runtime_online_active() || runtime_savedata_writing(); }

int dcp_game_boot_request_exit(void) {
    if (__atomic_exchange_n(&g_exit_game, 1, __ATOMIC_ACQ_REL)) return 0;
    const int frozen = runtime_stall_frozen();
    __atomic_store_n(&g_exit_frozen, frozen, __ATOMIC_RELEASE);
    dcp_log("game boot: Exit Game chosen; stopping after any save in progress");
    if (frozen) dcp_log("game boot: the game was not responding when Exit Game was chosen");
    dcp_game_boot_cancel();
    return 1;
}

int dcp_game_exit_requested(void) { return __atomic_load_n(&g_exit_game, __ATOMIC_ACQUIRE); }

int dcp_game_exit_frozen(void) { return __atomic_load_n(&g_exit_frozen, __ATOMIC_ACQUIRE); }

int dcp_game_boot_stopping(void) {
    pthread_mutex_lock(&g_boot.lock);
    const int stopping = g_boot.active && g_boot.stop_kind != STOP_NONE;
    pthread_mutex_unlock(&g_boot.lock);
    return stopping || __atomic_load_n(&g_cancel_pending, __ATOMIC_ACQUIRE);
}

/* Returns at once: the wait for a save runs on its own thread, never on the caller's (the UI thread). */
void dcp_game_boot_cancel(void) {
    if (__atomic_exchange_n(&g_cancel_pending, 1, __ATOMIC_ACQ_REL)) return;
    sos_startup_overlay_closed();
    pthread_t thread;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    const int failed = pthread_create(&thread, &attr, cancel_after_save, NULL);
    pthread_attr_destroy(&attr);
    if (failed) cancel_after_save(NULL);
}

#ifdef SOS_ANDROID_GPU
/* The surface and the selected Vulkan driver come before the loader starts the video core. */
static int prepare_video(Out *o) {
    static int prepared;
    if (prepared) {
        say(o, "STOP: the video core already ran in this process; return to the launcher and boot again\n");
        return -1;
    }
    set_milestone("video core", "waiting for the game surface");
    if (!dcp_game_surface_wait(10000, &g_cancel_flag)) {
        say(o, "STOP: no game surface (the game must run in the game screen)\n");
        return -1;
    }
    set_milestone("video core", "Android surface acquired; loading the Vulkan driver");
    char error[512] = "", report[2048] = "";
    const int loaded = dcp_vulkan_driver_gipa(error, sizeof(error)) != NULL;
    dcp_vulkan_driver_describe(report, sizeof(report));
    say(o, "%s", report);
    if (!loaded) {
        say(o, "STOP: Vulkan driver: %s\n", error);
        return -1;
    }
    /* Android apps get no user environment: the launcher's Capture next start asks for one sampled start. */
    if (dcp_vulkan_driver_take_diagnostics_request()) {
        setenv("SOS_PIXEL_DIAG", "1", 1);
        say(o, "pixel diagnostics: on for this start (Capture next start); samples stall the GPU and write PNGs\n");
    }
    prepared = 1;
    g_gpu_active = 1; /* page tracking faults start while the rasterizer registers guest memory */
    return 0;
}

static void note_quad_list_route(const char *key, const char *value, void *user) {
    if (strcmp(key, "quad_list_route") != 0) return;
    const char **route = user;
    *route = strcmp(value, "geometry") == 0 ? "geometry" : strcmp(value, "triangles") == 0 ? "triangles" : NULL;
}

/* The desktop's SOS_QUAD_LIST_ROUTE: an alternative Vulkan route for quad lists, tessellation unless
 * sons_of_sparta.ini names geometry or triangles. */
static void apply_render_settings(Out *o, const char *user_dir) {
    char settings[4200];
    snprintf(settings, sizeof(settings), "%s/sons_of_sparta.ini", user_dir);
    const char *route = NULL;
    dcp_ini_visit(settings, note_quad_list_route, &route);
    if (route) {
        setenv("SOS_QUAD_LIST_ROUTE", route, 1);
        say(o, "quad lists: %s route (quad_list_route = %s in sons_of_sparta.ini, limited device testing)\n", route, route);
    } else {
        unsetenv("SOS_QUAD_LIST_ROUTE");
    }
}
#endif

/* The loader on this thread until it returns or the runtime stops it (runtime_android_exit jumps back here). */
static void run_loader(int argc, char **argv) {
    t_boot_thread = 1;
    t_guest_depth = 0;
    if (sigsetjmp(g_boot_jump, 1) == 0) {
        g_boot_jump_armed = 1;
        const int loader = sos_loader_main(argc, argv);
        record_stop(STOP_RETURNED, "the loader returned", loader);
    }
    g_boot_jump_armed = 0;
    t_boot_thread = 0;
}

static void say_summary(Out *o) {
    size_t created = 0, exited = 0, active = 0, opens = 0, reads = 0, missing = 0;
    uint64_t bytes = 0;
    runtime_thread_counts(&created, &exited, &active);
    runtime_file_counts(&opens, &reads, &bytes, &missing);
    const uint64_t now = mono_ms();
    say(o, "\n--- game boot summary ---\n");
    say(o, "boot phase: %s\n", g_boot.phase);
    say(o, "guest execution started: %s\n", g_boot.guest_started ? "yes" : "no");
    say(o, "guest threads: %zu active, %zu created, %zu exited\n", active, created, exited);
    say(o, "filesystem: %zu opened, %zu reads (%.2f MiB), %zu not found\n", opens, reads,
        (double)bytes / (double)(1u << 20), missing);
    say(o, "last milestone: %s (%.1f s ago; total %.1f s)\n", g_boot.last_milestone,
        (double)(now - g_boot.milestone_ms) / 1000.0, (double)(now - g_boot.started_ms) / 1000.0);
    switch (g_boot.stop_kind) {
    case STOP_GUEST_FAULT:
        say(o, "outcome: STOPPED at guest exception (%s)\n", g_boot.stop_reason);
        say(o, "  guest RIP 0x%" PRIx64 " rsp=0x%" PRIx64 " rbp=0x%" PRIx64 " rax=0x%" PRIx64 " rdi=0x%" PRIx64 "\n",
            g_boot.fault_rip, g_boot.fault_rsp, g_boot.fault_rbp, g_boot.fault_rax, g_boot.fault_rdi);
        break;
    case STOP_GUEST_EXIT:
        say(o, "outcome: guest exited with status %d (%s)\n", g_boot.stop_code, g_boot.stop_reason);
        break;
    case STOP_CANCELLED:
        say(o, "outcome: %s\n", dcp_game_exit_requested() ? "Exit Game" : "cancelled by user");
        break;
    default:
        say(o, "outcome: stopped (%s, code %d, thread '%s'); the session log holds the loader's STOP line\n",
            g_boot.stop_reason[0] ? g_boot.stop_reason : "unknown", g_boot.stop_code, g_boot.stop_thread);
        break;
    }
}

int dcp_game_boot(const char *game_dir, char *report, size_t report_size) {
    static char discard[1];
    Out out = {report && report_size ? report : discard, report && report_size ? report_size : 1, 0};
    Out *o = &out;
    o->buf[0] = 0;

    size_t leftover = 0;
    runtime_thread_counts(NULL, NULL, &leftover);
    if (guest_cpu_halted() && leftover) {
        say(o, "STOP: %zu guest thread(s) of the previous boot are still alive; restart the app\n", leftover);
        return -1;
    }
    if (g_loader_ran) {
        say(o, "STOP: the loader already ran in this process; return to the launcher and start the game again\n");
        return -1;
    }
    guest_cpu_halt_reset();
    g_cancel_flag = 0;
    __atomic_store_n(&g_exit_game, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_exit_frozen, 0, __ATOMIC_RELEASE);
    pthread_mutex_lock(&g_boot.lock);
    g_boot.active = 1;
    g_boot.guest_started = 0;
    g_boot.stop_kind = STOP_NONE;
    g_boot.stop_code = 0;
    g_boot.stop_reason[0] = g_boot.stop_thread[0] = 0;
    g_boot.started_ms = g_boot.milestone_ms = mono_ms();
    pthread_mutex_unlock(&g_boot.lock);

    set_milestone("validating installed build", "checking installed game files");
    char check[4096];
    const DcpGameState state = dcp_game_check(game_dir, check, sizeof(check));
    say(o, "%s", check);
    DcpGamePaths paths;
    if ((state != DCP_GAME_TARGET && state != DCP_GAME_OTHER_BUILD) || dcp_game_paths(game_dir, &paths) != 0) {
        say(o, state == DCP_GAME_STORAGE_UNAVAILABLE ? "STOP: game storage unavailable\n"
                                                     : "STOP: no valid supported build is installed\n");
        g_boot.active = 0;
        return -1;
    }
    say(o, "active game: %s (title ID %s, version %s)\n", paths.build_label, paths.title_id, paths.version);

    char error[256] = "";
    if (guest_cpu_init(error, sizeof(error)) != 0) {
        say(o, "STOP: guest CPU (%s): %s\n", guest_cpu_backend_name(), error);
        g_boot.active = 0;
        return -1;
    }
#ifdef SOS_ANDROID_GPU
    if (prepare_video(o) != 0) {
        g_boot.active = 0;
        return -1;
    }
    apply_render_settings(o, paths.user_dir);
#endif
    g_loader_ran = 1;
    char logs_dir[4096] = ".";
    const char *log_file = dcp_log_path();
    if (log_file && log_file[0]) {
        snprintf(logs_dir, sizeof(logs_dir), "%s", log_file);
        char *slash = strrchr(logs_dir, '/');
        if (slash && slash > logs_dir) *slash = 0;
    }
    char *argv[] = {"sons_of_sparta", "--sos-game", paths.boot, "--app0", paths.app0, "--user", paths.user_dir,
                    "--logs", logs_dir, (char *)(log_file && log_file[0] ? "--log" : NULL), (char *)log_file, NULL};
    const int argc = log_file && log_file[0] ? 11 : 9;
    char gpu_record[1100];
    snprintf(gpu_record, sizeof(gpu_record), "%s/gpu_runtime.txt", paths.user_dir);
    setenv("SOS_GPU_RUNTIME_RECORD", gpu_record, 1);

    runtime_set_stop_handler(on_runtime_stop);
    runtime_thread_set_fault_handler(on_guest_thread_fault);
    runtime_set_cancel_flag(&g_cancel_flag);
    runtime_memory_set_code_invalidate(guest_code_invalidate);
    Heartbeat hb;
    heartbeat_start(&hb);
    set_milestone("loader", "the desktop loader runs on the game thread");

    runtime_performance_set_device(dcp_device_state_describe);
    dcp_adpf_configure();
    dcp_adpf_register_current_thread(DCP_ADPF_TICK);
    run_loader(argc, argv);
    dcp_adpf_unregister_current_thread();

    heartbeat_stop(&hb);
    guest_cpu_keep_translated(1);
    const size_t stuck = drain_guest_threads();
    if (stuck) runtime_thread_diag_dump(); /* names them */
    char hints[DCP_ADPF_DESCRIBE_SIZE];
    dcp_adpf_describe(hints, sizeof(hints));
    dcp_adpf_shutdown();
    runtime_set_stop_handler(NULL);
    runtime_thread_set_fault_handler(NULL);
    if (!stuck) runtime_set_cancel_flag(NULL); /* armed while a thread of this boot can still wait */
    guest_cpu_thread_exit();
    say_summary(o);
    say(o, "%s\n", hints);
    if (stuck) say(o, "guest threads still running: %zu (they end with the game process)\n", stuck);
    runtime_report();
    fflush(NULL);
    pthread_mutex_lock(&g_boot.lock);
    g_boot.active = 0;
    pthread_mutex_unlock(&g_boot.lock);
    runtime_memory_set_code_invalidate(NULL);
    const int clean = !stuck && !dcp_game_exit_frozen() && (g_boot.stop_kind == STOP_GUEST_EXIT ? g_boot.stop_code == 0
                                 : g_boot.stop_kind == STOP_CANCELLED && dcp_game_exit_requested());
    return clean ? 0 : -1;
}

/* The loader's --check-imports run on the installed build: mapping, relocation and import resolution; guest code never
 * runs. The loader prints its inventory to the session log. */
int dcp_game_load_check(const char *game_dir, char *report, size_t report_size) {
    static char discard[1];
    Out out = {report && report_size ? report : discard, report && report_size ? report_size : 1, 0};
    Out *o = &out;
    o->buf[0] = 0;
    char check[4096];
    const DcpGameState state = dcp_game_check(game_dir, check, sizeof(check));
    say(o, "%s", check);
    DcpGamePaths paths;
    if ((state != DCP_GAME_TARGET && state != DCP_GAME_OTHER_BUILD) || dcp_game_paths(game_dir, &paths) != 0) {
        say(o, state == DCP_GAME_STORAGE_UNAVAILABLE ? "STOP: game storage unavailable\n"
                                                     : "STOP: no valid supported build is installed\n");
        return -1;
    }
    if (g_loader_ran) {
        say(o, "STOP: the loader already ran in this process\n");
        return -1;
    }
    char error[256] = "";
    if (guest_cpu_init(error, sizeof(error)) != 0) {
        say(o, "STOP: guest CPU (%s): %s\n", guest_cpu_backend_name(), error);
        return -1;
    }
    g_loader_ran = 1;
    pthread_mutex_lock(&g_boot.lock);
    g_boot.active = 1;
    g_boot.stop_kind = STOP_NONE;
    g_boot.stop_code = 0;
    g_boot.stop_reason[0] = g_boot.stop_thread[0] = 0;
    g_boot.started_ms = g_boot.milestone_ms = mono_ms();
    pthread_mutex_unlock(&g_boot.lock);
    set_milestone("load check", "the loader maps the build and resolves its imports");
    char *argv[] = {"sons_of_sparta", paths.boot, "--check-imports", "--cpu-only", "--app0", paths.app0, "--user",
                    paths.user_dir, NULL};
    runtime_set_stop_handler(on_runtime_stop);
    run_loader(8, argv);
    runtime_set_stop_handler(NULL);
    fflush(NULL);
    pthread_mutex_lock(&g_boot.lock);
    g_boot.active = 0;
    const int code = g_boot.stop_code;
    const StopKind kind = g_boot.stop_kind;
    pthread_mutex_unlock(&g_boot.lock);
    const int resolved = kind == STOP_GUEST_EXIT && code == 0;
    say(o, "load check (%s, %s): %s\n", paths.build_label, guest_cpu_backend_name(),
        resolved    ? "every import resolved; the loader stopped before the entry point"
        : code == 3 ? "imports missing; the session log lists them"
                    : "the loader stopped early; the session log holds its STOP line");
    return resolved ? 0 : -1;
}

/* Async-signal-safe helpers for the fault handler in jni_bridge.cpp. */
static size_t sig_append(char *out, size_t size, size_t used, const char *s) {
    while (s && *s && used + 1 < size) out[used++] = *s++;
    return used;
}

static size_t sig_append_hex(char *out, size_t size, size_t used, uint64_t value) {
    char digits[17];
    int count = 0;
    do {
        digits[count++] = "0123456789abcdef"[value & 15];
        value >>= 4;
    } while (value && count < 16);
    used = sig_append(out, size, used, "0x");
    while (count && used + 1 < size) out[used++] = digits[--count];
    return used;
}

/* The ARM64 PC inside guest code means a host function branched to a guest pointer instead of using guest_call. */
static size_t describe_host_branch_to_guest(void *context, char *out, size_t size, size_t used) {
#if defined(__aarch64__)
    if (!context) return used;
    const ucontext_t *uc = (const ucontext_t *)context;
    const uintptr_t pc = (uintptr_t)uc->uc_mcontext.pc;
    size_t n = sig_append(out, size, used, "host branch into guest code: pc ");
    n = sig_append_hex(out, size, n, pc);
    const size_t located = runtime_signal_describe_guest_address(pc, out, size, n);
    if (located == n) {
        out[used] = 0;
        return used;
    }
    n = sig_append(out, size, located, ", host caller lr ");
    n = sig_append_hex(out, size, n, uc->uc_mcontext.regs[30]);
    return sig_append(out, size, n, "\n");
#else
    (void)context;
    (void)out;
    (void)size;
    return used;
#endif
}

size_t dcp_game_boot_describe_fault(int sig, void *info, void *context, char *out, size_t size) {
    if (!out || size < 2 || !g_boot.active) return 0;
    size_t n = guest_cpu_signal_describe(sig, info, context, out, size);
    if (n == 0) n = describe_host_branch_to_guest(context, out, size, n);
    if (g_boot.phase[0]) {
        n = sig_append(out, size, n, "SOS boot phase: ");
        n = sig_append(out, size, n, g_boot.phase);
        n = sig_append(out, size, n, " | last milestone: ");
        n = sig_append(out, size, n, g_boot.last_milestone);
        n = sig_append(out, size, n, "\n");
    }
    out[n] = 0;
    return n;
}
