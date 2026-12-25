/* DEBUG_SAULO: temporary report of a guest frame stall (SOS-8RNBA6). */
#ifndef RUNTIME_STALL_H
#define RUNTIME_STALL_H
#include <stddef.h>
#include <stdint.h>

#include "guest_cpu.h"
#include "runtime.h"
#include "startup_profile.h"

#define SOS_STALL_FIRST_MS 3000u
#define SOS_STALL_SECOND_MS 20000u
#define SOS_STALL_FROZEN_MS 10000u
#define SOS_STALL_MAX_REPORTS 6u

typedef enum { SOS_STALL_NONE, SOS_STALL_REPORT, SOS_STALL_RESUMED, SOS_STALL_UNRESOLVED } SosStallAction;

typedef struct {
    uint64_t count, advanced_ms, since_ms;
    unsigned episode_reports, reports;
    int active;
    int frozen; /* stopped for SOS_STALL_FROZEN_MS, until the next advance: hiding the game does not clear it */
} SosStallTracker;

/* A counter (guest flips, presents) that stops for SOS_STALL_FIRST_MS after its first advance starts an episode (report);
 * a long one is reported once more at SOS_STALL_SECOND_MS; the next advance ends it (resumed), and so does an excused
 * sample with no advance (unresolved: the game was hidden or is closing). At most SOS_STALL_MAX_REPORTS reports per
 * tracker and session. */
SosStallAction sos_stall_update(SosStallTracker *tracker, uint64_t now_ms, uint64_t count, int excused);

/* Reads the 7 bytes before a candidate return address into `before`; 0 when the address is not readable guest code. */
typedef int (*SosStallCodeReader)(uintptr_t address, unsigned char before[7]);

/* Stack words that are guest return addresses: readable guest code right after a call instruction. Consecutive repeats
 * are dropped. */
size_t sos_stall_return_addresses(const uintptr_t *words, size_t count, SosStallCodeReader read, uintptr_t *out,
                                  size_t max);
int sos_stall_follows_call(const unsigned char *after_call);

/* One report: VideoOut/GPU stages, every thread's wait, the guest frames of the threads that matter most, semaphores with
 * waiters and the recent PS4 calls. */
void sos_stall_report(uint64_t stopped_ms, uint64_t flips);
/* What a listed thread is doing, given the host calls it made and where it was found since the row was taken. */
void sos_stall_describe_thread(const RuntimeWaitingThread *row, uint64_t calls_since, uintptr_t guest_address, unsigned since_ms,
                               char *out, size_t size);

typedef struct { SosCostSnapshot costs; GuestCpuStats cpu; } SosStallSample;
/* What the guest main thread did between two samples and the resulting cause of the stall, in one line. */
void sos_stall_describe_cause(const SosStallSample *from, const SosStallSample *to, char *out, size_t size);

/* On the guest main thread, before it enters the guest. */
void runtime_stall_watch_start(void);
/* 1 from SOS_STALL_FROZEN_MS without a guest flip until the next one. */
int runtime_stall_frozen(void);
#endif
