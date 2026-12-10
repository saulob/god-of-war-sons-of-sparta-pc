#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SOS_PIT_ONLINE_STUB_BYTES 8192u

typedef enum {
    SOS_PIT_INACTIVE,
    SOS_PIT_SELECTING,
    SOS_PIT_PLAYING,
} SosPitOnlineState;

// Installs before guest execution. A negative result means that rollback failed.
int sos_pit_online_install(uint8_t *image, uint64_t size, const char *build_key, uint8_t *stubs, size_t stubs_size,
                           char *message, size_t message_size);
SosPitOnlineState sos_pit_online_state(void);

// This PC's own game, for leaving it before joining a friend's.
uint32_t sos_pit_online_title_ticks(void);      // grows while the title screen ticks
void sos_pit_online_watch_game(int on);         // samples the engine's level loading on the game thread
int sos_pit_online_loading(void);
void sos_pit_online_return_to_title(void);      // performed by the game thread's next UI update
int sos_pit_online_return_failed(void);

#ifdef __cplusplus
}
#endif
