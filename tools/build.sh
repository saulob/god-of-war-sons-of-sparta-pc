#!/usr/bin/env bash
# Builds God of War: Sons of Sparta PC on Linux x86_64 (Clang + CMake + Ninja) and runs the headless test gate.
#
#   tools/build.sh [--release] [--test] [--clean] [--verbose]
#   tools/build.sh --host-tests     only the headless tests that need no product build (nor the FFmpeg one); the others are
#                                   listed as skipped
#   tools/build.sh --only NAME[,NAME...]
#                                   only these suites (wildcards such as 'lifecycle-*' are allowed), without the whole product
#                                   build: a suite that links product libraries or FFmpeg builds just those first
#   tools/build.sh --validate-all   the build and the headless tests as one validation run; the Android packages are built
#                                   on Windows only (tools\test.ps1 -AndroidAll)
#
# Run by hand, the script runs itself as a captured step: the terminal shows one progress area and a report, and the
# complete output is under build/logs/validation (latest/summary.txt). --verbose also prints every line; CI keeps the
# plain output.
set -euo pipefail
[[ -z ${UB_RUN_ID:-} && -x /opt/ubuntu-build/bin/ub-run ]] && exec /opt/ubuntu-build/bin/ub-run --project gow --config test -- bash "$0" "$@"
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
die() { echo "ERROR: $*" >&2; exit 1; }
port_version=$(sed -nE 's/^project\s*\(\s*sons_of_sparta_pc\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+).*/\1/p' "$root/CMakeLists.txt" | tr -d '\r')
[[ -n $port_version ]] || die "Could not read VERSION from CMakeLists.txt"

config=Release
run_tests=0
clean=0
verbose=0
validate_all=0
host_tests=0
only=
original_args=("$@")
while (($#)); do
    case "$1" in
        --release) config=Release ;;
        --relwithdebinfo) config=RelWithDebInfo ;;
        --test) run_tests=1 ;;
        --host-tests) run_tests=1; host_tests=1 ;;
        --clean) clean=1 ;;
        --verbose) verbose=1 ;;
        --validate-all) validate_all=1 ;;
        --only) only=${2:-}; [[ $only =~ ^[a-z0-9,*?-]+$ ]] || die '--only needs suite names (or wildcards) separated by commas'; run_tests=1; shift ;;
        *) die "Unknown option: $1" ;;
    esac
    shift
done
if ((validate_all && clean)); then
    die '--validate-all cannot be combined with --clean'
fi
if ((host_tests && (validate_all || clean))); then
    die '--host-tests cannot be combined with --validate-all or --clean'
fi
if [[ -n $only ]] && ((host_tests || validate_all || clean)); then
    die '--only cannot be combined with --host-tests, --validate-all or --clean'
fi

if [[ -z ${SOS_VALIDATION_CHILD:-} ]] && { ((validate_all)) || [[ -z ${CI:-} ]]; }; then
    # shellcheck source=_validation.sh
    . "$root/tools/_validation.sh"
    validation_verbose=$verbose
    child_args=()
    for argument in ${original_args[@]+"${original_args[@]}"}; do
        case $argument in --verbose|--validate-all) ;; *) child_args+=("$argument") ;; esac
    done
    command="tools/build.sh${original_args[*]:+ ${original_args[*]}}"
    trap validation_abort EXIT
    trap 'exit 130' INT TERM HUP
    if ((validate_all)); then
        config_args=()
        [[ $config == Release ]] || config_args=(--relwithdebinfo)
        validation_start 'Linux validation' "$command" 3
        validation_step LINUX 'Linux build' 14400 linux-build.log bash "$root/tools/build.sh" ${config_args[@]+"${config_args[@]}"}
        validation_step LINUX 'Linux tests' 14400 linux-tests.log bash "$root/tools/build.sh" --test ${config_args[@]+"${config_args[@]}"}
        validation_skip ANDROID 'Android packages' android-packages.log \
            'tools/build-android.ps1 is Windows only: run .\tools\test.ps1 -AndroidAll on Windows'
    else
        kind=build
        ((!run_tests)) || kind=tests
        validation_start "Linux $kind" "$command" 1
        validation_step LINUX "Linux $kind" 14400 "linux-$kind.log" bash "$root/tools/build.sh" ${child_args[@]+"${child_args[@]}"}
    fi
    code=0
    validation_finish || code=$?
    exit "$code"
fi

# shellcheck source=_linux_toolchain.sh
. "$root/tools/_linux_toolchain.sh"
sos_select_linux_toolchain || die 'No usable Linux compiler'
export SDL_VIDEODRIVER=dummy
export SDL_AUDIODRIVER=dummy

for tool in "$CC" "$CXX" cmake ninja pkg-config; do
    command -v "$tool" >/dev/null || die "Missing build tool: $tool"
done

echo "==> FFmpeg (gpu/ffmpeg.txt)"
ff_ver=$(awk '{ gsub(/\r/, "") } $1=="version"{print $2}' "$root/gpu/ffmpeg.txt")
[[ -n $ff_ver ]] || die "Could not read the FFmpeg version from gpu/ffmpeg.txt"
ff_prefix="$root/cache/deps/ffmpeg/$ff_ver/linux"
build_dir="$root/build/cmake/linux-${config,,}"
ffmpeg_prepare() { bash "$root/tools/build-ffmpeg.sh" "$ff_prefix" "$root/cache/deps/ffmpeg/$ff_ver/work"; }
configure_product() {
    echo "==> Configuring Linux $config build in $build_dir"
    cmake -S "$root" -B "$build_dir" -G Ninja \
        -DCMAKE_BUILD_TYPE="$config" \
        -DCMAKE_C_COMPILER="$CC" \
        -DCMAKE_CXX_COMPILER="$CXX" \
        "-DDCP_FFMPEG_PREFIX=$ff_prefix"
}
if ((!host_tests)) && [[ -z $only ]]; then
    ffmpeg_prepare

    if [[ $clean -eq 1 && -d $build_dir ]]; then
        rm -rf -- "$build_dir"
    fi

    configure_product

    echo "==> Building sons_of_sparta and dcpgpu_link_smoke"
    ninja -C "$build_dir" sons_of_sparta dcpgpu_link_smoke

    bin="$build_dir/bin/sons_of_sparta"
    [[ -x $bin ]] || die "Missing built binary $bin"
    echo "  [ok] Built $bin"
    ff_linked=0
    while read -r soname path; do
        [[ $path == "$ff_prefix"/lib/* ]] || die "$bin resolves $soname to ${path:-nothing}, not to the pinned FFmpeg in $ff_prefix"
        echo "  [ffmpeg] $soname => $path"
        ff_linked=$((ff_linked + 1))
    done < <(ldd "$bin" | awk '$1 ~ /^lib(av|sw)[a-z]+\.so/ { print $1, $3 }')
    ((ff_linked == 5)) || die "$bin links $ff_linked of the 5 FFmpeg libraries"
fi

if [[ $run_tests -eq 0 ]]; then
    exit 0
fi

echo "==> Running Linux headless test gate"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

pass=0
fail=0
skipped=0
now_ms() { date +%s%3N; }
# The Node.js that can run the lobby server: the one of this Linux, or in WSL the one of its Windows.
find_report_node() {
    local candidate
    for candidate in "$(command -v node || true)" '/mnt/c/Program Files/nodejs/node.exe'; do
        [[ -x $candidate ]] || continue
        timeout 20 "$candidate" -e 'const [a, b] = process.versions.node.split("."); process.exit(a * 100 + +b >= 2213 ? 0 : 1)' </dev/null >/dev/null 2>&1 || continue
        printf '%s' "$candidate"
        return 0
    done
}
report_node=$(find_report_node)
. "$root/tools/_test_cache.sh"
tc_init
if ((tc_enabled)); then echo "==> Linux result cache ($tc_mode): $tc_root"; else echo "==> Linux result cache: off (${tc_why:-disabled})"; fi
# One machine-readable line per suite: the validation report (tools/_validation.sh) lists the suites from them.
linux_step() {
    if (($2 == 0)); then printf 'LINUX-STEP|%s|ms=%s\n' "$1" "$3"
    else printf 'LINUX-STEP|%s|FAIL|exit=%s|ms=%s\n' "$1" "$2" "$3"
    fi
}
declare -A only_ran=()
only_patterns=()
[[ -z $only ]] || IFS=, read -r -a only_patterns <<<"$only"
selected() {
    [[ -n $only ]] || return 0
    local pattern matched=1
    for pattern in "${only_patterns[@]}"; do
        # shellcheck disable=SC2053
        if [[ $1 == $pattern ]]; then only_ran["p:$pattern"]=1; matched=0; fi
    done
    return $matched
}
# skip_suite <name> <windows-only|missing-dependency|needs-build|hardware> <reason>
skip_suite() {
    selected "$1" || return 0
    echo "$1: SKIPPED ($2: $3)"
    skipped=$((skipped + 1))
}
run_suite() {
    local name=$1 begin status=0 elapsed output="$tmp/suite-output.log"
    selected "$name" || return 0
    shift
    if tc_serve "$name"; then pass=$((pass + 1)); return 0; fi
    echo "  [run]  $name$tc_run_note"
    begin=$(now_ms)
    if ((tc_enabled)); then "$@" 2>&1 | tee "$output" || status=$?; else "$@" || status=$?; fi
    elapsed=$(($(now_ms) - begin))
    linux_step "$name" "$status" "$elapsed"
    if ((status == 0)); then
        tc_store "$name" "$elapsed" "$output"
        echo "  [pass] $name"
        pass=$((pass + 1))
    else
        echo "  [fail] $name"
        fail=$((fail + 1))
    fi
}

# product_prepare <target...>: --only skips the product build, so a suite that links it brings those targets up to date.
product_prepare() {
    [[ -n $only ]] || return 0
    [[ -f $build_dir/build.ninja ]] || { ffmpeg_prepare && configure_product; } || return 1
    ninja -C "$build_dir" "$@"
}
launcher_core_run() { product_prepare sos_launcher_core sos_online sos_keys sos_startup_phase && "$@"; }
# product_suite <name> <command...>
product_suite() {
    if ((host_tests)); then skip_suite "$1" needs-build "not run with --host-tests"; else run_suite "$@"; fi
}
# ffmpeg_suite <name> <command...>
ffmpeg_run() { ffmpeg_prepare && "$@"; }
ffmpeg_suite() {
    if ((host_tests)); then skip_suite "$1" needs-build "the pinned FFmpeg is not built with --host-tests"; else run_suite "$1" ffmpeg_run "${@:2}"; fi
}

sdl_cflags=$(pkg-config --cflags sdl3)
sdl_libs=$(pkg-config --libs sdl3)
ssl_cflags=$(pkg-config --cflags openssl)
ssl_libs=$(pkg-config --libs openssl)
zlib_libs=$(pkg-config --libs zlib)

# 1. Guest entry trampoline (SysV ABI, zero RBP unwind termination, guest stack)
run_suite "guest-entry" bash -c "
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O2 -fno-omit-frame-pointer -I'$root/src' -DSOS_SOURCE_DIR=$root \
        '$root/src/guest_entry.c' '$root/tests/guest_entry_tests.c' -o '$tmp/guest_entry_tests' &&
    '$tmp/guest_entry_tests'
"

# 2. POSIX SIGPIPE startup policy (live socketpair EPIPE check)
run_suite "umtx" bash -c "
    '$CC' -std=gnu11 -Wall -Wextra -O1 -pthread -I'$root/src' -I'$root/launcher' -I'$root/gpu/shim' \
        '$root/tests/umtx_tests.c' '$root/src/runtime_umtx.c' -o '$tmp/umtx_tests' &&
    '$tmp/umtx_tests'
"

stall_report_test="
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -pthread -I'$root/src' \
        '$root/tests/stall_report_tests.c' '$root/src/runtime_stall.c' '$root/src/host_costs.c' -o '$tmp/stall_report_tests' &&
    timeout 60 '$tmp/stall_report_tests'
"
# The collector's stop of all threads over a translating backend, as on Android, and the report of a freeze (mutations:
# tools/test_android_tutorial_freeze.ps1 and tools/test_frame_stall.ps1)
run_suite "android-tutorial-freeze" bash -c "
    CC='$CC' CXX='$CXX' sh '$root/tests/translated_gc_stop_build.sh' '$root' '$tmp/translated_gc_stop' &&
    timeout 120 '$tmp/translated_gc_stop/translated_gc_stop_tests' && $stall_report_test
"

run_suite "posix-sigpipe" bash -c "
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O2 -I'$root/src' -DSOS_SOURCE_DIR=$root \
        '$root/tests/sigpipe_tests.c' -o '$tmp/posix_sigpipe_tests' &&
    '$tmp/posix_sigpipe_tests'
"

# 3. ISA emulation and rewrite (MOVBE, BMI1, SSE4a) executed on this processor, and the Linux backend's signal path
run_suite "isa-emulate" bash -c "
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -I'$root/src' '$root/tools/isa_tests.c' '$root/src/isa_emulate.c' \
        -lZydis -lZycore -o '$tmp/isa_tests' &&
    timeout 120 '$tmp/isa_tests'
"

# 4. The red-zone rewrite: Linux keeps the 128 bytes itself, and its sources are compiled for Windows only.
skip_suite "redzone-analysis" windows-only "src/runtime_redzone.c has no Linux code; tools/test.ps1 runs it"

# 5. Runtime hot path recursive lock
mkdir -p "$tmp/hot_path/common"
printf '%s\n' '#pragma once' '#include <cstdlib>' '#define ASSERT(x) do { if (!(x)) std::abort(); } while (0)' \
    '#define ASSERT_MSG(x, ...) ASSERT(x)' > "$tmp/hot_path/common/assert.h"
run_suite "runtime-hot-path" bash -c "
    '$CXX' -std=c++23 -Wall -Wextra -Werror -O2 -pthread -I'$tmp/hot_path' -I'$root/gpu/shadps4' \
        '$root/gpu/shadps4/common/recursive_lock.cpp' '$root/tests/recursive_lock_tests.cpp' -o '$tmp/hot_path_tests' &&
    timeout 60 '$tmp/hot_path_tests'
"

# 6. Sampler lifetime collector
run_suite "sampler-lifetime" bash -c "
    '$CXX' -std=c++23 -Wall -Wextra -O1 -I'$root/gpu/shim' -I'$root/gpu/shadps4' -I'$root/src' \
        -I'$root/gpu/third_party/half/include' -I'$root/gpu/third_party/magic_enum/include' \
        -DSOS_SOURCE_DIR=$root '$root/tests/sampler_lifetime_tests.cpp' -o '$tmp/sampler_tests' &&
    '$tmp/sampler_tests'
"

# 7. Low VRAM allocation fallback policy
run_suite "memory-fallback" bash -c "
    '$CXX' -std=c++23 -Wall -Wextra -O1 -I'$root/gpu/shim' -I'$root/gpu/shadps4' -I'$root/src' \
        -I'$root/gpu/third_party/half/include' -I'$root/gpu/third_party/magic_enum/include' \
        -DSOS_SOURCE_DIR=$root '$root/tests/memory_fallback_tests.cpp' -o '$tmp/mem_fallback_tests' &&
    '$tmp/mem_fallback_tests'
"

# 8. Frame pacing limiter
run_suite "frame-pacing" bash -c "
    '$CXX' -std=c++23 -Wall -Wextra -O1 -I'$root/gpu/shim' -I'$root/gpu/shadps4' -I'$root/src' -I'$root/launcher' \
        -DSOS_SOURCE_DIR=$root '$root/tests/frame_pacing_tests.cpp' -o '$tmp/frame_pacing_tests' &&
    '$tmp/frame_pacing_tests'
"

# 8b. Startup overlay lifecycle
run_suite "startup-overlay" bash -c "
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -I'$root/src' '$root/tests/startup_overlay_tests.c' -pthread -o '$tmp/startup_overlay_tests' &&
    '$tmp/startup_overlay_tests' &&
    mkdir -p '$tmp/overlay_render' && cd '$tmp/overlay_render' &&
    '$CC' -std=gnu11 -O1 -w -I'$root/src' -c '$root/src/startup_overlay.c' '$root/src/sos_cheat_patch.c' &&
    '$CXX' -std=gnu++23 -O1 -Wno-deprecated-declarations -DIMGUI_IMPL_VULKAN_NO_PROTOTYPES -ffunction-sections -fdata-sections \
        -I'$root/src' -I'$root/launcher' -I'$root/gpu/shim' -I'$root/gpu/shadps4' -I'$root/gpu/third_party/gcn/include' \
        -I'$root/gpu/third_party/half/include' -I'$root/gpu/third_party/imgui' -I'$root/gpu/third_party/imgui/backends' \
        -I'$root/gpu/third_party/robin-map/include' -I'$root/gpu/third_party/magic_enum/include' \
        '$root/tests/startup_overlay_render_tests.cpp' '$root/src/runtime_cheats.cpp' '$root/src/online/protocol.cpp' \
        '$root/src/online/json.cpp' '$root/launcher/localization/ui_text.cpp' '$root/gpu/shim/dcp_png.cpp' \
        '$root'/gpu/third_party/imgui/imgui.cpp '$root'/gpu/third_party/imgui/imgui_draw.cpp \
        '$root'/gpu/third_party/imgui/imgui_tables.cpp '$root'/gpu/third_party/imgui/imgui_widgets.cpp \
        startup_overlay.o sos_cheat_patch.o -Wl,--gc-sections -pthread -lSDL3 -lpng -lz -o render &&
    ./render intro && ./render skip
"
# The indicator through Vulkan on lavapipe: the production overlay and swapchain on a headless surface.
run_suite "startup-overlay-present" bash -c "
    mkdir -p '$tmp/overlay_present' && cd '$tmp/overlay_present' &&
    includes=\"-I'$root/tests/overlay_present' -I'$root/src' -I'$root/launcher' -I'$root/gpu/shim' -I'$root/gpu/shadps4' \
        -I'$root/gpu/third_party/gcn/include' -I'$root/gpu/third_party/half/include' -I'$root/gpu/third_party/imgui' \
        -I'$root/gpu/third_party/imgui/backends' -I'$root/gpu/third_party/robin-map/include' -I'$root/gpu/third_party/magic_enum/include'\" &&
    for source in startup_overlay.c sos_cheat_patch.c; do eval '$CC' -std=gnu11 -O1 -w \$includes -c '$root/src/'\$source || exit 1; done &&
    for source in tests/startup_overlay_present_tests.cpp gpu/shadps4/video_core/renderer_vulkan/vk_swapchain.cpp \
        gpu/shadps4/video_core/renderer_vulkan/vk_compat_device.cpp gpu/shim/dcp_startup_watch.cpp gpu/shim/common/logging/log.cpp \
        gpu/shim/common/assert.cpp gpu/shim/common/device_lost.cpp gpu/shim/common/gpu_trace.cpp gpu/shim/dcp_png.cpp \
        src/runtime_cheats.cpp src/online/protocol.cpp src/online/json.cpp launcher/localization/ui_text.cpp \
        gpu/third_party/imgui/imgui.cpp gpu/third_party/imgui/imgui_draw.cpp gpu/third_party/imgui/imgui_tables.cpp \
        gpu/third_party/imgui/imgui_widgets.cpp gpu/third_party/imgui/backends/imgui_impl_vulkan.cpp; do
        eval '$CXX' -std=gnu++23 -O1 -w -DIMGUI_IMPL_VULKAN_NO_PROTOTYPES -DFMT_HEADER_ONLY -ffunction-sections -fdata-sections \
            \$includes -c '$root/'\$source || exit 1
    done &&
    '$CXX' *.o -Wl,--gc-sections -pthread -lSDL3 -lpng -lz -ldl -o present &&
    ./present intro && ./present skip && ./present intro passes
"

# 9. Presentation swapchain state machine
run_suite "presentation-swapchain" bash -c "
    '$CXX' -std=c++23 -Wall -Wextra -O1 -I'$root/gpu/shim' -I'$root/gpu/shadps4' -I'$root/src' \
        -I'$root/gpu/third_party/half/include' -I'$root/gpu/third_party/magic_enum/include' \
        -DSOS_SOURCE_DIR=$root '$root/tests/presentation_swapchain_tests.cpp' -o '$tmp/swapchain_tests' &&
    '$tmp/swapchain_tests'
"

# 10. SaveData mounts
run_suite "save-mount-diagnostics" bash -c "
    mkdir -p '$tmp/save_mount_user' &&
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -pthread -I'$root/src' -I'$root/launcher' -I'$root/gpu/shim' \
        '$root/tests/savedata_mount_tests.c' '$root/src/runtime_savedata.c' -o '$tmp/save_mount_tests' &&
    SOS_TEST_SAVE_DIR='$tmp/save_mount_user' timeout 120 '$tmp/save_mount_tests'
"
run_suite "save-backup" bash -c "
    mkdir -p '$tmp/save_backup_user' &&
    '$CC' -std=gnu11 -Wall -Wextra -O1 -pthread -I'$root/src' -I'$root/launcher' -I'$root/gpu/shim' \
        -Dfsync=savedata_test_flush '$root/tests/savedata_backup_tests.c' '$root/src/runtime_savedata.c' -o '$tmp/save_backup_tests' &&
    SOS_TEST_SAVE_DIR='$tmp/save_backup_user' '$tmp/save_backup_tests'
"

# SOS-8RNBA6 (DEBUG_SAULO, temporary): frame stall report logic; the thread-layer half is Windows-only in tools/test.ps1.
run_suite "frame-stall" bash -c "$stall_report_test"
run_suite "performance" bash -c "
    '$CXX' -std=c++23 -Wall -Wextra -O1 -pthread -I'$root/src' -I'$root/gpu/shim' -DSOS_SOURCE_DIR=$root \
        '$root/tests/performance_tests.cpp' -o '$tmp/performance_tests' &&
    timeout 60 '$tmp/performance_tests' &&
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -pthread -I'$root/src' \
        '$root/tests/startup_play_tests.c' '$root/src/startup_phase.c' -o '$tmp/startup_play_tests' &&
    timeout 60 '$tmp/startup_play_tests'
"
run_suite "image-layout" bash -c "
    '$CXX' -std=c++23 -Wall -Wextra -O1 -I'$root/gpu/shim' -I'$root/gpu/shadps4' -I'$root/src' \
        -DSOS_SOURCE_DIR=$root '$root/tests/image_layout_tests.cpp' -o '$tmp/image_layout_tests' &&
    timeout 60 '$tmp/image_layout_tests'
"
run_suite "pass-merge" bash -c "
    '$CXX' -std=c++23 -Wall -Wextra -O1 -pthread -I'$root/gpu/shim' -I'$root/gpu/shadps4' \
        -DSOS_SOURCE_DIR=$root '$root/tests/pass_merge_tests.cpp' -o '$tmp/pass_merge_tests' &&
    timeout 60 '$tmp/pass_merge_tests'
"
run_suite "map-screenshots" bash -c "
    '$CXX' -std=c++20 -Wall -Wextra -Werror -O1 -pthread -I'$root/gpu/shim' -DSOS_SOURCE_DIR=$root \
        '$root/tests/map_screenshots_tests.cpp' -o '$tmp/map_screenshots_tests' &&
    '$tmp/map_screenshots_tests' &&
    mkdir -p '$tmp/screenshot_save_user' &&
    '$CC' -std=gnu11 -Wall -Wextra -O1 -pthread -I'$root/src' \
        '$root/tests/screenshot_save_tests.c' '$root/src/runtime_savedata.c' -o '$tmp/screenshot_save_tests' &&
    SOS_TEST_SAVE_DIR='$tmp/screenshot_save_user' '$tmp/screenshot_save_tests'
"

# 11. Launcher headless unit tests (linked against real built sos_launcher_core)
product_suite "launcher-core" launcher_core_run bash -c "
    for name in settings platform download; do
        '$CXX' -std=c++17 -O1 -fno-pie -I'$root/third_party/trg-launcher/include' \
            -c '$root/third_party/trg-launcher/src/'\$name.cpp -o '$tmp/trg_core_'\$name.o || exit 1
    done
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -c '$root/src/sos_hermes_unlock.c' -o '$tmp/sos_hermes_unlock.o' &&
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -c '$root/src/sos_pit_unlock.c' -o '$tmp/sos_pit_unlock.o' &&
    '$CXX' -std=c++20 -Wall -Wextra -O1 -no-pie -DSOS_SOURCE_DIR='\"$root\"' -DSOS_PORT_VERSION='\"$port_version\"' \
        -I'$root/launcher' -I'$root/src' -I'$root/third_party/trg-launcher/include' $sdl_cflags $ssl_cflags \
        '$root/tests/launcher_tests.cpp' '$root/launcher/online_settings.cpp' '$tmp/sos_hermes_unlock.o' '$tmp/sos_pit_unlock.o' \
        '$build_dir/launcher/libsos_launcher_core.a' '$build_dir/launcher/libsos_online.a' '$tmp/trg_core_'{settings,platform,download}.o \
        '$build_dir/libsos_keys.a' '$build_dir/libsos_startup_phase.a' \
        $sdl_libs $ssl_libs $zlib_libs -pthread -ldl -o '$tmp/launcher_tests' &&
    '$tmp/launcher_tests'
"

# 12. Skip Dialogue, Cutscene Fast Forward, Reveal Full Map and the pad hotkeys: platform-independent sources.
boot_images="'$root/build/image/CUSA57767-1.00/boot.bin' '$root/build/image/CUSA57767-1.01/boot.bin'"
[[ -f $root/build/image/CUSA57767-1.00/boot.bin && -f $root/build/image/CUSA57767-1.01/boot.bin ]] || boot_images=
run_suite "skip-dialogue" bash -c "
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -I'$root/src' -I'$root/tests' \
        '$root/tests/skip_dialogue_tests.c' '$root/src/sos_cheat_patch.c' '$root/src/sos_skip_intro.c' \
        '$root/src/sos_reveal_full_map.c' -pthread -o '$tmp/skip_dialogue_tests' &&
    '$tmp/skip_dialogue_tests' $boot_images
"

# The same path from a control to the skipped line through the desktop pad and the Android pad (physical and on-screen).
skip_dialogue_pad() {
    local cflags="-std=gnu11 -Wall -Wextra -Werror -O1 -DPAD_DRIVER -I$root/src -I$root/tests -I$root/tools -I$root/android/native -I$root/gpu/shim -I$root/launcher"
    local feature="$root/tests/skip_dialogue_tests.c $root/src/sos_cheat_patch.c $root/src/sos_skip_intro.c $root/src/sos_reveal_full_map.c"
    local android="$root/tests/android_pad_tests.c $root/android/native/dcp_pad_owner.c $root/android/native/dcp_touchscreen.c $root/src/sos_keys.c"
    # shellcheck disable=SC2086
    "$CC" $cflags $sdl_cflags "-DPAD_SOURCE=\"$root/src/runtime_pad.c\"" $feature "$root/tools/pad_input_tests.c" -pthread -lm -o "$tmp/skip_desktop" &&
        timeout 60 "$tmp/skip_desktop" &&
        "$CC" $cflags $feature $android -pthread -lm -o "$tmp/skip_android" &&
        timeout 60 "$tmp/skip_android" &&
        "$CC" ${cflags/-DPAD_DRIVER/} $android -pthread -lm -o "$tmp/android_pad" &&
        timeout 60 "$tmp/android_pad"
}
run_suite "skip-dialogue-pads" skip_dialogue_pad

# The detour engine, every native hook and every instruction patch on the real code of both boot images
# (tools/test_native_hooks.ps1).
native_hooks() {
    local trg="$root/third_party/trg-launcher" source objects=() patches=()
    local flags="-O1 -Wall -Wextra -Werror -I$root/src -I$root/launcher -I$root/gpu/shim -I$root/tests -I$trg/include"
    mkdir "$tmp/native_hooks" "$tmp/native_hooks/data"
    # shellcheck disable=SC2086
    for source in src/{sos_cheat_patch,sos_skip_intro,sos_exit_game,sos_hermes_unlock,sos_reveal_full_map,sos_reveal_map_points,sos_skip_dialogue}.c \
                  launcher/{controller_prompts,prompt_dialog,image_glyphs}.c src/{runtime_cheats,sos_pit_online,sos_pit_stats}.cpp; do
        objects+=("$tmp/native_hooks/$(basename "$source").o")
        if [[ $source == *.cpp ]]; then "$CXX" -std=gnu++20 $flags -c "$root/$source" -o "${objects[-1]}" || return 1
        else "$CC" -std=gnu11 $flags -c "$root/$source" -o "${objects[-1]}" || return 1; fi
    done
    # shellcheck disable=SC2086
    "$CC" -std=gnu11 $flags "$root/tests/hook_engine_tests.c" "${objects[0]}" -pthread -o "$tmp/native_hooks/engine" &&
        timeout 60 "$tmp/native_hooks/engine" &&
        "$CXX" -std=gnu++20 $flags "-DSOS_SOURCE_DIR=\"$root\"" "$root/tests/hook_execution_tests.cpp" "${objects[@]}" -pthread \
            -o "$tmp/native_hooks/hooks" &&
        timeout 90 "$tmp/native_hooks/hooks" || return 1
    for source in sos_skip_intro sos_hermes_unlock sos_reveal_full_map controller_prompts; do patches+=("$tmp/native_hooks/$source.c.o"); done
    # shellcheck disable=SC2086
    "$CC" -std=gnu11 $flags -c "$root/src/sos_pit_unlock.c" -o "$tmp/native_hooks/sos_pit_unlock.o" &&
        "$CXX" -std=c++17 -O1 -w -I"$trg/include" -c "$trg/src/settings.cpp" -o "$tmp/native_hooks/trg_settings.o" &&
        "$CXX" -std=c++17 -O1 -w -I"$trg/include" -c "$trg/src/platform.cpp" -o "$tmp/native_hooks/trg_platform.o" &&
        "$CXX" -std=gnu++20 $flags "-DSOS_SOURCE_DIR=\"$root\"" "$root/tests/patch_execution_tests.cpp" "$root/launcher/resolution.cpp" \
            "$root/launcher/game_profile.cpp" "${patches[@]}" "$tmp"/native_hooks/{sos_pit_unlock,trg_settings,trg_platform}.o -pthread -ldl \
            -o "$tmp/native_hooks/patches" &&
        timeout 120 "$tmp/native_hooks/patches" "$tmp/native_hooks/data"
}
run_suite "native-hooks" native_hooks

# The launcher options and the other patches on the real code, as in tools/test.ps1 without their mutations.
strict="-Wall -Wextra -Werror -O1 -I'$root/src' -I'$root/launcher' -I'$root/gpu/shim' -I'$root/third_party/trg-launcher/include'"
source_dir="-DSOS_SOURCE_DIR='\"$root\"'"
mkdir "$tmp/patches"
run_suite "patch-tests" bash -c "
    for name in src/sos_hermes_unlock src/sos_pit_unlock src/sos_exit_game src/sos_skip_intro launcher/controller_prompts; do
        '$CC' -std=gnu11 $strict -c '$root'/\$name.c -o '$tmp/patches/'\$(basename \$name).o || exit 1
    done
    cd '$tmp/patches' &&
    '$CXX' -std=c++20 $strict $source_dir '$root/tests/title_patch_matrix_tests.cpp' '$root/launcher/game_profile.cpp' \
        controller_prompts.o sos_skip_intro.o -o title_patches && timeout 60 ./title_patches &&
    '$CXX' -std=c++20 $strict $source_dir '$root/tests/hermes_unlock_tests.cpp' sos_hermes_unlock.o -o hermes_unlock && timeout 60 ./hermes_unlock &&
    '$CXX' -std=c++20 $strict $source_dir '$root/tests/pit_unlock_tests.cpp' sos_pit_unlock.o sos_hermes_unlock.o sos_exit_game.o sos_skip_intro.o \
        -o pit_unlock && timeout 60 ./pit_unlock
"
run_suite "ultrawide" bash -c "
    for name in settings platform; do
        '$CXX' -std=c++17 -O1 -I'$root/third_party/trg-launcher/include' -c '$root/third_party/trg-launcher/src/'\$name.cpp -o '$tmp/patches/trg_'\$name.o || exit 1
    done
    cd '$tmp/patches' &&
    '$CXX' -std=c++20 $strict $source_dir '$root/tests/render_resolution_tests.cpp' '$root/launcher/resolution.cpp' '$root/launcher/game_profile.cpp' \
        trg_settings.o trg_platform.o -pthread -ldl -o render_resolution && timeout 60 ./render_resolution &&
    '$CXX' -std=c++20 $strict $source_dir '$root/tests/ultrawide_tests.cpp' '$root/launcher/resolution.cpp' '$root/launcher/game_profile.cpp' \
        trg_settings.o trg_platform.o -pthread -ldl -o ultrawide && timeout 60 ./ultrawide
"
mkdir "$tmp/b8sl6n"
b8sl6n_build="
    cd '$tmp/b8sl6n' || exit 1
    if [[ ! -x tests ]]; then
        for name in settings platform; do
            '$CXX' -std=c++17 -O1 -I'$root/third_party/trg-launcher/include' -c '$root/third_party/trg-launcher/src/'\$name.cpp -o trg_\$name.o || exit 1
        done
        '$CXX' -std=c++20 $strict -DSOS_SOURCE_DIR='$root' '$root/tests/sos_b8sl6n_tests.cpp' '$root/launcher/resolution.cpp' '$root/launcher/game_profile.cpp' \
            trg_settings.o trg_platform.o -pthread -ldl -o tests || exit 1
    fi
"
run_suite "sos-b8sl6n" bash -c "$b8sl6n_build
    timeout 60 ./tests
"
# The same patch on the game's own code, a result of its own: without its packages it is SKIPPED, never part of a PASS.
if [[ -n $only ]] && selected sos-b8sl6n; then only_patterns+=(sos-b8sl6n-emulation); fi
heap_emulation="'$root/tests/unicorn_graphics_heap.py' --packages '$root/cache/deps/emulation-linux'"
emulation_code=0
if selected sos-b8sl6n-emulation; then
    emulation_missing=$(bash -c "timeout 60 python3 -I -B $heap_emulation --probe 2>&1 | tail -n 1; exit \${PIPESTATUS[0]}") || emulation_code=$?
fi
if ((emulation_code)); then
    skip_suite "sos-b8sl6n-emulation" missing-dependency "exit $emulation_code: ${emulation_missing:-python3 did not run}"
else
    run_suite "sos-b8sl6n-emulation" bash -c "$b8sl6n_build
        export_line=\$(./tests --export | tr -d '\r')
        IFS='|' read -r _ site mib <<<\"\$export_line\"
        timeout 120 python3 -I -B $heap_emulation --heap-site \"\$site\" --heap-mib \"\$mib\"
    "
fi
run_suite "graphics-options" bash -c "
    cd '$tmp/patches' &&
    '$CC' -std=gnu11 $strict -c '$root/src/dcp_keys.c' -o dcp_keys.o $sdl_cflags &&
    '$CXX' -std=c++23 $strict $source_dir $sdl_cflags '$root/tests/renderer_paths_tests.cpp' '$root/gpu/shim/dcp_settings.cpp' dcp_keys.o $sdl_libs \
        -o renderer_paths && timeout 60 ./renderer_paths &&
    '$CXX' -std=c++23 $strict -DSOS_SOURCE_DIR='$root' '$root/tests/controller_database_tests.cpp' -o controller_database && timeout 60 ./controller_database &&
    '$CC' -std=gnu11 $strict $sdl_cflags -DPAD_SOURCE='\"$root/src/runtime_pad.c\"' '$root/tests/controller_database_sdl_tests.c' \
        $sdl_libs -pthread -lm -o controller_database_sdl && timeout 60 ./controller_database_sdl
"
run_suite "pipeline-cache" bash -c "
    cd '$tmp/patches' &&
    '$CXX' -std=c++23 -Wall -Wextra -O1 -pthread -I'$root/gpu/shim' -I'$root/gpu/shadps4' -I'$root/src' -I'$root/tests' \
        -I'$root/gpu/third_party/magic_enum/include' -DSOS_SOURCE_DIR='$root' '$root/tests/pipeline_cache_tests.cpp' -o pipeline_cache &&
    timeout 120 ./pipeline_cache
"

run_suite "cheats" bash -c "
    mkdir -p '$tmp/sos_cheats_data' &&
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -I'$root/src' -I'$root/tests' \
        -c '$root/src/sos_cheat_patch.c' -o '$tmp/cheats_patch.o' &&
    '$CXX' -std=c++20 -Wall -Wextra -Werror -O1 -I'$root/src' -I'$root/tests' \
        -c '$root/src/runtime_cheats.cpp' -o '$tmp/cheats_runtime.o' &&
    '$CXX' -std=c++20 -Wall -Wextra -Werror -O1 -I'$root/src' -I'$root/tests' -DSOS_SOURCE_DIR='\"$root\"' \
        '$root/tests/cheats_tests.cpp' '$tmp/cheats_runtime.o' '$tmp/cheats_patch.o' -pthread -o '$tmp/cheats_tests' &&
    '$tmp/cheats_tests' '$tmp/sos_cheats_data'
"

run_suite "reveal-full-map" bash -c "
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -I'$root/src' -I'$root/launcher' \
        -c '$root/src/sos_reveal_full_map.c' -o '$tmp/sos_reveal_full_map.o' &&
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -I'$root/src' -I'$root/launcher' \
        -c '$root/src/sos_reveal_map_points.c' -o '$tmp/sos_reveal_map_points.o' &&
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -I'$root/src' -I'$root/launcher' \
        -c '$root/src/sos_hermes_unlock.c' -o '$tmp/sos_hermes_unlock.o' &&
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -I'$root/src' -I'$root/launcher' \
        -c '$root/src/sos_pit_unlock.c' -o '$tmp/sos_pit_unlock.o' &&
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -I'$root/src' -I'$root/launcher' \
        -c '$root/src/sos_skip_intro.c' -o '$tmp/sos_skip_intro.o' &&
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -I'$root/src' -I'$root/launcher' \
        -c '$root/src/sos_cheat_patch.c' -o '$tmp/sos_cheat_patch.o' &&
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -I'$root/src' -I'$root/launcher' \
        -c '$root/launcher/controller_prompts.c' -o '$tmp/controller_prompts.o' &&
    '$CXX' -std=c++20 -Wall -Wextra -Werror -O1 -I'$root/src' -I'$root/launcher' \
        -DSOS_SOURCE_DIR='\"$root\"' '$root/tests/reveal_full_map_tests.cpp' '$root/launcher/game_profile.cpp' \
        '$tmp/sos_reveal_full_map.o' '$tmp/sos_reveal_map_points.o' '$tmp/sos_hermes_unlock.o' \
        '$tmp/sos_pit_unlock.o' '$tmp/sos_skip_intro.o' '$tmp/sos_cheat_patch.o' '$tmp/controller_prompts.o' \
        -pthread -o '$tmp/reveal_full_map_tests' &&
    '$tmp/reveal_full_map_tests' &&
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -I'$root/src' -I'$root/tests' \
        '$root/tests/reveal_map_points_model_tests.c' '$root/src/sos_cheat_patch.c' \
        -pthread -o '$tmp/reveal_map_points_model_tests' &&
    '$tmp/reveal_map_points_model_tests'
"

run_suite "pad-input" bash -c "
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -I'$root/src' -I'$root/tools' $sdl_cflags \
        -DPAD_SOURCE=\\\"$root/src/runtime_pad.c\\\" '$root/tools/pad_input_tests.c' \
        -pthread -lm -o '$tmp/pad_input_tests' &&
    '$tmp/pad_input_tests' &&
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -I'$root/src' -I'$root/tools' $sdl_cflags -DPAD_SKIP_TEST \
        -DPAD_SOURCE=\\\"$root/src/runtime_pad.c\\\" '$root/tools/pad_input_tests.c' \
        -pthread -lm -o '$tmp/pad_hotkey_tests' &&
    '$tmp/pad_hotkey_tests' &&
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O1 -pthread -I'$root/src' '$root/tests/remote_users_tests.c' '$root/src/runtime_users.c' \
        -o '$tmp/remote_users_tests' &&
    '$tmp/remote_users_tests'
"

run_suite "ffmpeg-pin" bash "$root/tests/linux_ffmpeg_tests.sh" "$tmp/ffmpeg_pin"
run_suite "optional-stubs" bash "$root/tests/linux_optional_stub_tests.sh" "$tmp/optional_stubs"
run_suite "appimage-libs" bash "$root/tests/linux_appimage_closure_tests.sh" "$tmp/appimage_libs"

# Game stream: protocol and engine, then H.264 on the pinned FFmpeg (x264 must work; VA-API/NVENC only where a GPU
# engine is reachable, exit 3 otherwise).
stream_ff="-I'$ff_prefix/include' -L'$ff_prefix/lib' -Wl,-rpath,'$ff_prefix/lib' -lavcodec -lavutil -lswscale"
stream_cxx="'$CXX' -std=gnu++20 -Wall -Wextra -Werror -O2 -pthread -I'$root/src' -I'$root/gpu/shim'"
# The engine test is the real-time benchmark and needs an unloaded machine.
stream_engine="$stream_cxx '$root/tests/stream_engine_tests.cpp' '$root/gpu/shim/dcp_stream.cpp' '$root/gpu/shim/dcp_stream_codec.cpp' '$root/src/online/stream_protocol.cpp' $stream_ff -o '$tmp/stream_engine_tests' && timeout 300 '$tmp/stream_engine_tests'"
[[ ${SOS_STREAM_DETERMINISTIC:-0} != 1 ]] || stream_engine="echo '[skip] stream engine: the real-time benchmark was not run (SOS_STREAM_DETERMINISTIC=1)'"
ffmpeg_suite "stream" bash -c "
    $stream_cxx -DSOS_SOURCE_ROOT=\\\"$root\\\" '$root/tests/stream_tests.cpp' '$root/src/online/stream_protocol.cpp' -o '$tmp/stream_tests' &&
    timeout 120 '$tmp/stream_tests' &&
    $stream_cxx -I'$root/launcher' $ssl_cflags '$root/tests/peer_channel_tests.cpp' '$root/src/peer_channel.cpp' '$root/src/online/random.cpp' \
        '$root/launcher/crypto_openssl.cpp' $ssl_libs -o '$tmp/peer_channel_tests' &&
    timeout 60 '$tmp/peer_channel_tests' &&
    $stream_cxx '$root/tests/stream_codec_tests.cpp' '$root/gpu/shim/dcp_stream_codec.cpp' \
        '$root/src/online/stream_protocol.cpp' $stream_ff -o '$tmp/stream_codec_tests' &&
    timeout 300 '$tmp/stream_codec_tests' &&
    timeout 300 '$tmp/stream_codec_tests' --encoder software --decoder software &&
    { timeout 300 '$tmp/stream_codec_tests' --encoder hardware --decoder hardware; rc=\$?; [[ \$rc == 0 || \$rc == 3 ]]; } &&
    $stream_engine
"

ffmpeg_suite "avplayer" bash "$root/tests/linux_avplayer_tests.sh" "$root" "$ff_prefix" "$tmp/avplayer"

if [[ -f $root/third_party/trg-launcher/src/download.cpp ]]; then
    run_suite "updater" bash "$root/tests/linux_updater_tests.sh" "$root" "$port_version" "$tmp/updater"
else
    skip_suite "updater" needs-build "third_party/trg-launcher is not fetched (the build fetches it)"
fi

# A second read of a moving queue level in one statement is not bounded by the first.
queue_level_read_once() {
    local status=0
    grep -rEzl '(audio_ring|dcp_aaudio|stream)_queued[[:space:]]*\([^;{}]*(audio_ring|dcp_aaudio|stream)_queued[[:space:]]*\(' \
        "$root/src" "$root/android/native" "$root/tests" || status=$?
    [ "$status" -eq 1 ]
}
run_suite "audio-queue-reads" queue_level_read_once

# Android parity pieces from Dragon's Crown Pro PC: AudioOut conversion and AAudio ring, CA stores, installer writer.
mkdir "$tmp/android_parity_writer"
run_suite "android-parity" bash -c "
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O2 -pthread -I'$root/src' '$root/tests/audio_frames_tests.c' -lm \
        -o '$tmp/audio_frames_tests' &&
    timeout 30 '$tmp/audio_frames_tests' &&
    '$CC' -std=gnu11 -Wall -Wextra -Werror -O2 -pthread -I'$root/src' -I'$root/android/native' -I'$root/tests/android/host' \
        '$root/android/native/aaudio_sink.c' '$root/tests/aaudio_sink_tests.c' -o '$tmp/aaudio_sink_tests' &&
    timeout 30 '$tmp/aaudio_sink_tests' &&
    '$CXX' -std=gnu++20 -Wall -Wextra -Werror -O2 -I'$root/src' -I'$root/launcher' '$root/tests/android_parity_tests.cpp' \
        '$root/src/net/websocket.cpp' '$root/launcher/install_file_writer.cpp' -o '$tmp/android_parity_tests' &&
    timeout 30 '$tmp/android_parity_tests' '$root' '$tmp/android_parity_writer'
"

# The Android sides of the link symbols: locale, input focus, WAV decoding and the trophy chime on a fake AAudio sink.
mkdir "$tmp/android_link_sound"
run_suite "android-link" bash -c "
    '$CXX' -std=gnu++20 -Wall -Wextra -Werror -O2 -I'$root/src' -I'$root/android/native' -I'$root/gpu/shim' \
        '$root/tests/android_link_tests.cpp' -o '$tmp/android_link_tests' &&
    timeout 30 '$tmp/android_link_tests' '$tmp/android_link_sound'
"

# Android parity groups shared with tools/test.ps1: the same test sources, built for the Linux host.
run_suite "pre-rotation" bash -c "
    '$CXX' -std=c++20 -Wall -Wextra -Werror -O1 -I'$root/gpu/shim' -DSOS_SOURCE_DIR='\"$root\"' \
        '$root/tests/pre_rotation_tests.cpp' -o '$tmp/pre_rotation_tests' &&
    timeout 30 '$tmp/pre_rotation_tests'
"
run_suite "pixel-diagnostics" bash -c "
    '$CXX' -std=c++20 -Wall -Wextra -Werror -O1 -I'$root/gpu/shim' -DSOS_SOURCE_DIR='\"$root\"' \
        '$root/tests/pixel_diag_tests.cpp' -o '$tmp/pixel_diag_tests' &&
    (cd '$tmp' && timeout 30 '$tmp/pixel_diag_tests')
"
run_suite "issue84" bash -c "
    '$CXX' -std=c++20 -Wall -Wextra -Werror -O1 -I'$root/gpu/shim' -I'$root/gpu/shadps4' -DSOS_SOURCE_DIR='\"$root\"' \
        '$root/tests/issue84_tests.cpp' -o '$tmp/issue84_tests' &&
    timeout 30 '$tmp/issue84_tests'
"
run_suite "android-storage" bash -c "
    '$CXX' -std=c++23 -Wall -Wextra -Werror -O1 -pthread -DSOS_SOURCE_DIR='\"$root\"' -DSOS_PORT_VERSION='\"$port_version\"' \
        -I'$root/launcher' -I'$root/android/native' -I'$root/src' -I'$root/third_party/trg-launcher/include' $ssl_cflags \
        '$root/tests/android_storage_tests.cpp' '$root/android/native/game_storage.cpp' \
        '$root/android/native/install_session.cpp' '$root/launcher/updater/update_paths.cpp' \
        '$root/launcher/localization/ui_text.cpp' '$root/launcher/install_fs.cpp' '$root/launcher/install_lock.cpp' \
        '$root/launcher/pkg_extract.cpp' '$root/launcher/game_install.cpp' '$root/launcher/game_files.cpp' \
        '$root/launcher/game_profile.cpp' '$root/launcher/boot_image.cpp' '$root/launcher/build_diagnostics.cpp' \
        '$root/launcher/crypto_openssl.cpp' '$root/launcher/log_scrubber.cpp' \
        $ssl_libs $zlib_libs -o '$tmp/android_storage_tests' &&
    timeout 300 '$tmp/android_storage_tests'
"
# The Bug Report of the Android app: its package, then the way through a local service (mutations: tools/test_android_bug_report.ps1).
report_suite=android-bug-report
if [[ -z $report_node ]]; then
    report_suite=android-bug-report-package # not a pass of the whole suite
    selected android-bug-report && [[ -n $only ]] && only_patterns+=("$report_suite")
    skip_suite "android-bug-report" missing-dependency \
        "only its package is tested; the local service needs Node.js 22.13 or newer in this Linux, or in Windows under C:\\Program Files\\nodejs"
fi
run_suite "$report_suite" bash -c "
    mkdir '$tmp/android_report' &&
    '$CXX' -std=c++20 -Wall -Wextra -Werror -O1 -pthread -DSOS_PORT_VERSION='\"$port_version\"' \
        -I'$root/launcher' -I'$root/src' -I'$root/tests' $ssl_cflags \
        '$root/tests/android_bug_report_tests.cpp' '$root/launcher/bug_report.cpp' '$root/launcher/bug_report_link.cpp' \
        '$root/launcher/report_history.cpp' '$root/launcher/log_scrubber.cpp' '$root/launcher/game_profile.cpp' \
        '$root/launcher/localization/ui_text.cpp' '$root/launcher/crypto_openssl.cpp' '$root/src/net/json.cpp' \
        '$root/src/net/websocket.cpp' '$root/src/net/websocket_posix.cpp' '$root/src/net/report_link.cpp' \
        $ssl_libs -o '$tmp/android_bug_report_tests' &&
    timeout 60 '$tmp/android_bug_report_tests' '$root/tests/fixtures' '$tmp/android_report' &&
    { [[ -z '$report_node' ]] || bash '$root/tests/android_bug_report_service.sh' '$root' '$report_node' \
        '$tmp/android_bug_report_tests' '$tmp/android_report_service'; }
"
mkdir "$tmp/mobile_launcher"
mobile_objects=()
mobile_compile() {
    local flags=$1 source=$2 name=$3
    # shellcheck disable=SC2086
    "$CXX" $flags -I"$root/launcher" -I"$root/android/native" -I"$root/src" -I"$root/gpu/third_party/imgui" \
        -I"$root/third_party/trg-launcher/include" -c "$source" -o "$tmp/mobile_launcher/$name.o" || return 1
    mobile_objects+=("$tmp/mobile_launcher/$name.o")
}
mobile_launcher_suite() {
    local strict="-std=c++20 -Wall -Wextra -Werror -O1" name
    mobile_compile "$strict -DSOS_SOURCE_DIR=\"$root\"" "$root/tests/mobile_launcher_tests.cpp" mobile_launcher_tests || return 1
    for name in mobile_dialog android_driver_page; do mobile_compile "$strict" "$root/launcher/$name.cpp" "$name" || return 1; done
    mobile_compile "$strict" "$root/launcher/localization/ui_text.cpp" ui_text || return 1
    # The Game Storage page and the installer it plans for.
    local installer="-std=c++23 -Wall -Wextra -Werror -O1 -DSOS_PORT_VERSION=\"$port_version\" $ssl_cflags"
    for name in android_storage_page file_browser install_fs install_lock pkg_extract game_install game_files \
                game_profile boot_image build_diagnostics crypto_openssl log_scrubber; do
        mobile_compile "$installer" "$root/launcher/$name.cpp" "$name" || return 1
    done
    mobile_compile "$installer" "$root/android/native/game_storage.cpp" game_storage || return 1
    for name in imgui imgui_draw imgui_tables imgui_widgets; do
        mobile_compile "-std=c++17 -O1" "$root/gpu/third_party/imgui/$name.cpp" "$name" || return 1
    done
    for name in launcher headers settings platform; do
        mobile_compile "-std=c++17 -O1" "$root/third_party/trg-launcher/src/$name.cpp" "trg_$name" || return 1
    done
    # shellcheck disable=SC2086
    "$CXX" "${mobile_objects[@]}" $ssl_libs $zlib_libs -pthread -o "$tmp/mobile_launcher/mobile_launcher_tests" &&
        (cd "$tmp/mobile_launcher" && timeout 120 ./mobile_launcher_tests)
}
if [[ -f "$root/third_party/trg-launcher/include/trg/launcher.h" || -d "$root/third_party/trg-launcher/src" ]]; then
    run_suite "mobile-launcher" mobile_launcher_suite
else
    skip_suite "mobile-launcher" needs-build "third_party/trg-launcher is not fetched (the build fetches it)"
fi
# The icon test reads the game's files only when they are installed and reports NOT INSTALLED otherwise; the source
# mutations stay in tools/test.ps1.
run_suite "controller-icons" bash -c "
    '$CXX' -std=c++20 -Wall -Wextra -Werror -O2 -DSOS_SOURCE_DIR='\"$root\"' -I'$root/launcher' \
        '$root/tests/controller_icons_tests.cpp' '$root/launcher/controller_icons.cpp' '$root/launcher/icon_bundle.cpp' \
        -pthread -o '$tmp/controller_icons_tests' &&
    (cd '$tmp' && timeout 300 '$tmp/controller_icons_tests')
"
android_java_suite() {
    local src="$root/android/app/src/main/java/io/github/sonsofspartapc" kind name files=()
    while read -r kind name; do
        case $kind in
            main) files+=("$src/$name.java") ;;
            test) files+=("$root/tests/android/$name.java") ;;
        esac
    done < "$root/tests/android/java_test_sources.txt"
    mkdir -p "$tmp/android_java/classes" "$tmp/android_java/scratch" &&
        timeout 120 javac -encoding UTF-8 -d "$tmp/android_java/classes" "${files[@]}" &&
        timeout 120 java -cp "$tmp/android_java/classes" io.github.sonsofspartapc.AndroidDiagnosticsTests "$tmp/android_java/scratch"
}
if command -v javac >/dev/null && command -v java >/dev/null; then
    run_suite "android-java" android_java_suite
else
    skip_suite "android-java" missing-dependency "no JDK (javac); the same bytecode runs in tools/test.ps1"
fi
android_sdk_platform() {
    local sdk compile candidate
    compile=$(sed -n 's/^sos\.compileSdk=//p' "$root/android/gradle.properties" | tr -d '\r')
    for sdk in "${ANDROID_HOME:-}" "${ANDROID_SDK_ROOT:-}" "$HOME/Android/Sdk"; do
        candidate=$sdk/platforms/android-$compile/android.jar
        if [[ -n $sdk && -f $candidate ]]; then
            echo "$candidate"
            return 0
        fi
    done
    return 1
}
# Every app source against the SDK's android.jar (javac only, no Gradle).
android_javac_suite() {
    local classpath work="$tmp/android_javac"
    classpath=$(android_sdk_platform) || return 1
    mkdir -p "$work/classes" || return 1
    {
        printf 'package io.github.sonsofspartapc;\npublic final class BuildConfig {\n'
        sed -n "s/.*buildConfigField 'boolean', '\([A-Z_]*\)'.*/    public static final boolean \1 = true;/p
            s/.*buildConfigField 'String', '\([A-Z_]*\)'.*/    public static final String \1 = \"\";/p" "$root/android/app/build.gradle"
        printf '    public static final String VERSION_NAME = "";\n}\n'
    } > "$work/BuildConfig.java"
    find "$root/android/app/src/main/java" -name '*.java' -print0 |
        timeout 180 xargs -0 javac -encoding UTF-8 -proc:none --release 17 -classpath "$classpath" -d "$work/classes" "$work/BuildConfig.java"
}
if command -v javac >/dev/null && android_sdk_platform >/dev/null; then
    run_suite "android-javac" android_javac_suite
else
    skip_suite "android-javac" missing-dependency "no JDK or Android SDK platform; tools/test.ps1 compiles the same sources"
fi
# The TRG patch chain test is the PowerShell script tools/test.ps1 runs; it needs git and PowerShell 7.
if command -v pwsh >/dev/null && command -v git >/dev/null; then
    run_suite "trg-patches" timeout 300 pwsh -NoProfile -File "$root/tools/test_trg_patches.ps1"
else
    skip_suite "trg-patches" missing-dependency "PowerShell 7 (pwsh) is not installed; tools/test.ps1 runs the same script"
fi
# The Android tool scripts' device-free decisions under PowerShell 7, each in its own temporary directory.
android_pwsh_suite() {
    local script=$1 limit=$2 work status=0
    work=$(mktemp -d "${TMPDIR:-/tmp}/sos-android-pwsh-XXXXXX")
    timeout "$limit" pwsh -NoProfile -NonInteractive -File "$root/tests/android/$script" "$work" || status=$?
    case $work in "${TMPDIR:-/tmp}"/sos-android-pwsh-?*) rm -rf -- "$work" ;; esac
    return "$status"
}
if command -v pwsh >/dev/null; then
    run_suite "android-logs" android_pwsh_suite android_logs_tests.ps1 120
    run_suite "android-device" android_pwsh_suite android_device_tests.ps1 120
else
    for suite in android-logs android-device; do
        skip_suite "$suite" missing-dependency "PowerShell 7 (pwsh) is not installed; tools/test.ps1 runs the same script"
    done
fi
run_suite "validation-report" timeout 300 bash "$root/tests/validation_sh_tests.sh" "$root"
run_suite "test-cache" timeout 300 bash "$root/tests/test_cache_sh_tests.sh" "$root"
# The GPU shader harness: a run with a skipped part (no glslang, sirit, loader or device) counts as skipped, not passed.
gpu_harness() {
    bash "$root/tests/vulkan_compat_gpu_tests.sh" "$root" "$build_dir" "$tmp/vulkan_compat_gpu" | tee "$tmp/vulkan_compat_gpu.log"
}
gpu_shader_suite() { { ((host_tests)) || product_prepare sirit; } && gpu_harness; }
gpu_skipped() { grep -m1 '^[[:space:]]*\[skip\]' "$tmp/vulkan_compat_gpu.log" 2>/dev/null; }
if selected "vulkan-compat-gpu"; then
    echo "  [run]  vulkan-compat-gpu"
    gpu_begin=$(now_ms) gpu_status=0
    gpu_shader_suite || gpu_status=$?
    if ((gpu_status == 0)) && gpu_reason=$(gpu_skipped); then
        skip_suite "vulkan-compat-gpu" missing-dependency "${gpu_reason#*\[skip\] }"
    else
        linux_step vulkan-compat-gpu "$gpu_status" $(($(now_ms) - gpu_begin))
        if ((gpu_status == 0)); then echo "  [pass] vulkan-compat-gpu"; pass=$((pass + 1))
        else echo "  [fail] vulkan-compat-gpu"; fail=$((fail + 1)); fi
    fi
fi

# 13. Window lifecycle static checks (shutdown, display, cursor)
if command -v python3 >/dev/null; then
    for area in shutdown display cursor; do
        run_suite "lifecycle-$area" python3 -I "$root/scripts/window_lifecycle_check.py" --area "$area"
    done
    run_suite "graphics-state-source" python3 -I "$root/scripts/graphics_state_check.py"
    run_suite "cpu-tick" python3 -I "$root/scripts/cpu_tick_check.py"
    run_suite "feature-coverage" python3 -I -B "$root/scripts/feature_coverage.py" --check
    run_suite "localization" python3 -I "$root/tools/localization_audit.py"
    run_suite "localization-selftest" python3 -I "$root/tools/localization_audit.py" --self-test
fi

for name in ${only_patterns[@]+"${only_patterns[@]}"}; do
    [[ -n ${only_ran["p:$name"]:-} ]] || { echo "ERROR: --only: no suite is named $name" >&2; fail=$((fail + 1)); }
done
tc_report
echo "==> Linux headless test summary: PASS=$pass FAIL=$fail SKIPPED=$skipped CACHED=$tc_hits_cached"
(( fail == 0 )) || exit 1
