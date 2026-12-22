/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef DCP_DEVICE_STATE_H
#define DCP_DEVICE_STATE_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* "thermal none, GPU busy 97% (now), ..."; what cannot be read is named unavailable. `out` NULL only samples the CPU
 * clock. One thread at a time. */
void dcp_device_state_describe(char *out, size_t size);
#ifdef __cplusplus
}
#endif
#endif
