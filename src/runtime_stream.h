// The host's game stream as the runtime sees it: seat 0 sends its own game's picture and sound, the guest shows them and
// sends its pad. Implemented beside the renderer (gpu/shim/dcp_stream.cpp); the session code in runtime_online.cpp owns the
// start, the stop and the socket.
#ifndef SOS_RUNTIME_STREAM_H
#define SOS_RUNTIME_STREAM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RUNTIME_STREAM_IDLE,
    RUNTIME_STREAM_CONNECTING,
    RUNTIME_STREAM_LIVE,
    RUNTIME_STREAM_FAILED,
} RuntimeStreamState;

/* 1 when the datagram left, 0 when the socket refused it. */
typedef int (*RuntimeStreamSend)(void *user, const uint8_t *data, size_t size);
/* The next stream datagram (never anything else) or 0; never blocks. */
typedef size_t (*RuntimeStreamReceive)(void *user, uint8_t *buffer, size_t capacity);

/* Host: starts once the guest's path is a direct one. The first frame goes out when the guest says hello. */
int runtime_stream_host_start(uint32_t session, RuntimeStreamSend send, void *user);
void runtime_stream_host_stop(void);
void runtime_stream_host_packet(const uint8_t *data, size_t size);
RuntimeStreamState runtime_stream_host_state(void);

/* Guest: shows the host's picture as soon as the first one decodes. */
int runtime_stream_guest_start(uint32_t session, RuntimeStreamSend send, RuntimeStreamReceive receive, void *user);
void runtime_stream_guest_stop(void);
RuntimeStreamState runtime_stream_guest_state(void);
/* Why the stream failed, empty otherwise. */
void runtime_stream_failure(char *out, size_t size);

/* The game's own output, from runtime_audio.c: interleaved stereo s16 at 48 kHz. `music` is any port but the main one. */
int runtime_stream_audio_wanted(void);
void runtime_stream_audio(int music, const int16_t *stereo, uint32_t frames);

#ifdef __cplusplus
}
#endif

#endif
