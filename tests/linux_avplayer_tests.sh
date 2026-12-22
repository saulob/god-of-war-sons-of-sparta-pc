#!/usr/bin/env bash
# Linux side of tools/test_avplayer.ps1 without its mutations: the worker threads, the NV12 copy, and libSceAvPlayer through
# its import table on generated clips, natively and with every game callback run as guest code. No window or audio device.
# Usage: tests/linux_avplayer_tests.sh <repository root> <FFmpeg prefix> <scratch directory>
set -euo pipefail
root=$1 ffmpeg=$2 work=$3
cxx=${CXX:-clang++}
mkdir -p "$work/media"
includes=(-I"$root/gpu/shim" -I"$root/gpu/shadps4" -I"$root/src" -I"$root/gpu/third_party/magic_enum/include"
          -I"$root/gpu/third_party/magic_enum/include/magic_enum" -I"$ffmpeg/include")
read -r -a fmt_cflags <<<"$(pkg-config --cflags fmt)"
read -r -a fmt_libs <<<"$(pkg-config --libs fmt)"
libraries=(-L"$ffmpeg/lib" -Wl,-rpath,"$ffmpeg/lib" -lavformat -lavcodec -lavutil -lswscale -lswresample "${fmt_libs[@]}" -pthread)
flags=(-std=gnu++23 -O1 -w -DBOOST_ASIO_STANDALONE -DNDEBUG "${includes[@]}" ${fmt_cflags[@]+"${fmt_cflags[@]}"})

"$cxx" -std=gnu++23 -Wall -Wextra -Werror -I"$root/gpu/shadps4" "$root/tools/avplayer_thread_tests.cpp" -pthread -o "$work/threads"
timeout 60 "$work/threads"

"$cxx" -std=gnu++20 -Wall -Wextra -Werror -O2 -I"$ffmpeg/include" "$root/tools/avplayer_clips.cpp" "${libraries[@]}" -o "$work/clips"
timeout 120 "$work/clips" "$work/media"
(($(stat -c %s "$work/media/long.mp4") >= 2 * 1024 * 1024)) || { echo "long.mp4 is under the 2 MiB the loop test needs"; exit 1; }

shared=("$root"/gpu/shadps4/core/libraries/avplayer/*.cpp "$root/gpu/shadps4/core/libraries/videodec/video_utils.cpp"
        "$root"/gpu/shim/common/{logging/log,assert,device_lost,gpu_trace}.cpp "$root"/gpu/shadps4/common/{thread,error,string_util}.cpp)
export cxx
build() { # <output> [define...]
    local output=$1 source objects=()
    shift
    mkdir "$work/objects_$output"
    for source in "$root/tools/avplayer_tests.cpp" "${shared[@]}"; do
        objects+=("$work/objects_$output/$(basename "$source").o")
        printf '%s\0%s\0' "$source" "${objects[-1]}"
    done >"$work/sources"
    # shellcheck disable=SC2016
    xargs -0 -n 2 -P 4 bash -c '"$cxx" "${@:1:$#-2}" -c "${@: -2:1}" -o "${@: -1}"' _ "${flags[@]}" "$@" <"$work/sources"
    "$cxx" "${objects[@]}" "${libraries[@]}" -o "$work/$output"
}
build native
build translated -DSOS_GUEST_TEST_TRANSLATED
"$cxx" "${flags[@]}" "$root/tests/video_frame_tests.cpp" "$work/objects_native/"{video_utils,log,assert,device_lost,gpu_trace}.cpp.o \
    "${libraries[@]}" -o "$work/video_frames"
timeout 60 "$work/video_frames"
for name in native translated; do
    echo "libSceAvPlayer: $name game callbacks"
    AVPLAYER_TEST_MEDIA="$work/media" timeout 200 "$work/$name"
done
