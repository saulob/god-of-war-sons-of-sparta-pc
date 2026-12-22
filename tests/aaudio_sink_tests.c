/* Headless: the Android AudioOut sink (android/native/aaudio_sink.c) built for the desktop host against a recording
 * AAudio (tests/android/host/aaudio/AAudio.h). The test plays the device: it calls the stream's data and error
 * callbacks itself. No audio device is opened. */
#include "aaudio_sink.h"

#include <aaudio/AAudio.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

struct AAudioStreamBuilderStruct {
    int32_t rate, channels;
    aaudio_format_t format;
    aaudio_performance_mode_t performance;
    aaudio_usage_t usage;
    AAudioStream_dataCallback data;
    AAudioStream_errorCallback error;
    void *user;
};

struct AAudioStreamStruct {
    struct AAudioStreamBuilderStruct asked;
    int32_t rate;
    atomic_int starts, pauses, stops, closed;
};

#define STREAMS 64
static struct AAudioStreamStruct g_streams[STREAMS];
static atomic_int g_opened;
static _Atomic aaudio_result_t g_open_result = AAUDIO_OK, g_start_result = AAUDIO_OK;
static int32_t g_device_rate = 48000;
static char g_last_log[256];
static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;

void dcp_log(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    pthread_mutex_lock(&g_log_lock);
    vsnprintf(g_last_log, sizeof(g_last_log), fmt, args);
    pthread_mutex_unlock(&g_log_lock);
    va_end(args);
}

static int log_has(const char *text) {
    pthread_mutex_lock(&g_log_lock);
    const int found = strstr(g_last_log, text) != NULL;
    pthread_mutex_unlock(&g_log_lock);
    return found;
}

aaudio_result_t AAudio_createStreamBuilder(AAudioStreamBuilder **builder) {
    *builder = calloc(1, sizeof(**builder));
    return *builder ? AAUDIO_OK : AAUDIO_ERROR_NO_MEMORY;
}
const char *AAudio_convertResultToText(aaudio_result_t result) {
    return result == AAUDIO_ERROR_DISCONNECTED ? "AAUDIO_ERROR_DISCONNECTED" : result ? "AAUDIO_ERROR" : "AAUDIO_OK";
}
void AAudioStreamBuilder_setDirection(AAudioStreamBuilder *b, aaudio_direction_t d) { (void)b, (void)d; }
void AAudioStreamBuilder_setSharingMode(AAudioStreamBuilder *b, aaudio_sharing_mode_t m) { (void)b, (void)m; }
void AAudioStreamBuilder_setPerformanceMode(AAudioStreamBuilder *b, aaudio_performance_mode_t m) { b->performance = m; }
void AAudioStreamBuilder_setSampleRate(AAudioStreamBuilder *b, int32_t rate) { b->rate = rate; }
void AAudioStreamBuilder_setChannelCount(AAudioStreamBuilder *b, int32_t channels) { b->channels = channels; }
void AAudioStreamBuilder_setFormat(AAudioStreamBuilder *b, aaudio_format_t format) { b->format = format; }
void AAudioStreamBuilder_setUsage(AAudioStreamBuilder *b, aaudio_usage_t usage) { b->usage = usage; }
void AAudioStreamBuilder_setContentType(AAudioStreamBuilder *b, aaudio_content_type_t t) { (void)b, (void)t; }
void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder *b, AAudioStream_dataCallback cb, void *user) {
    b->data = cb;
    b->user = user;
}
void AAudioStreamBuilder_setErrorCallback(AAudioStreamBuilder *b, AAudioStream_errorCallback cb, void *user) {
    b->error = cb;
    b->user = user;
}
aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder *b, AAudioStream **stream) {
    if (g_open_result != AAUDIO_OK) return g_open_result;
    const int index = atomic_fetch_add(&g_opened, 1);
    if (index >= STREAMS) return AAUDIO_ERROR_NO_MEMORY;
    AAudioStream *s = &g_streams[index];
    s->asked = *b;
    s->rate = g_device_rate;
    *stream = s;
    return AAUDIO_OK;
}
aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder *b) {
    free(b);
    return AAUDIO_OK;
}
int32_t AAudioStream_getSampleRate(AAudioStream *s) { return s->rate; }
int32_t AAudioStream_getChannelCount(AAudioStream *s) { return s->asked.channels; }
aaudio_format_t AAudioStream_getFormat(AAudioStream *s) { return s->asked.format; }
int32_t AAudioStream_getFramesPerBurst(AAudioStream *s) { (void)s; return 192; }
int32_t AAudioStream_getBufferSizeInFrames(AAudioStream *s) { (void)s; return 384; }
int32_t AAudioStream_getBufferCapacityInFrames(AAudioStream *s) { (void)s; return 1536; }
aaudio_performance_mode_t AAudioStream_getPerformanceMode(AAudioStream *s) { return s->asked.performance; }
aaudio_result_t AAudioStream_requestStart(AAudioStream *s) {
    if (g_start_result == AAUDIO_OK) atomic_fetch_add(&s->starts, 1);
    return g_start_result;
}
aaudio_result_t AAudioStream_requestPause(AAudioStream *s) {
    atomic_fetch_add(&s->pauses, 1);
    return AAUDIO_OK;
}
aaudio_result_t AAudioStream_requestStop(AAudioStream *s) {
    atomic_fetch_add(&s->stops, 1);
    return AAUDIO_OK;
}
aaudio_result_t AAudioStream_close(AAudioStream *s) {
    atomic_fetch_add(&s->closed, 1);
    return AAUDIO_OK;
}

static int checks, failures;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(x)) {                                                                                                    \
            ++failures;                                                                                                \
            printf("  [fail] line %d: %s\n", __LINE__, #x);                                                           \
        }                                                                                                              \
    } while (0)

static void sleep_ms(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    const struct timespec delay = {0, ms * 1000000L};
    nanosleep(&delay, NULL);
#endif
}

static AAudioStream *latest(void) { return &g_streams[atomic_load(&g_opened) - 1]; }

/* The device pulls `frames` stereo floats, as AAudio's callback thread would. */
static void pull(AAudioStream *s, float *out, int32_t frames) {
    s->asked.data(s, s->asked.user, out, frames);
}

static void playback_cases(void) {
    char error[192] = "";
    DcpAudioSink *sink = dcp_aaudio_open(2, 1, error, sizeof(error));
    CHECK(sink && dcp_aaudio_playing(sink));
    AAudioStream *s = latest();
    CHECK(s->asked.rate == 48000 && s->asked.channels == 2 && s->asked.format == AAUDIO_FORMAT_PCM_FLOAT &&
          s->asked.usage == AAUDIO_USAGE_GAME && s->asked.performance == AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    CHECK(atomic_load(&s->starts) == 1);

    const float frames[8] = {0.1f, -0.1f, 0.2f, -0.2f, 0.3f, -0.3f, 0.4f, -0.4f};
    dcp_aaudio_put(sink, frames, sizeof(frames));
    CHECK(dcp_aaudio_queued(sink) == sizeof(frames));
    float out[16];
    memset(out, 0x7f, sizeof(out));
    pull(s, out, 8);
    CHECK(memcmp(out, frames, sizeof(frames)) == 0);
    int silent = 1;
    for (int i = 8; i < 16; ++i) silent &= out[i] == 0.0f;
    CHECK(silent && dcp_aaudio_queued(sink) == 0);

    static float big[48000 * 2];
    for (int i = 0; i < 3; ++i) dcp_aaudio_put(sink, big, sizeof(big));
    const size_t capacity = (size_t)48000 * 500 / 1000 * 8;
    CHECK(dcp_aaudio_queued(sink) == capacity);

    dcp_aaudio_flush(sink);
    CHECK(dcp_aaudio_queued(sink) == 0);

    dcp_aaudio_put(sink, frames, sizeof(frames));
    dcp_aaudio_set_focus(0);
    memset(out, 0x7f, sizeof(out));
    pull(s, out, 4);
    silent = 1;
    for (int i = 0; i < 8; ++i) silent &= out[i] == 0.0f;
    CHECK(silent && log_has("audio focus lost"));
    dcp_aaudio_set_focus(1);
    dcp_aaudio_flush(sink);

    dcp_aaudio_set_foreground(0);
    CHECK(!dcp_aaudio_playing(sink) && atomic_load(&s->pauses) == 1);
    dcp_aaudio_put(sink, frames, sizeof(frames));
    CHECK(dcp_aaudio_queued(sink) == 0);
    dcp_aaudio_set_foreground(0);
    CHECK(atomic_load(&s->pauses) == 1);
    dcp_aaudio_set_foreground(1);
    CHECK(dcp_aaudio_playing(sink) && atomic_load(&s->starts) == 2 && dcp_aaudio_queued(sink) == 0);

    dcp_aaudio_close(sink);
    CHECK(atomic_load(&s->stops) == 1 && atomic_load(&s->closed) == 1);
    CHECK(!dcp_aaudio_playing(NULL) && dcp_aaudio_queued(NULL) == 0);
    dcp_aaudio_put(NULL, frames, sizeof(frames));
    dcp_aaudio_close(NULL);
}

static int wait_for(atomic_int *value, int at_least) {
    for (int i = 0; i < 2000 && atomic_load(value) < at_least; ++i) sleep_ms(1);
    return atomic_load(value) >= at_least;
}

static int wait_for_playing(DcpAudioSink *sink) {
    for (int i = 0; i < 5000 && !dcp_aaudio_playing(sink); ++i) sleep_ms(1);
    return dcp_aaudio_playing(sink);
}

static void disconnect_cases(void) {
    char error[192] = "";
    DcpAudioSink *sink = dcp_aaudio_open(2, 0, error, sizeof(error));
    CHECK(sink != NULL);
    AAudioStream *first = latest();
    CHECK(first->asked.format == AAUDIO_FORMAT_PCM_I16);
    const short pcm[4] = {1, 2, 3, 4};
    dcp_aaudio_put(sink, pcm, sizeof(pcm));

    const int opened = atomic_load(&g_opened);
    first->asked.error(first, first->asked.user, AAUDIO_ERROR_DISCONNECTED);
    CHECK(!dcp_aaudio_playing(sink));
    CHECK(wait_for(&g_opened, opened + 1));
    CHECK(wait_for(&first->closed, 1));
    for (int i = 0; i < 2000 && !dcp_aaudio_playing(sink); ++i) sleep_ms(1);
    AAudioStream *second = latest();
    CHECK(second != first && dcp_aaudio_playing(sink) && atomic_load(&second->starts) == 1);
    CHECK(atomic_load(&g_opened) == opened + 1 && atomic_load(&first->closed) == 1);
    CHECK(dcp_aaudio_queued(sink) == 0);
    dcp_aaudio_put(sink, pcm, sizeof(pcm));
    short out[4] = {0};
    pull(second, (float *)(void *)out, 2);
    CHECK(memcmp(out, pcm, sizeof(pcm)) == 0);

    /* The audio server restarts: the first attempt finds none, a later one succeeds. */
    g_open_result = AAUDIO_ERROR_UNAVAILABLE;
    second->asked.error(second, second->asked.user, AAUDIO_ERROR_DISCONNECTED);
    CHECK(wait_for(&second->closed, 1));
    CHECK(!dcp_aaudio_playing(sink));
    dcp_aaudio_put(sink, pcm, sizeof(pcm));
    CHECK(dcp_aaudio_queued(sink) == 0);
    g_open_result = AAUDIO_OK;
    CHECK(wait_for_playing(sink));
    AAudioStream *third = latest();
    CHECK(third != second && atomic_load(&second->closed) == 1);

    /* No output at all: the attempts end, and the next return to the foreground tries again. */
    g_open_result = AAUDIO_ERROR_UNAVAILABLE;
    third->asked.error(third, third->asked.user, AAUDIO_ERROR_DISCONNECTED);
    for (int i = 0; i < 6000 && !log_has("could not be reopened"); ++i) sleep_ms(1);
    CHECK(log_has("could not be reopened") && !dcp_aaudio_playing(sink));
    sleep_ms(50);
    dcp_aaudio_set_foreground(0);
    g_open_result = AAUDIO_OK;
    dcp_aaudio_set_foreground(1);
    CHECK(wait_for_playing(sink));

    /* A device change while paused is only seen when the stream starts again. */
    AAudioStream *fourth = latest();
    dcp_aaudio_set_foreground(0);
    g_start_result = AAUDIO_ERROR_DISCONNECTED;
    dcp_aaudio_set_foreground(1);
    CHECK(wait_for(&fourth->closed, 1));
    g_start_result = AAUDIO_OK;
    CHECK(wait_for_playing(sink) && latest() != fourth);
    dcp_aaudio_close(sink);
    CHECK(atomic_load(&second->closed) == 1 && atomic_load(&third->closed) == 1 && atomic_load(&fourth->closed) == 1);
}

static void refusal_cases(void) {
    char error[192] = "";
    CHECK(!dcp_aaudio_open(6, 1, error, sizeof(error)) && strstr(error, "6 channels"));

    g_device_rate = 44100;
    const int opened = atomic_load(&g_opened);
    CHECK(!dcp_aaudio_open(2, 1, error, sizeof(error)) && strstr(error, "44100 Hz"));
    CHECK(atomic_load(&g_opened) == opened + 1 && atomic_load(&latest()->closed) == 1);
    g_device_rate = 48000;

    g_start_result = AAUDIO_ERROR_INTERNAL;
    CHECK(!dcp_aaudio_open(1, 1, error, sizeof(error)) && strstr(error, "requestStart"));
    CHECK(atomic_load(&latest()->closed) == 1);
    g_start_result = AAUDIO_OK;

    dcp_aaudio_set_foreground(0);
    DcpAudioSink *background = dcp_aaudio_open(1, 1, error, sizeof(error));
    CHECK(background && !dcp_aaudio_playing(background) && atomic_load(&latest()->starts) == 0);
    dcp_aaudio_set_foreground(1);
    CHECK(dcp_aaudio_playing(background));
    dcp_aaudio_close(background);

    DcpAudioSink *sinks[32];
    int open = 0;
    for (; open < 32; ++open) {
        sinks[open] = dcp_aaudio_open(1, 0, error, sizeof(error));
        if (!sinks[open]) break;
    }
    CHECK(open == 32 && !dcp_aaudio_open(1, 0, error, sizeof(error)) && strstr(error, "every AAudio sink is in use"));
    dcp_aaudio_close(sinks[7]);
    DcpAudioSink *again = dcp_aaudio_open(1, 0, error, sizeof(error));
    CHECK(again == sinks[7]);
    for (int i = 0; i < open; ++i) dcp_aaudio_close(sinks[i]);
}

int main(void) {
    playback_cases();
    disconnect_cases();
    refusal_cases();
    printf("%s AAudio sink: %d checks, %d failures\n", failures ? "FAIL" : "  [ok]  ", checks, failures);
    return failures ? 1 : 0;
}
