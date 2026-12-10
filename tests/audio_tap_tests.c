/* The game's own audio ports as the host's game stream hears them: main and music ports only, after their volume, as stereo
 * s16 (mono duplicated, 7.1 folded), one tap call per output period; the viewer mute and the viewer calls without a device.
 * SOS_AUDIO=none keeps every port on its clock and opens no audio device. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "runtime_stream.h"

#include <stdarg.h>
void compat_sleep_ns(uint64_t ns) { (void)ns; }
FILE *sos_stderr_stream(void) { return __acrt_iob_func(2); }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid) {
    for (size_t i = 0; i < count; ++i) if (!strcmp(table[i].name, nid)) return (uintptr_t)table[i].function;
    return 0;
}
int runtime_log_printf(const char *format, ...) {
    va_list args;
    va_start(args, format);
    const int n = vprintf(format, args);
    va_end(args);
    return n;
}
void sos_startup_milestone(const char *format, ...) { (void)format; }
void sos_checkpoint(const char *format, ...) { (void)format; }

static int wanted = 1;
static int calls[2];
static int16_t last[2][2048 * 2];
static uint32_t last_frames[2];

int runtime_stream_audio_wanted(void) { return wanted; }
void runtime_stream_audio(int music, const int16_t *stereo, uint32_t frames) {
    ++calls[music != 0];
    last_frames[music != 0] = frames;
    memcpy(last[music != 0], stereo, (size_t)frames * 4);
}

static int checks, failures;
static void check(int ok, const char *what) {
    ++checks;
    if (!ok) { ++failures; printf("FAIL %s\n", what); }
}

int main(void) {
    putenv("SOS_AUDIO=none");
    check(runtime_audio_out_init() == 0, "audio init");
    int16_t stereo[256 * 2];
    for (int i = 0; i < 256; ++i) { stereo[i * 2] = 8000; stereo[i * 2 + 1] = -8000; }

    const int32_t main_port = runtime_audio_out_open(0, 256, 1);
    const int32_t music_port = runtime_audio_out_open(1, 256, 1);
    const int32_t voice_port = runtime_audio_out_open(2, 256, 1);
    check(main_port >= 0 && music_port >= 0 && voice_port >= 0, "ports open");
    runtime_audio_out_output(main_port, stereo);
    check(calls[0] == 1 && calls[1] == 0 && last_frames[0] == 256, "the main port is tapped once per period");
    check(last[0][0] == 8000 && last[0][1] == -8000 && last[0][511] == -8000, "s16 stereo arrives unchanged");
    runtime_audio_out_output(music_port, stereo);
    check(calls[1] == 1, "the music port is tapped as music");
    runtime_audio_out_output(voice_port, stereo);
    check(calls[0] == 1 && calls[1] == 1, "voice, personal and pad speaker ports never reach the stream");

    wanted = 0;
    runtime_audio_out_output(main_port, stereo);
    check(calls[0] == 1, "nothing is tapped while no guest watches");
    wanted = 1;

    typedef int32_t (__attribute__((sysv_abi)) *Volume)(int32_t, int32_t, const int32_t *);
    Volume volume = (Volume)runtime_audio_resolve("sceAudioOutSetVolume");
    check(volume != NULL, "the volume export exists");
    int32_t half[8] = {16384, 16384, 0, 0, 0, 0, 0, 0};
    check(volume(main_port, 3, half) == 0, "the game sets a port volume");
    runtime_audio_out_output(main_port, stereo);
    check(last[0][0] == 4000 && last[0][1] == -4000, "the game's own volume is in what the guest hears");

    int32_t silent[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    volume(main_port, 3, silent);
    runtime_audio_out_output(main_port, stereo);
    check(last[0][0] == 0 && last[0][1] == 0, "a muted port streams silence, not the unmuted signal");
    runtime_audio_out_close(main_port);

    float floats[256 * 2];
    for (int i = 0; i < 256; ++i) { floats[i * 2] = 0.5f; floats[i * 2 + 1] = -2.0f; }
    const int32_t float_port = runtime_audio_out_open(0, 256, 4);
    runtime_audio_out_output(float_port, floats);
    check(last[0][0] > 16000 && last[0][0] < 16500 && last[0][1] == -32767, "float stereo is converted and clipped");
    runtime_audio_out_close(float_port);

    static int16_t surround[256 * 8];
    for (int i = 0; i < 256; ++i) {
        surround[i * 8 + 0] = 8000;  /* L */
        surround[i * 8 + 1] = 8000;  /* R */
        surround[i * 8 + 2] = 16000; /* C */
        surround[i * 8 + 3] = 30000; /* LFE */
    }
    const int32_t surround_port = runtime_audio_out_open(0, 256, 2);
    runtime_audio_out_output(surround_port, surround);
    check(last[0][0] > 19000 && last[0][0] < 19600 && last[0][0] == last[0][1], "7.1 folds to stereo without the LFE");
    runtime_audio_out_close(surround_port);

    static int16_t long_buffer[2048 * 2];
    for (int i = 0; i < 2048; ++i) { long_buffer[i * 2] = 100; long_buffer[i * 2 + 1] = 100; }
    const int32_t long_port = runtime_audio_out_open(0, 2048, 1);
    runtime_audio_out_output(long_port, long_buffer);
    check(last_frames[0] == 2048, "the longest port buffer fits the tap");
    runtime_audio_out_close(long_port);

    runtime_audio_viewer_open();
    runtime_audio_viewer_put(stereo, 256);
    runtime_audio_viewer_put(NULL, 256);
    runtime_audio_viewer_close();
    runtime_audio_viewer_close();
    check(1, "the viewer calls are safe without a device and twice");

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
