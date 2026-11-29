#ifndef SOS_REVEAL_MAP_POINTS_H
#define SOS_REVEAL_MAP_POINTS_H

#include "sos_cheat_patch.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SOS_REVEAL_MAP_POINT_STUB_BYTES (5u * SOS_CHEAT_STUB_SIZE)

const char *sos_reveal_map_points_install(uint8_t *image, uint64_t size, const char *build, uint8_t *stubs, size_t capacity);

#ifdef __cplusplus
}
#endif

#endif
