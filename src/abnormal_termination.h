/* The log line of sceSystemServiceReportAbnormalTermination. Unity reports one for every allocation its graphics heap
 * refuses and goes on without that memory, so the line names that caller. */
#ifndef SOS_ABNORMAL_TERMINATION_H
#define SOS_ABNORMAL_TERMINATION_H

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>

/* Where the graphics heap's report returns, in the executable of 1.00 and of 1.01. */
#define SOS_GRAPHICS_HEAP_REPORT 0x14180e8u
#define SOS_ABNORMAL_TERMINATION_LINES 16u

/* `report` counts from 1. Returns 0 past the last line; nothing is written then. */
static inline int sos_abnormal_termination_line(char *out, size_t size, int32_t reason, unsigned report, uint64_t image_offset,
                                                const char *caller, uint64_t direct_bytes) {
    if (report > SOS_ABNORMAL_TERMINATION_LINES) return 0;
    snprintf(out, size, "abnormal termination reported (%" PRId32 ") by %s, direct memory in use %" PRIu64 " MiB%s%s", reason, caller,
             direct_bytes >> 20, image_offset == SOS_GRAPHICS_HEAP_REPORT ? ": the game's graphics heap is full" : "",
             report == SOS_ABNORMAL_TERMINATION_LINES ? "; later reports are not listed" : "");
    return 1;
}

#endif
