# Video encoders on Android (hosting)

The Remote Play host encodes the game's picture as H.264 with the FFmpeg wrapper the desktop uses
(`gpu\shim\dcp_stream_codec.cpp`). On Android the candidate list is:

1. **`h264_mediacodec`**: the phone's hardware H.264 encoder through Android's NDK MediaCodec (`libmediandk.so`, part of
   Android, loaded by FFmpeg at run time).
2. **`libx264`**: the pinned x264 of `gpu\ffmpeg.txt`, linked statically, encoding on the CPU.

Each candidate must pass the same start-up proof as on the desktop: three frames encoded, the first a key frame with
SPS and PPS. A candidate that fails is closed and the next one is tried. The session log names the encoder in use.

## Options evaluated

| Option | Decision |
|---|---|
| MediaCodec through FFmpeg (`h264_mediacodec`, NDK path) | **Used first.** Hardware encoding, the same FFmpeg API as the desktop encoders, no Java bridge (`ndk_codec=1`) |
| MediaCodec through Java (`MediaCodec` + `Surface`) | Not used: a second capture path and a JNI round trip per frame, with no gain over the NDK path |
| x264 (software) | **Fallback.** Always available, so hosting never depends on the phone's codec list; costs CPU and heat |
| openh264 or other software encoders | Not used: x264 is already pinned and licensed for the desktop build |
| No encoder (guest only) | Was the v0.3.0 draft; replaced, because MediaCodec makes hosting possible |

## Licenses

x264 is GPL-2.0-or-later, so the Android FFmpeg is configured with `--enable-gpl` and becomes GPL-2.0-or-later, as the
desktop FFmpeg already is. Both are compatible with this port's GPL-2.0 license. The build stops unless FFmpeg reports
"GPL version 2 or later" (never GPL-3.0) and both encoders are in its `config_components.h`. The FFmpeg and x264 licenses are
packaged in `assets\licenses\ffmpeg\` ([THIRD_PARTY_NOTICES.md](../../android/THIRD_PARTY_NOTICES.md)). MediaCodec is a
system API and ships nothing.

## MediaCodec behaviour (FFmpeg 8.1.3) and how the host handles it

| FFmpeg behaviour | Handling |
|---|---|
| Forced key frames are not honoured; key frames come only from `i-frame-interval` (whole seconds, at least 1) | A new codec always begins with a key frame, so the encoder is opened again when one is asked for (a guest that joins or lost a picture), at most every 20 frames. The start-up proof uses up the first key frame, so the codec is also renewed after it. A one-second GOP remains as a second recovery point |
| SPS/PPS are handed over once, before the first packet | The host keeps the first SPS/PPS and puts them in front of every later key frame, so a guest that joins late can decode |
| The bit rate is applied only when the codec opens | A bit-rate change reopens the encoder (the stream path already does this for encoders that cannot change it live) |
| Output is polled without waiting | Each frame waits up to one frame interval for its packet, so the start-up proof does not reject a working encoder |
| Rate control | VBR (`bitrate_mode=vbr`), `operating_rate` = the stream frame rate |
| Input | NV12 from memory; FFmpeg aligns to 16 and crops with the `h264_metadata` bitstream filter, which its configure does not select: `--enable-bsf=h264_metadata` is required, or MediaCodec refuses every size that is not a multiple of 16, such as 1080 lines |

## Real availability, latency, memory, temperature

- Almost every ARM64 phone running Android 11 or newer has a hardware H.264 encoder, but quality, latency and rate
  control differ by vendor. The proof only checks that the encoder works, not how fast it is.
- Latency: MediaCodec adds its own pipeline depth (typically one to a few frames); x264 is configured as on the desktop
  (zero latency, no B-frames).
- Memory: MediaCodec buffers are owned by the system codec; x264 at 1080p60 needs tens of MiB.
- Temperature: x264 at 1080p60 on a mid-range phone is expected to heat it. MediaCodec is far cheaper.

Measured on one motorola edge 30 (Snapdragon 778G+, Android 14) by the headless codec test, on synthetic 1080p pictures
at a 20 Mbit/s target, converting and encoding included:

| Encoder | Median per picture | p95 | At 1080p60 |
|---|---|---|---|
| `h264_mediacodec` | 14 to 15 ms | 20 to 27 ms | Holds 60 fps on average, not for every picture |
| `libx264` | about 50 ms | 54 to 59 ms | About 20 fps: a fallback for smaller pictures, not for 1080p60 |

The game was not running, so the cost of hosting while playing, memory and temperature are not measured. Other phones
are unknown.

## Tests

`tests\android\android_native_tests.ps1` (group `android-native`) checks the FFmpeg build options, the GPL check, the
x264 pin, the link order, the candidate order, the MediaCodec options, the frame wait, the SPS/PPS repetition and that
hosting is still refused only by an empty candidate list. The `crossplay` group runs the desktop's codec test
(`tests\stream_codec_tests.cpp`) with both encoders on a connected device, and streams from the device to Windows, Linux
and Android guests ([TESTING.md](TESTING.md#crossplay)).
