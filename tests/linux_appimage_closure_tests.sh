#!/usr/bin/env bash
# The AppImage's library closure, with tools/package-linux.sh's own code over small libraries laid out as the pinned FFmpeg
# (versioned files behind SONAME links, no RPATH): the walk, the RPATH patching, the AppDir check and a run without any
# development folder; then --package-only of tools/package-release-linux.sh. No game, FFmpeg or GPU.
#
#   tests/linux_appimage_closure_tests.sh TEMP_FOLDER [package-linux.sh]
set -uo pipefail
exec 2>&1
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
temp=${1:?usage: tests/linux_appimage_closure_tests.sh TEMP_FOLDER [package-linux.sh]}
script=${2:-$root/tools/package-linux.sh}
[[ $temp == /*/* && ! -e $temp ]] || { echo "TEMP_FOLDER must be a new absolute folder: $temp"; exit 2; }
for tool in clang patchelf readelf ldd perl rsync; do
    command -v "$tool" >/dev/null || { echo "missing $tool"; exit 2; }
done
mkdir -p "$temp"
trap '[[ $temp == /*/* ]] && rm -rf -- "$temp"' EXIT

cases=0 failures=0
check() { # name command...
    local name=$1
    shift
    cases=$((cases + 1))
    if "$@"; then echo "  [ok  ] $name"; else echo "  [FAIL] $name"; failures=$((failures + 1)); fi
}

die() { echo "ERROR: $*" >&2; exit 1; }
eval "$(sed -n '/^is_host_lib() {/,/^}/p;/^check_closure() {/,/^}/p' "$script")"
walk=$(sed -n '/^# Bundle non-host shared libraries/,/^done$/p;/^# Enforce DT_RPATH/,/^# Compute GLIBCXX/p' "$script")
# A subshell each, so that die ends only the step.
package() ( set -euo pipefail; appdir=$1 ff_prefix=$2; eval "$walk" )
closure() ( set -euo pipefail; check_closure "$1" )

compile() { clang "$@" || { echo "cannot build the fixtures"; exit 2; }; }
library() { # folder file soname source libraries...
    printf '%s\n' "$4" >"$temp/source.c"
    compile -shared -fPIC -Wl,-soname,"$3" -o "$1/$2" "$temp/source.c" -Wl,--no-as-needed "${@:5}"
    [[ $2 == "$3" ]] || ln -s "$2" "$1/$3"
}
host=$temp/host
mkdir -p "$host"
library "$host" libva.so.2 libva.so.2 'int vaInitialize(void) { return 0; }'
ffmpeg() { # folder value
    mkdir -p "$1"
    library "$1" libavutil.so.60.1.100 libavutil.so.60 "int avutil_fn(void) { return $2; }"
    library "$1" libavcodec.so.62.1.100 libavcodec.so.62 \
        'int avutil_fn(void); int vaInitialize(void); int avcodec_fn(void) { return avutil_fn() + vaInitialize(); }' \
        "$1/libavutil.so.60" "$host/libva.so.2"
    library "$1" libavformat.so.62.1.100 libavformat.so.62 \
        'int avutil_fn(void); int avcodec_fn(void); int avformat_fn(void) { return avcodec_fn() + avutil_fn(); }' \
        "$1/libavcodec.so.62" "$1/libavutil.so.60" -Wl,-rpath-link,"$host"
}
program() { # output link-folder runpath
    printf 'int avformat_fn(void); int avcodec_fn(void); int avutil_fn(void);\n%s\n' \
        'int main(void) { return avformat_fn() == 2 && avcodec_fn() && avutil_fn() ? 0 : 1; }' >"$temp/program.c"
    compile -o "$1" "$temp/program.c" "$2/libavformat.so.62" "$2/libavcodec.so.62" "$2/libavutil.so.60" \
        -Wl,--enable-new-dtags -Wl,-rpath,"$3:$host" -Wl,-rpath-link,"$2:$host"
}
stage() { # appdir program
    mkdir -p "$1/usr/bin" "$1/usr/lib/compat"
    cp "$2" "$1/usr/bin/sons_of_sparta"
}

prefix=$temp/ffmpeg/lib foreign=$temp/foreign/lib broken=$temp/broken/lib
ffmpeg "$prefix" 1
ffmpeg "$foreign" 7
program "$temp/pinned" "$prefix" "$prefix"
program "$temp/linked-elsewhere" "$prefix" "$foreign"
ffmpeg "$broken" 1
program "$temp/incomplete-program" "$broken" "$broken"
patchelf --add-needed libgone.so.1 "$broken/libavutil.so.60.1.100"

walked() { # appdir
    local so
    for so in libavformat.so.62 libavcodec.so.62 libavutil.so.60; do
        [[ -f $1/usr/lib/$so && ! -L $1/usr/lib/$so ]] || return 1
    done
    [[ ! -e $1/usr/lib/libva.so.2 ]]
}
refused() { # expected-message code output
    (($2 != 0)) && [[ $3 == *"$1"* ]] || { printf '%s\n' "$3" | tail -n 3; return 1; }
}
runs() { env -i LD_LIBRARY_PATH="$host" "$1/usr/bin/sons_of_sparta"; }

app=$temp/app
stage "$app" "$temp/pinned"
output=$(package "$app" "$temp/ffmpeg" 2>&1); code=$?
((code == 0)) || printf '%s\n' "$output" | tail -n 3
check 'transitive FFmpeg libraries are bundled as files, VA-API stays the host'\''s' walked "$app"
check 'the packaged AppDir passes its closure check' closure "$app"

stage "$temp/elsewhere" "$temp/linked-elsewhere"
output=$(package "$temp/elsewhere" "$temp/ffmpeg" 2>&1); code=$?
check 'a binary linked to another FFmpeg is refused' refused 'not from the pinned FFmpeg' "$code" "$output"

stage "$temp/caller" "$temp/pinned"
output=$(export LD_LIBRARY_PATH=$foreign; package "$temp/caller" "$temp/ffmpeg" 2>&1); code=$?
caller_path() { ((code == 0)) && runs "$temp/caller"; }
check "the caller's LD_LIBRARY_PATH does not reach the walk" caller_path

stage "$temp/incomplete" "$temp/incomplete-program"
output=$(package "$temp/incomplete" "$temp/broken" 2>&1); code=$?
check 'a library nobody has stops the walk' refused 'unresolved library' "$code" "$output"

moved=$temp/moved
mv "$app" "$moved"
rm -rf -- "$temp/ffmpeg" "$temp/foreign"
relocated() { runs "$moved" && closure "$moved"; }
check 'it runs from another folder with no development folder left' relocated

runpath() { patchelf --remove-rpath "$1" && patchelf --set-rpath "$2" "$1"; }
absolute() { patchelf --force-rpath --set-rpath '$ORIGIN:/usr/local/lib' "$1"; }
linked() { mv "$1" "$1.1" && ln -s "${1##*/}.1" "$1"; }
# e_machine of another architecture: readelf still reads it, the loader passes over it.
foreign_machine() { printf '\xb7\x00' | dd of="$1" bs=1 seek=18 conv=notrunc status=none; }
rejects() { # name expected-message command...
    local name=$1 expected=$2 copy=$temp/copy output code
    shift 2
    rm -rf -- "$copy"
    cp -a "$moved" "$copy"
    (cd "$copy/usr" && "$@") || { check "$name: could not break the copy" false; return; }
    output=$(closure "$copy" 2>&1); code=$?
    check "$name" refused "$expected" "$code" "$output"
}
rejects 'a missing transitive library' 'does not carry' rm lib/libavutil.so.60
rejects 'a bundled library without RPATH' 'lacks DT_RPATH' patchelf --remove-rpath lib/libavformat.so.62
rejects 'RUNPATH on a bundled library' 'lacks DT_RPATH' runpath lib/libavcodec.so.62 '$ORIGIN'
rejects 'RUNPATH on the binary' 'lacks DT_RPATH' runpath bin/sons_of_sparta '$ORIGIN/../lib'
rejects 'an absolute search path' 'outside the AppImage' absolute lib/libavcodec.so.62
rejects 'a SONAME other than the file name' 'another SONAME' patchelf --set-soname libavutil.so.59 lib/libavutil.so.60
rejects 'a symbolic link' 'Symbolic link' linked lib/libavutil.so.60
rejects 'a library the loader cannot use' 'does not load' foreign_machine lib/libavutil.so.60

checks_appdir() { sed -n '/^check_appdir() {/,/^}/p' "$script" | grep -qxF '    check_closure "$dir"'; }
check 'check_appdir runs the closure check' checks_appdir

repo=$temp/repo log=$temp/release.log
mkdir -p "$repo/tools" "$repo/packaging/linux"
cp "$root/tools/package-release-linux.sh" "$repo/tools/"
printf 'project(sons_of_sparta_pc VERSION 1.2.3 LANGUAGES C)\n' >"$repo/CMakeLists.txt"
touch "$repo/packaging/linux/AppRun"
echo 'echo "build $*" >>"$SOS_FIXTURE_LOG"' >"$repo/tools/build.sh"
cat >"$repo/tools/package-linux.sh" <<'EOF'
echo package >>"$SOS_FIXTURE_LOG"
dist=$(cd -- "$(dirname -- "$0")/.." && pwd)/dist
name=SonsOfSpartaPC-v1.2.3-x86_64
mkdir -p "$dist/$name-symbols"
cd "$dist" && echo image >"$name.AppImage" && sha256sum "$name.AppImage" >"$name.AppImage.sha256"
EOF
released() { # expected-log option...
    local expected=$1
    shift
    rm -rf -- "$repo/dist" "$temp/mirror" "$log"
    env UB_RUN_ID=fixture SOS_WSL_MIRROR="$temp/mirror" SOS_FIXTURE_LOG="$log" \
        bash "$repo/tools/package-release-linux.sh" "$@" >/dev/null &&
        [[ $(<"$log") == "$expected" && -f $repo/dist/SonsOfSpartaPC-v1.2.3-x86_64.AppImage ]]
}
check '--package-only builds without the tests and packages' released $'build --release\npackage' --package-only
check 'without options the tests run' released $'build --release --test\npackage'
unknown_option() { ! released '' --bogus >/dev/null && [[ ! -e $log ]]; }
check 'an unknown option builds nothing' unknown_option

echo "appimage closure: $cases cases, $failures failed"
exit $((failures > 0))
