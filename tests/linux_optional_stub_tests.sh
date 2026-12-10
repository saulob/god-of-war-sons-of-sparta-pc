#!/usr/bin/env bash
# The AppImage's optional VA-API stand-ins: a library linked against libva.so.2 and libva-drm.so.2 starts without them
# once tools/linux-optional-stubs.sh built the stand-ins, refuses to without, and the real libraries win when present.
# Uses small stand-in libraries only; no game, FFmpeg or GPU.
set -uo pipefail
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
temp=${1:?usage: tests/linux_optional_stub_tests.sh TEMP_FOLDER}
[[ $temp == /*/* && ! -e $temp ]] || { echo "TEMP_FOLDER must be a new absolute folder: $temp" >&2; exit 2; }
mkdir -p "$temp"
trap '[[ $temp == /*/* ]] && rm -rf -- "$temp"' EXIT
export CC=${CC:-clang}
failures=0
check() { # name command...
    local name=$1
    shift
    if "$@"; then echo "  [ok  ] $name"; else echo "  [FAIL] $name"; failures=$((failures + 1)); fi
}
not() { ! "$@"; }

real=$temp/real stubs=$temp/stubs work=$temp/work
mkdir -p "$real" "$work"
cat >"$work/va.c" <<'EOF'
const char* vaErrorStr(int status) { return status ? "real error" : "real ok"; }
int vaInitialize(void* display, int* major, int* minor) { (void)display; *major = 1; *minor = 22; return 0; }
int vaCreateSurfaces(void) { return 0; }
EOF
cat >"$work/vadrm.c" <<'EOF'
void* vaGetDisplayDRM(int fd) { return (void*)(long)(fd + 1); }
EOF
printf 'VA_API_0.33.0 { global: vaCreateSurfaces; };\n' >"$work/va.map"
"$CC" -shared -fPIC -Wl,-soname,libva.so.2 -Wl,--version-script="$work/va.map" -o "$real/libva.so.2" "$work/va.c" || { echo "cannot build the stand-in libva"; exit 2; }
"$CC" -shared -fPIC -Wl,-soname,libva-drm.so.2 -o "$real/libva-drm.so.2" "$work/vadrm.c" || exit 2
ln -s libva.so.2 "$real/libva.so"
ln -s libva-drm.so.2 "$real/libva-drm.so"

cat >"$work/user.c" <<'EOF'
const char* vaErrorStr(int);
int vaInitialize(void*, int*, int*);
int vaCreateSurfaces(void);
void* vaGetDisplayDRM(int);
int user_open(void) {
    int major = 0, minor = 0;
    return vaGetDisplayDRM(0) != 0 && vaCreateSurfaces() == 0 && vaInitialize(vaGetDisplayDRM(0), &major, &minor) == 0;
}
const char* user_text(void) { return vaErrorStr(0); }
EOF
"$CC" -shared -fPIC -Wl,-soname,libuser.so.1 -o "$work/libuser.so.1" "$work/user.c" -L"$real" -lva -lva-drm -Wl,-rpath,'$ORIGIN' ||
    { echo "cannot build the linked library"; exit 2; }
cat >"$work/main.c" <<'EOF'
#include <stdio.h>
int user_open(void);
const char* user_text(void);
int main(void) { printf("open=%d text=%s\n", user_open(), user_text()); return 0; }
EOF
"$CC" -o "$work/main" "$work/main.c" "$work/libuser.so.1" -Wl,-rpath,"$work" -Wl,-rpath-link,"$real" || exit 2

run_main() { env -i PATH="$PATH" LD_LIBRARY_PATH="$1" "$work/main" 2>&1; }

check "the stand-in builder accepts the linked library" bash "$root/tools/linux-optional-stubs.sh" "$stubs" "$work/libuser.so.1"
check "one stand-in per VA-API library" test -f "$stubs/libva/libva.so.2" -a -f "$stubs/libva-drm/libva-drm.so.2"
check "a stand-in has no dependency of its own" not bash -c "readelf -d '$stubs/libva/libva.so.2' | grep -q '(NEEDED)'"
check "the builder refuses an existing folder" not bash "$root/tools/linux-optional-stubs.sh" "$stubs" "$work/libuser.so.1"
check "the builder refuses a library without VA-API" not bash "$root/tools/linux-optional-stubs.sh" "$temp/none" "$real/libva.so.2"

# Neither the real libraries nor the stand-ins: the loader refuses, which is what the stand-ins prevent.
mv "$real" "$temp/real_hidden"
text=$(run_main "")
if [[ $text == *'cannot open shared object'* ]]; then
    echo "  [ok  ] without libva and without the stand-ins the library cannot load"
elif ldconfig -p 2>/dev/null | grep -q 'libva\.so\.2 '; then
    echo "  [skip] this host has its own libva.so.2, so the missing-library control cannot run"
else
    echo "  [FAIL] without libva and without the stand-ins the library loaded"
    failures=$((failures + 1))
fi
text=$(run_main "$stubs/libva:$stubs/libva-drm")
check "with the stand-ins it loads and VA-API reports no display" bash -c "[[ '$text' == 'open=0 text='* ]]"
check "the stand-in error text is empty, not a wild pointer" bash -c "[[ '$text' == 'open=0 text=' ]]"
text=$(run_main "$temp/real_hidden:$stubs/libva:$stubs/libva-drm")
check "a real libva earlier in the path wins over the stand-ins" bash -c "[[ '$text' == 'open=1 text=real ok' ]]"
mv "$temp/real_hidden" "$real"

# AppRun's own detection, run as written.
sed -n '/^find_library() {/,/^}/p;/^host_has_soname() {/,/^}/p' "$root/packaging/linux/AppRun" >"$work/detect.sh"
check "AppRun defines the detection functions" grep -q host_has_soname "$work/detect.sh"
detect() { bash -c ". '$work/detect.sh'; LD_LIBRARY_PATH='$1'; host_has_soname '$2'"; }
check "AppRun finds a library on LD_LIBRARY_PATH" detect "$real" libva.so.2
check "AppRun reports a missing library" not detect "$temp/empty" libsos-no-such-library.so.9
check "AppRun appends the stand-in folders for the missing libraries only" grep -q 'usr/lib/optional/${soname%.so.\*}' "$root/packaging/linux/AppRun"

if ((failures)); then echo "optional-stubs: $failures check(s) failed"; exit 1; fi
echo "optional-stubs: all checks passed"
