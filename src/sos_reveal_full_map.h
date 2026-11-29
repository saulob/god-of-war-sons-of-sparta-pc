#ifndef SOS_REVEAL_FULL_MAP_H
#define SOS_REVEAL_FULL_MAP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Applies the verified edits while the loader still owns the writable image. */
const char *sos_reveal_full_map_apply(uint8_t *image, uint64_t size, const char *build, int enabled);

#ifdef __cplusplus
}
#endif

#endif
