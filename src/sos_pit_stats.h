#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SOS_PIT_STATS_STUB_BYTES 8192u

/* The Pit run lifecycle hooks of the Leaderboards (src/sos_pit_stats_sites.h). Installs before guest execution; they only
 * read the game's own run state and hand it to pit_telemetry.c. A negative result means that rollback failed. */
int sos_pit_stats_install(uint8_t *image, uint64_t size, const char *build_key, uint8_t *stubs, size_t stubs_size,
                          char *message, size_t message_size);
/* 1 while the game is in Pit mode; -1 when the hooks are not installed. Any thread. */
int sos_pit_stats_in_pit(void);

#ifdef __cplusplus
}
#endif
