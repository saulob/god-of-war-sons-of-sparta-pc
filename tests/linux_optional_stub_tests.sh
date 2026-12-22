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
refusal=$(bash "$root/tools/linux-optional-stubs.sh" "$stubs" "$work/libuser.so.1" 2>&1)
check "the builder refuses an existing folder" not bash "$root/tools/linux-optional-stubs.sh" "$stubs" "$work/libuser.so.1"
check "the refusal says why" bash -c "[[ '$refusal' == *'OUTDIR must be a new absolute folder'* ]]"
check "the builder refuses a library without VA-API" not bash "$root/tools/linux-optional-stubs.sh" "$temp/none" "$real/libva.so.2"

# AppRun's own detection and stand-in logic, run as written.
sed -n '/^find_library() {/,/^}/p;/^host_has_soname() {/,/^}/p' "$root/packaging/linux/AppRun" >"$work/detect.sh"
sed -n '/^for soname in libva.so.2 libva-drm.so.2; do/,/^done/p' "$root/packaging/linux/AppRun" >"$work/standins.sh"
check "AppRun defines the detection functions" grep -q host_has_soname "$work/detect.sh"
check "AppRun has the stand-in loop" grep -q 'usr/lib/optional' "$work/standins.sh"
detect() { bash -c ". '$work/detect.sh'; LD_LIBRARY_PATH='$1'; host_has_soname '$2'"; }

# The real libraries hidden, the loader decides which host this is: with its own libva it loads (not run: the real library gets
# a call it was not written for), without one it refuses, which is what the stand-ins prevent.
mv "$real" "$temp/real_hidden"
resolved=$(env -i PATH="$PATH" LD_LIBRARY_PATH="" ldd "$work/main" 2>&1)
for soname in libva.so.2 libva-drm.so.2; do
    if [[ $resolved == *"$soname => /"* ]]; then loader=yes; else loader=no; fi
    if detect "" "$soname"; then apprun=yes; else apprun=no; fi
    check "AppRun and the loader agree on this host's $soname ($loader)" test "$loader" = "$apprun"
done
if [[ $resolved != *"libva.so.2 => /"* && $resolved != *"libva-drm.so.2 => /"* ]]; then
    check "without libva and without the stand-ins the library cannot load" bash -c "[[ '$(run_main "")' == *'cannot open shared object'* ]]"
else
    check "with this host's own libva the loader resolves the library without the stand-ins" bash -c "[[ '$resolved' != *'libva.so.2 => not found'* && '$resolved' != *'libva-drm.so.2 => not found'* ]]"
fi
text=$(run_main "$stubs/libva:$stubs/libva-drm")
check "with the stand-ins it loads and VA-API reports no display" bash -c "[[ '$text' == 'open=0 text='* ]]"
check "the stand-in error text is empty, not a wild pointer" bash -c "[[ '$text' == 'open=0 text=' ]]"
text=$(run_main "$temp/real_hidden:$stubs/libva:$stubs/libva-drm")
check "a real libva earlier in the path wins over the stand-ins" bash -c "[[ '$text' == 'open=1 text=real ok' ]]"
mv "$temp/real_hidden" "$real"

check "AppRun finds a library on LD_LIBRARY_PATH" detect "$real" libva.so.2
check "AppRun reports a missing library" not detect "$temp/empty" libsos-no-such-library.so.9

# A simulated host, the same on every machine: a library name no host has, and an ldconfig that lists it or does not.
fake=libsos-fake-optional.so.7
mkdir -p "$work/fakebin" "$work/app/usr/lib/optional/${fake%.so.*}"
printf '#!/bin/sh\n[ "$1" = "-p" ] || exit 1\ncat "$FAKE_LDCONFIG_LISTING"\n' >"$work/fakebin/ldconfig"
chmod +x "$work/fakebin/ldconfig"
printf '\t%s (libc6,x86-64) => /usr/lib/x86_64-linux-gnu/%s\n' "$fake" "$fake" >"$work/listing_present"
printf '\tlibother.so.1 (libc6,x86-64) => /usr/lib/x86_64-linux-gnu/libother.so.1\n\t%s (libc6) => /usr/lib/i386-linux-gnu/%s\n' "$fake" "$fake" >"$work/listing_absent"
sed "s/^for soname in libva.so.2 libva-drm.so.2; do/for soname in $fake; do/" "$work/standins.sh" >"$work/standins_fake.sh"
check "the simulated host loop names only the simulated library" grep -q "for soname in $fake" "$work/standins_fake.sh"
simulate() { # listing -> LD_LIBRARY_PATH after the loop, stderr included
    bash -c ". '$work/detect.sh'; . '$work/standins_fake.sh'; printf 'path=%s\n' \"\${LD_LIBRARY_PATH:-}\"" _ 2>&1
}
text=$(here="$work/app" PATH="$work/fakebin:$PATH" FAKE_LDCONFIG_LISTING="$work/listing_present" LD_LIBRARY_PATH="" simulate)
check "a host that lists the library gets no stand-in folder" bash -c "[[ '$text' == 'path=' ]]"
text=$(here="$work/app" PATH="$work/fakebin:$PATH" FAKE_LDCONFIG_LISTING="$work/listing_absent" LD_LIBRARY_PATH="" simulate)
check "a host that lacks the library gets its stand-in folder and a notice" bash -c "[[ '$text' == *'$fake (VA-API) not found'* && '$text' == *'path=$work/app/usr/lib/optional/${fake%.so.*}' ]]"
text=$(here="$work/app" PATH="$work/fakebin:$PATH" FAKE_LDCONFIG_LISTING="$work/listing_absent" LD_LIBRARY_PATH="/opt/own" simulate)
check "the stand-in folder is appended after the user's own path" bash -c "[[ '$text' == *'path=/opt/own:$work/app/usr/lib/optional/${fake%.so.*}' ]]"
cp "$real/libva.so.2" "$real/$fake"
text=$(here="$work/app" PATH="$work/fakebin:$PATH" FAKE_LDCONFIG_LISTING="$work/listing_absent" LD_LIBRARY_PATH="$real" simulate)
check "the same library found in a folder of LD_LIBRARY_PATH gets no stand-in" bash -c "[[ '$text' == 'path=$real' ]]"
check "AppRun appends the stand-in folders for the missing libraries only" grep -q 'usr/lib/optional/${soname%.so.\*}' "$root/packaging/linux/AppRun"

if ((failures)); then echo "optional-stubs: $failures check(s) failed"; exit 1; fi
echo "optional-stubs: all checks passed"
