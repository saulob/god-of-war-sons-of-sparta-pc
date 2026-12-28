#ifndef SOS_RUNTIME_H
#define SOS_RUNTIME_H
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include "compat_win.h"
/* No signals on Windows: the exception handler resumes the thread in sos_longjmp
 * (gpu/shim/dcp_toggles.h uses the same buffer type). */
typedef sos_jmp_buf sigjmp_buf;
#define sigsetjmp(buffer, save) sos_setjmp(buffer)
#else
#include <setjmp.h>
#endif
#ifdef __cplusplus
extern "C" {
#endif
/* Recovery point for speculative guest memory reads on this thread (probe.c fault handler). */
extern __thread sigjmp_buf *runtime_fault_recover;
#if defined(__x86_64__) || defined(_M_X64)
#define ABI __attribute__((sysv_abi))
#else
/* ARM64 hosts run guest code on FEXCore, which converts SysV arguments at its veneers. */
#define ABI
#endif
typedef void (ABI *GuestCallback)(void);
/* Android: a fatal guest condition stops the boot (the worker returns to the launcher) instead of ending the process. */
typedef void (*RuntimeStopHandler)(const char *reason, int code);
typedef void (*RuntimeGuestFaultHandler)(const char *thread_name, uint32_t trap, uint32_t error, uint64_t rip,
                                         uint64_t rsp, uint64_t rbp, uint64_t rax, uint64_t rdi);
void runtime_set_stop_handler(RuntimeStopHandler handler);
/* 0 without a stop handler (desktop: the caller ends the process as before). */
int runtime_stop(const char *reason, int code);
void runtime_set_cancel_flag(const volatile int *flag);
int runtime_is_cancelled(void);
void runtime_thread_counts(size_t *created_out, size_t *exited_out, size_t *active_out);
size_t runtime_thread_dump_summary(char *out, size_t size);
void runtime_thread_set_fault_handler(RuntimeGuestFaultHandler handler);
void runtime_file_counts(size_t *opens_out, size_t *reads_out, uint64_t *bytes_read_out, size_t *missing_out);
/* The largest top in [low, high], low + k * step or high itself, for which fits(top) holds, assuming fits is
 * monotonic; 0 when fits(low) is false. */
uint64_t runtime_user_top_search(uint64_t low, uint64_t high, uint64_t step, int (*fits)(uint64_t top, void *ctx), void *ctx);
/* End of the guest range this host reserved (the PS4 user range end unless the address space is narrower). */
uint64_t runtime_memory_user_top(void);
/* Called when guest mappings are unmapped or re-protected (FEX translation invalidation). */
void runtime_memory_set_code_invalidate(void (*invalidate)(uintptr_t address, uint64_t size));
#if defined(_WIN32) && !defined(__cplusplus)
/* Normal output is buffered to a complete line per thread, so reports made of several calls stay together. */
int runtime_log_printf(const char *format, ...) __attribute__((format(__printf__, 1, 2)));
#define printf runtime_log_printf
#endif
void runtime_log_exit_request(const char *api, int status, uintptr_t caller);
/* Ends the process without atexit handlers or C++ static destructors: those would tear down the video core under the
 * window, GPU, audio and guest threads, which keep running. */
#ifdef __ANDROID__
/* The Android game process outlives a stop: the boot returns its report to the game screen (android/native/game_boot.c). */
__attribute__((noreturn)) void runtime_android_exit(int status);
#endif
static inline __attribute__((noreturn)) void runtime_exit(int status) {
    runtime_log_exit_request("runtime_exit",status,(uintptr_t)__builtin_return_address(0));
    fflush(NULL);
#ifdef __ANDROID__
    runtime_android_exit(status);
#endif
    _Exit(status);
}
void runtime_start(uint64_t capabilities);
void runtime_set_guest_image(const void *base, uint64_t size);
uintptr_t runtime_resolve(const char *name, int is_data);
void runtime_report(void);
void runtime_finalize(void *dso);
uintptr_t runtime_mutex_resolve(const char *name);
void runtime_mutex_report(void);
uintptr_t runtime_memory_resolve(const char *name);
void runtime_memory_report(void);
int runtime_memory_is_mapped(uintptr_t address, uint64_t size);
/* Windows: commits the guest page holding `address` on its first use; 1 when the access (0 read, 1 write, 8 execute,
 * as the access violation reports it) can be retried. */
int runtime_memory_commit_fault(uintptr_t address, int access);
/* Windows: 1 when `address` faulted inside a partial map/unmap of its view and the access can be retried. */
int runtime_memory_wait_carve(uintptr_t address);
const char *runtime_import_name(const char *name);
uintptr_t runtime_rwlock_resolve(const char *name);
void runtime_rwlock_report(void);
void runtime_set_libc_tls(const void *data, uint64_t filesz, uint64_t memsz);
void runtime_set_module_tls(uint64_t module, const void *data, uint64_t filesz, uint64_t memsz);
uint64_t runtime_add_module_tls(const void *data, uint64_t filesz, uint64_t memsz, uint64_t align);
void runtime_remove_module_tls(uint64_t module);
void *runtime_module_tls_addr(uint64_t module, uint64_t offset);
void runtime_module_tls_release(void);
uint64_t runtime_tls_generation(void);
void runtime_set_procparam(void *param);
void **runtime_application_heap_api(void);
uintptr_t runtime_thread_resolve(const char *name);
void runtime_thread_report(void);
void runtime_set_main_tls(const void *data, uint64_t filesz, uint64_t memsz, uint64_t align);
void runtime_thread_attach_main(void);
uintptr_t runtime_thread_stack_end(void);
void runtime_set_feature_report(void (*report)(void));
/* `down`: which of player 1's controls hold the Skip Dialogue button in this game read, also while `blocked`. */
enum { RUNTIME_SKIP_FROM_KEYBOARD = 1, RUNTIME_SKIP_FROM_GAMEPAD = 2, RUNTIME_SKIP_FROM_SCREEN = 4 };
void runtime_pad_set_skip_dialogue_observer(void (*observer)(int down, int blocked, uint64_t source));
#ifndef _WIN32
/* Calls a guest entry on [stack, stack+size); the calling thread's guest stack bounds are that range while it runs. */
void *runtime_thread_enter_on_stack(void *entry, void *arg0, void *arg1, void *stack, size_t size);
#endif
uint32_t runtime_thread_tcb_offset(void);
uint32_t runtime_thread_thread_offset(void);
void runtime_thread_reserve_tls(void);
int32_t *runtime_errno(void);
int runtime_thread_cancel_pending(void);
/* 1 when a cancellation was scheduled and the caller must return at once (FEX; natively the thread exits). */
int runtime_thread_test_cancel(const char *point);
int runtime_thread_wait_enter(void (*wake)(void *, void *), void *first, void *second);
int runtime_thread_wait_begin(const char *point, void (*wake)(void *, void *), void *first, void *second);
void runtime_thread_wait_end(void);
void runtime_thread_sleep_ns(uint64_t ns);
void runtime_thread_wake_condition(void *cond, void *mutex);
/* SOS_BOOT_DIAGNOSTIC: the calling thread's current blocking wait (NULL ends it); `point` must be a literal. */
void runtime_thread_track_waits(int enabled);
int runtime_thread_tracking_waits(void);
void runtime_thread_note_wait(const char *point, uintptr_t object);
/* DEBUG_SAULO: the same with the object's name (copied), what the wait needs and what the object had. */
void runtime_thread_note_wait_on(const char *point, uintptr_t object, const char *name, uint64_t need, uint64_t have);
typedef struct {
    const char *point;
    uintptr_t object, stack;
    uint64_t since_ms, need, have;
    char name[32];
} RuntimeWaitNote;
/* Around a signal handler, whose own waits replace the interrupted one's note. */
void runtime_thread_save_wait(RuntimeWaitNote *out);
void runtime_thread_restore_wait(const RuntimeWaitNote *saved);
/* DEBUG_SAULO: the name of the thread with this id into `out`; 0 when there is none or the registry stays busy. */
int runtime_thread_name_by_id(int32_t id, char *out, size_t size);
/* `guest_address`: where runtime_thread_locate found it since; 0 outside translated guest code. */
uint64_t runtime_thread_host_calls(int32_t id, uintptr_t *guest_address);
void runtime_thread_locate(int32_t id);
void runtime_thread_diag_dump(void);
void runtime_sema_diag_dump(void);
void runtime_signal_diag_dump(void);
/* Interrupts a guest thread (its pthread_t) so that its GuestCpuActivity.rip is current; nothing on native execution. */
void runtime_signal_interrupt(void *native);
/* DEBUG_SAULO: a thread a stall report lists, with the stack words above its wait or last host call copied. In this
 * order: the guest main thread, threads that have not taken a signal, threads in guest code, threads inside a signal
 * handler, other threads in a tracked wait for at least min_ms. */
typedef struct {
    char name[32];
    const char *point; /* NULL: not in a tracked wait */
    uintptr_t object;
    uint64_t waited_ms;
    uintptr_t stack_address;
    size_t stack_words;
    const char *no_stack; /* why stack_words is 0 */
    char object_name[32];
    uint64_t need, have;
    char signals[64];
    int32_t id;
    uint64_t host_calls; /* 0: not known on this backend; the rest is about the last one */
    uint64_t host_caller;
    const char *host_call;
    int in_host_call;
} RuntimeWaitingThread;
size_t runtime_thread_waiting(RuntimeWaitingThread *rows, size_t max_rows, uint64_t min_ms, uintptr_t *words,
                              size_t words_per_row);
int runtime_thread_note_fault_begin(uintptr_t rip, uintptr_t rsp);
void runtime_thread_note_fault_end(int began);
/* Where the red-zone analysis is kept between runs (none: always analyzed). */
void runtime_redzone_set_cache(const char *directory);
/* Guest bytes whose value may differ between runs of the same build (relocated addresses, the TCB slot, option
 * values), set before runtime_redzone_install. */
void runtime_redzone_add_volatile(uint64_t offset, uint64_t length);
/* Image offsets past the image's end that guest jumps may target as the image's own code (the CPU compatibility
 * stubs), set before runtime_redzone_install. */
void runtime_redzone_allow_branches(uint64_t begin, uint64_t end);
uint64_t runtime_redzone_install(unsigned char *image, uint64_t size, const uint64_t *segments, uint64_t count);
void runtime_redzone_after_fault(void *context);
int runtime_redzone_site(uintptr_t rip, uint64_t *site);
/* The start of the guest function holding image offset `offset`, from the red-zone analysis. */
int runtime_redzone_function(uint64_t offset, uint64_t *begin);
/* 1 when `rip` is in a guest function that keeps data below rsp, or in a stub: writing below rsp there loses it. */
int runtime_redzone_in_use(uintptr_t rip);
uintptr_t runtime_sema_resolve(const char *name);
uintptr_t runtime_fiber_resolve(const char *name);
void runtime_fiber_report(void);
uintptr_t runtime_audio_resolve(const char *name);
void runtime_audio_report(void);
/* AudioOut for the runtime's other audio libraries: the paced SDL3 path the game's own ports use, at 48 kHz. */
int32_t runtime_audio_out_init(void);
int32_t runtime_audio_out_open(int32_t type, uint32_t frames, uint32_t param);
int32_t runtime_audio_out_output(int32_t handle, const void *data);
int32_t runtime_audio_out_close(int32_t handle);
/* Online guest: the host's game audio replaces the local game's. The viewer plays 48 kHz stereo s16 chunks on its own device stream and
 * mutes the game's ports (which keep their cadence, so the game's audio thread never stalls). */
void runtime_audio_viewer_open(void);
void runtime_audio_viewer_close(void);
void runtime_audio_viewer_put(const int16_t *stereo, uint32_t frames);
uintptr_t runtime_audio3d_resolve(const char *name);
void runtime_audio3d_report(void);
uintptr_t runtime_ajm_resolve(const char *name);
void runtime_ajm_report(void);
uintptr_t runtime_json_resolve(const char *name);
void runtime_json_report(void);
uintptr_t runtime_sos_resolve(const char *name);
uintptr_t runtime_extra_resolve(const char *name);
uintptr_t runtime_umtx_resolve(const char *name);
void runtime_umtx_cancel_all(void); /* wakes every umtx and POSIX semaphore wait after a cooperative stop */
uintptr_t runtime_module_resolve(const char *name);
int32_t runtime_module_register_linked(const char *path, const void *base, uint64_t size, uint64_t image_offset);
int32_t runtime_module_register_main(const char *path, const void *base, uint64_t size);
void runtime_module_linked_started(uint64_t image_offset, int32_t result);
ABI int32_t runtime_module_load_start(const char *path, uint64_t args, void *argp, uint32_t flags, void *opt, int32_t *result);
ABI int32_t runtime_module_dlsym(int32_t handle, const char *name, void **out);
int runtime_module_describe_address(uintptr_t address, char *out, size_t size);
/* Lock-free: address lies in a PRX loaded at run time. */
int runtime_module_in_loaded_code(uintptr_t address);
void runtime_symbol_to_nid(const char *symbol, char out[12]);
void runtime_describe_guest_address(uintptr_t address, char *out, size_t size);
/* Async-signal-safe: appends " (module+0xRVA)" or " (guest image+0xOFFSET)" at out+used; returns the new length. */
size_t runtime_signal_describe_guest_address(uintptr_t address, char *out, size_t size, size_t used);
int runtime_module_signal_locate(uintptr_t address, const char **path, uint64_t *offset, uint64_t *image_offset,
                                 int *linked);
/* Symbolic name of a PS4 libc debug-stop code (sceKernelDebugRaiseException), "unknown" otherwise. */
const char *runtime_debug_stop_name(uint32_t code);
const char *runtime_module_operation(void);
void runtime_sos_set_neo_mode(int on);
/* Direct memory on top of the retail pool, for the larger GPU heap of a larger render target; before the first query. */
void runtime_memory_set_direct_extra(uint64_t bytes);
void runtime_reset_process_clock(void);
uint64_t runtime_monotonic_ms(void);
/* The last guest memory maps and unmaps as "Runtime: memory op" lines; a range holding `focus` is marked. */
size_t runtime_memory_recent(char *out, size_t size, uintptr_t focus);
void runtime_set_language(int ps4_language);
void runtime_user_login(int player);
int runtime_user_player(int32_t user);
uintptr_t runtime_font_resolve(const char *name);
/* The accented letters composed into the font atlas, `cell` pixels square; the data must outlive the process's fonts. */
uintptr_t runtime_eventflag_resolve(const char *name);
/* The sons_of_sparta.ini whose keyboard bindings the pad reads, once, at the first sample. */
void runtime_pad_set_settings(const char *settings_file);
/* 1 when the slot is Player 1 or has a live gamepad; 0 for a slot the game may drive with AI. */
int runtime_pad_slot_human(int slot);
uintptr_t runtime_pad_resolve(const char *name);
void runtime_pad_report(void);
uintptr_t runtime_move_resolve(const char *name);
void runtime_move_report(void);
void runtime_sema_report(void);
unsigned runtime_sema_waiters(uint32_t id);
uintptr_t runtime_time_resolve(const char *name);
void runtime_content_configure(const uint32_t values[5]);
uintptr_t runtime_content_resolve(const char *name);
void runtime_content_report(void);
typedef struct { const char *name; void *function; } RuntimeExport;
#define RUNTIME_LOOKUP(table, nid) runtime_lookup(table, sizeof(table)/sizeof(*(table)), nid)
const char *runtime_symbol(const char *nid);
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid);
uintptr_t runtime_kernel_resolve(const char *name);
uintptr_t runtime_posix_socket_resolve(const char *name);
int64_t runtime_socket_close_file(int fd);
int64_t runtime_socket_read_file(int fd, void *buffer, uint64_t size);
int64_t runtime_socket_write_file(int fd, const void *buffer, uint64_t size);
int64_t runtime_socket_fcntl_file(int fd, int command, intptr_t argument);
uintptr_t runtime_file_resolve(const char *name);
uintptr_t runtime_services_resolve(const char *name);
uintptr_t runtime_users_resolve(const char *name);
/* 1 once the game polled sceUserServiceGetEvent: its user manager knows the initial user. */
int runtime_user_events_polled(void);
/* Queues one SceSystemServiceEvent (eventType @0, data @4; at most 0xc0 bytes) for sceSystemServiceReceiveEvent; 0 when
 * the queue is full. */
int runtime_system_event_push(const void *event, size_t size);
/* The pad state the online layer needs: the same ScePadData fields the game reads, without the private layout. */
typedef struct {
    uint32_t buttons;
    uint8_t left_x, left_y, right_x, right_y, l2, r2, connected;
} RuntimePadState;
/* One player's current state, for the online service to send to the other PC. */
void runtime_pad_sample(int player, RuntimePadState *out);
/* The remote player's state, as decoded from the friend's datagrams; neutral while stale or disconnected. */
void runtime_pad_set_remote(int player, const RuntimePadState *state, int connected);
/* Online guest: the host's game is shown, so the game on this PC reads neutral pads. runtime_pad_sample still reads the
 * physical pad, which goes to the host's second player. */
void runtime_pad_set_viewer(int on);
int runtime_pad_remote_ready(void);
/* 1 when a physical gamepad occupies the second player's slot (local co-op), whatever online play says. */
int runtime_pad_physical_second(void);
/* Swallows the given PS4 buttons for `milliseconds` so the press that opened an overlay never reaches the game. */
void runtime_pad_suppress(uint32_t buttons, unsigned milliseconds);

/* Online play for this process (runtime_online.cpp): reads the settings, the profile's online identity and the game
 * build ("CUSA57767-1.00"; NULL for an unknown build, which stays offline), then starts the lobby link and the
 * gameplay socket. Before the imports are bound. */
void runtime_online_configure(const char *settings_file, const char *user_dir, const char *build);
int runtime_online_active(void);
/* The effective Online play setting, even while the service is connecting or unreachable. */
int runtime_online_play_enabled(void);
int runtime_online_viewing(void);
int runtime_online_saves_held(void);
/* The process is ending: the session and the lobby link are left cleanly (a second at most), so the friend sees the
 * player go at once instead of after the lobby's grace period. */
void runtime_online_leave(void);
/* 1 while the lobby link is signed in. */
int runtime_online_status(void);
/* The game's NP imports stay offline: the Pit co-op uses its own lobby and transport. */
uintptr_t runtime_online_resolve(const char *name);
/* Once per presented frame: lobby messages, presence, invitations and the peer path. */
void runtime_online_pump(void);
/* The initial user signed in as `online_id` (16 characters at most), the network connected at `ip` (host byte
 * order). Off: runtime_np_resolve answers nothing and runtime_services.c keeps the offline behaviour. */
void runtime_np_configure(int enabled, uint64_t account, const char *online_id, uint32_t ip);
int runtime_np_enabled(void);
/* Called at the end of every sceNpCheckCallback while online play is on. */
void runtime_np_set_pump(void (*pump)(void));
/* The game was told its user signed in. */
int runtime_np_signed_in(void);
uintptr_t runtime_np_resolve(const char *name);
/* libSceNpToolkit2 imports of UnityNpToolkit2.prx, resolved regardless of online play; names are "NID#libSceNpToolkit2". */
uintptr_t runtime_np_toolkit2_resolve(const char *name);
const char *runtime_np_toolkit2_symbol(const char *name);
void runtime_np_toolkit2_reset(void);
void runtime_file_report(void);
void runtime_file_configure(const char *app0, const char *user);
int runtime_file_mount(const char *guest, const char *host);
int runtime_file_mount_read_only(const char *guest, const char *host);
int runtime_file_is_open(int fd);
void runtime_file_unmount(const char *guest);
typedef struct {
    uint64_t offset, size;
    const void *data;
} RuntimeFilePatch;
/* The guest sees `guest` as `length` bytes: the host file, zeros past its end, and the patches on top. The patches'
 * data is borrowed and must outlive the process. Before the guest starts only. A path registered again with the same
 * length gets the new patches on top of the earlier ones. -1 with nothing registered when the table is full, the path
 * already has an overlay of another length or a patch falls outside `length`. */
int runtime_file_overlay(const char *guest, uint64_t length, const RuntimeFilePatch *patches, size_t count);
/* The guest sees the file at `guest` (/app0/Media/resources.assets) as the host file `host`: that exact path only, before the
 * guest starts. -1 when the table is full or a path does not fit. */
int runtime_file_alias(const char *guest, const char *host);
int runtime_file_translate(const char *guest, char *out, size_t size);
int64_t runtime_file_open(const char *path, int flags, int mode);
int64_t runtime_file_close(int fd);
int64_t runtime_file_read(int fd, void *buffer, uint64_t size);
int64_t runtime_file_pread(int fd, void *buffer, uint64_t size, int64_t offset);
/* Called after every successful read with the guest path, the file offset and the size (Discord presence). It runs on
 * the reading thread and must not block. */
void runtime_file_set_read_observer(void (*observe)(const char *guest, uint64_t offset, uint64_t size));
int64_t runtime_file_write(int fd, const void *buffer, uint64_t size);
int64_t runtime_file_lseek(int fd, int64_t offset, int whence);
int64_t runtime_file_stat(const char *path, void *guest_stat);
int64_t runtime_file_fstat(int fd, void *guest_stat);
int64_t runtime_file_getdents(int fd, char *buffer, uint64_t size, int64_t *base);
void runtime_thread_keys_cleanup(void);
/* Guest-visible errno values are FreeBSD's. */
int32_t runtime_guest_errno(int host_errno);
void *runtime_low_map(size_t size, int prot);
#ifndef _WIN32
/* Stacks below 1 TiB with a guard page at the bottom; released stacks are reused. */
void *runtime_stack_acquire(size_t size);
void runtime_stack_release(void *stack, size_t size);
#endif
/* Reserves the PS4 user address range (Windows: as a placeholder). A Linux host whose address space ends below it
 * (39-bit ARM64 kernels) gets the largest reservable lower part instead; guest mappings above that fail. */
void runtime_memory_reserve(void);
/* Creates the guest memory pool and commits a first page; nonzero when that fails. */
int runtime_memory_prepare(void);
uintptr_t runtime_rtc_resolve(const char *name);
const char *runtime_file_user_dir(void);
void runtime_savedata_configure(const char *title);
uintptr_t runtime_savedata_resolve(const char *name);
void runtime_savedata_report(void);
/* A container was mounted (existed: it held a save before; path: its save folder) or is about to be committed by an unmount
 * (path: the work copy about to replace it, called under the save lock). */
enum { RUNTIME_SAVEDATA_MOUNTED, RUNTIME_SAVEDATA_WRITING };
typedef void (*RuntimeSavedataObserver)(const char *title, const char *dir, int event, int existed, const char *path);
void runtime_savedata_set_observer(RuntimeSavedataObserver observer);
/* While held() is true no save of this PC is written: a guest plays another PC's game. */
void runtime_savedata_set_write_gate(int (*held)(void));
/* 1 while a save is mounted for writing: holding saves now would discard it at unmount. */
int runtime_savedata_writing(void);
/* OrbisSaveDataParam (1328 bytes) of a save directory of the current title. */
#define RUNTIME_SAVE_PARAM_SIZE 1328
int runtime_savedata_param(int32_t user, const char *dir, void *param);
int runtime_savedata_icon(int32_t user, const char *dir, char *out, size_t size);
void runtime_thread_attach_host(const char *name);
/* On the attached host thread once it no longer runs guest code: releases its TLS and guest CPU state; once only. */
void runtime_thread_detach_host(void);
/* Host threads attached now, released since start, and registry records held for them. */
void runtime_thread_host_counts(size_t *live, size_t *released, size_t *records);
int32_t runtime_thread_id_current(void);
const char *runtime_thread_current_name(void);
void runtime_history_note(const char *api, const char *library, uintptr_t caller);
void runtime_history_dump(void);
/* Name of a guest thread handle, or NULL when it is not a live thread. */
const char *runtime_thread_name(void *handle);
uint64_t runtime_memory_flexible_available(void);
/* Bytes of direct and flexible memory the game holds now. */
void runtime_memory_usage(uint64_t *direct, uint64_t *flexible);
/* Guest signal state of one thread (FreeBSD sigset layout: bit sig-1 of 128). Accessed atomically. */
typedef struct RuntimeThreadSignals {
    uint32_t mask[4];
    uint32_t pending[128];
    uint32_t wait_set[4];
    void *alt_stack;
    uint64_t alt_size;
    uint32_t alt_flags;
    int in_sigwait, in_sigsuspend, suspend_interrupted;
    int handling; /* the signal whose handler runs */
    uint64_t raised_ms, handling_ms;
} RuntimeThreadSignals;
/* NULL handle: the calling thread. NULL result: not a live guest thread. */
RuntimeThreadSignals *runtime_thread_signals(void *handle);
/* The calling thread's, without giving a host thread a guest record: NULL when it has none. */
RuntimeThreadSignals *runtime_thread_own_signals(void);
void *runtime_thread_native_handle(void *handle);
uintptr_t runtime_signal_resolve(const char *name);
/* Delivers signals queued for the calling thread before it was able to receive them. */
void runtime_signal_deliver_pending(void);
/* 1 when the calling thread has a pending signal it does not block. */
int runtime_signal_deliverable(void);
/* Wakes the runtime wait `handle` is blocked in, if any, so it reaches its signal delivery point. */
void runtime_thread_kick(void *handle);
void runtime_thread_signal_scan(int (*visit)(RuntimeThreadSignals *, void *native));
/* 1 when `address` is guest code: the linked image, a loaded guest module or a relocated red-zone stub. Lock-free. */
int runtime_is_guest_code(uintptr_t address);
int runtime_module_contains(uintptr_t address);
int runtime_redzone_contains(uintptr_t address);
#ifdef __cplusplus
}
#endif
#endif
