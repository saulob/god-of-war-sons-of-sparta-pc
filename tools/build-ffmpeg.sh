#!/usr/bin/env bash
# Builds the FFmpeg pinned in gpu/ffmpeg.txt into PREFIX. tools\build.ps1 runs it in MSYS2 CLANG64 and tools/build.sh on
# Linux. Nothing is rebuilt while PREFIX holds the unchanged build of the current pin and script.
#
#   tools/build-ffmpeg.sh PREFIX [WORK]     WORK keeps the downloaded tarball (default: a temporary folder)
#   tools/build-ffmpeg.sh --check PREFIX    fails unless PREFIX holds that build
#   tools/build-ffmpeg.sh --preflight       fails, naming what to install, unless the host can build it; installs nothing
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
die() { echo "ERROR: $*" >&2; exit 1; }
to_unix() { if command -v cygpath >/dev/null; then cygpath -u "$1"; else printf '%s' "$1"; fi; }

check_only=0 preflight_only=0
if [[ ${1:-} == --check ]]; then check_only=1; shift; fi
if [[ ${1:-} == --preflight ]]; then preflight_only=1; shift; fi
if ((preflight_only)); then
    prefix=/preflight
else
    prefix=$(to_unix "${1:?usage: tools/build-ffmpeg.sh [--check|--preflight] PREFIX [WORK]}")
    [[ $prefix == /* ]] || die "PREFIX must be an absolute path: $prefix"
    prefix=$(realpath -m -- "$prefix")
fi
pin=$root/gpu/ffmpeg.txt
field() { awk -v key="$1" '{ gsub(/\r/, "") } $1 == key { $1 = ""; sub(/^ /, ""); print }' "$pin"; }
version=$(field version) url=$(field url) sha256=$(field sha256) license=$(field license)
[[ -n $version && $url == https://* && $sha256 =~ ^[0-9a-f]{64}$ ]] || die "$pin needs version, an https url and sha256"
[[ -n $license ]] || die "$pin needs the license FFmpeg's configure must report"
jobs=${FFMPEG_JOBS:-4}
[[ $jobs =~ ^[1-9][0-9]?$ ]] || die "FFMPEG_JOBS must be 1-99: $jobs"
case $(uname -s) in
    MINGW*|MSYS*) platform=windows ;;
    Linux) platform=linux ;;
    *) die "Unsupported system: $(uname -s)" ;;
esac
cc=${CC:-clang}
read -r -a options <<<"$(field configure) $(field "$platform")"

# Everything the build needs from the host, reported together before anything is downloaded or compiled.
preflight() {
    local tool package missing=() packages=()
    for tool in curl tar xz make nasm sha256sum "$cc"; do
        command -v "$tool" >/dev/null && continue
        missing+=("$tool")
        case $tool in
            xz) package=xz-utils ;;
            sha256sum) package=coreutils ;;
            clang) package=clang ;;
            *) package=$tool ;;
        esac
        packages+=("$package")
    done
    if grep -qE 'https://\S+\.tar\.bz2( |$)' "$pin" && ! command -v bzip2 >/dev/null; then
        missing+=(bzip2) packages+=(bzip2)
    fi
    if [[ $platform == linux ]]; then
        if ! command -v pkg-config >/dev/null; then
            missing+=(pkg-config) packages+=(pkg-config)
        elif [[ " ${options[*]} " == *" --enable-vaapi "* ]] && ! pkg-config --exists 'libva >= 1.0.0' libva-drm; then
            missing+=("libva and libva-drm development files (pkg-config)") packages+=(libva-dev)
        fi
    fi
    ((${#missing[@]} == 0)) && return 0
    echo "ERROR: the FFmpeg build is missing: ${missing[*]}" >&2
    echo "Install it, for example on Debian or Ubuntu: sudo apt install ${packages[*]}" >&2
    exit 1
}
if ((preflight_only)); then
    preflight
    echo "FFmpeg $version build tools are present"
    exit 0
fi

stamp=$prefix/share/licenses/ffmpeg/dcp-build.stamp
libraries=$prefix/share/licenses/ffmpeg/dcp-libs.sha256
sha256_of() { sha256sum <"$1" | cut -d' ' -f1; }
expected=$(sha256_of "$pin")-$(sha256_of "${BASH_SOURCE[0]}")
is_current() {
    [[ -f $stamp && $(<"$stamp") == "$expected" && -s $libraries ]] &&
        (cd "$prefix" && sha256sum -c --status "$libraries" 2>/dev/null)
}
if is_current; then
    echo "FFmpeg $version is current in $prefix"
    exit 0
fi
((check_only)) && die "$prefix does not hold the FFmpeg $version of gpu/ffmpeg.txt and tools/build-ffmpeg.sh"

# PREFIX is replaced as a whole: only a folder of an earlier build, or an empty one, may be.
[[ $prefix != / && "$root/" != "$prefix"/* ]] || die "PREFIX must not contain the repository: $prefix"
if [[ -e $prefix && ! -f $stamp ]] && { [[ ! -d $prefix ]] || [[ -n $(ls -A -- "$prefix") ]]; }; then
    die "$prefix holds files tools/build-ffmpeg.sh did not install"
fi
preflight

if [[ -n ${2:-} ]]; then
    work=$(to_unix "$2")
    [[ $work == /*/* ]] || die "WORK must be an absolute folder below the root: $work"
    mkdir -p "$work"
else
    work=$(mktemp -d)
    trap '[[ $work == /*/* ]] && rm -rf -- "$work"' EXIT
fi
fetch() { # url sha256 file
    if ! echo "$2  $3" | sha256sum -c --status - 2>/dev/null; then
        local cached=${UB_DL_CACHE:+$UB_DL_CACHE/$2}
        if [[ -n $cached && -f $cached ]] && echo "$2  $cached" | sha256sum -c --status - 2>/dev/null; then
            cp -f -- "$cached" "$3.part"
        else
            echo "Fetching $1"
            curl -fsSL --retry 3 -o "$3.part" "$1"
        fi
        echo "$2  $3.part" | sha256sum -c --status - ||
            { rm -f "$3.part"; die "$1 does not match the SHA-256 in gpu/ffmpeg.txt"; }
        mv -f "$3.part" "$3"
        if [[ -n $cached && ! -f $cached ]]; then
            { mkdir -p -- "$UB_DL_CACHE" && cp -f -- "$3" "$cached.part.$$" && mv -f -- "$cached.part.$$" "$cached"; } || true
        fi
    fi
}
tarball=$work/ffmpeg-$version.tar.xz
fetch "$url" "$sha256" "$tarball"
# dep NAME PLATFORMS URL SHA256: the build inputs of this platform, fetched beside FFmpeg's tarball.
declare -A dep_file=()
while read -r name platforms dep_url dep_sha256; do
    [[ ,$platforms, == *,"$platform",* ]] || continue
    [[ $name =~ ^[a-z0-9]+$ && $dep_url == https://* && $dep_sha256 =~ ^[0-9a-f]{64}$ ]] ||
        die "$pin has a malformed dep line for $name"
    dep_file[$name]=$work/$name-${dep_sha256:0:16}.tar
    fetch "$dep_url" "$dep_sha256" "${dep_file[$name]}"
done < <(awk '{ gsub(/\r/, "") } $1 == "dep" { $1 = ""; sub(/^ /, ""); print }' "$pin")
# A scanner can briefly hold files of an interrupted build: retry the removal, then stop rather than mix old and new sources.
discard() {
    local attempt
    [[ $1 == /*/* ]] || die "Refusing to remove $1"
    for attempt in 1 2 3 4 5; do
        rm -rf -- "$1" 2>/dev/null
        [[ -e $1 ]] || return 0
        sleep 2
    done
    die "Could not remove $1"
}
discard "$work/build"
discard "$work/install"
src=$work/build/src
mkdir -p "$src"
tar -xJf "$tarball" -C "$src" --strip-components=1
[[ -f $src/configure && -f $src/LICENSE.md ]] || die "$tarball did not extract into $src"
cd "$work/build"

# The inputs reach FFmpeg's configure through the environment: its arguments are stored in the libraries.
dep_prefix=$work/build/deps
dep_native=$dep_prefix
[[ $platform == windows ]] && dep_native=$(cygpath -m "$dep_prefix")
dep_notices=$work/build/dep-notices
mkdir -p "$dep_prefix/include" "$dep_prefix/lib/pkgconfig" "$dep_notices"
first_comment() { awk '/\/\*/ { on = 1 } on { print } on && /\*\// { exit }' "$1"; }
for name in "${!dep_file[@]}"; do
    dir=$work/build/$name
    mkdir -p "$dir"
    tar -xf "${dep_file[$name]}" -C "$dir" --strip-components=1
    case $name in
        nvheaders)
            make -C "$dir" install PREFIX="$dep_native" >/dev/null
            first_comment "$dir/include/ffnvcodec/nvEncodeAPI.h" >"$dep_notices/nv-codec-headers.txt" ;;
        amfheaders)
            cp -R "$dir/AMF" "$dep_prefix/include/"
            first_comment "$dir/AMF/core/Version.h" >"$dep_notices/AMF-headers.txt" ;;
        x264)
            x264_options=(--prefix="$dep_native" --enable-static --enable-pic --disable-cli --disable-opencl --bit-depth=8
                --chroma-format=420 --disable-avs --disable-swscale --disable-lavf --disable-ffms --disable-gpac --disable-lsmash)
            if [[ $platform == windows ]]; then
                x264_options+=(--host=x86_64-w64-mingw32)
                export AR=llvm-ar RANLIB=llvm-ranlib STRIP=llvm-strip
            fi
            (cd "$dir" && CC=$cc ./configure "${x264_options[@]}" >configure.log 2>&1) ||
                { tail -40 "$dir/configure.log" >&2; die 'x264 configure failed'; }
            make -C "$dir" -j"$jobs" >"$dir/make.log" 2>&1 || { tail -40 "$dir/make.log" >&2; die 'x264 build failed'; }
            make -C "$dir" install-lib-static >/dev/null 2>&1 || die 'x264 install failed'
            cp -f "$dir/COPYING" "$dep_notices/x264-COPYING.txt" ;;
        *) die "gpu/ffmpeg.txt names an unknown dep: $name" ;;
    esac
done
# MSYS2 converts this POSIX list for the Windows pkgconf; the .pc files already hold Windows paths.
export PKG_CONFIG_PATH="$dep_prefix/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
export CPATH="$dep_native/include"
# On Windows pkgconf drops the -L of a folder listed in LIBRARY_PATH and clang for MinGW ignores the variable, which links x264 from MSYS2.
[[ $platform == windows ]] || export LIBRARY_PATH="$dep_native/lib"

echo "Building FFmpeg $version ($platform) into $prefix"
# The libraries carry their configure line and source file names. Sources in ./src make configure use the relative
# path "src", and a neutral prefix keeps the install folder out of them.
src/configure --prefix=/ffmpeg --cc="$cc" "${options[@]}" >configure.log 2>&1 ||
    { tail -40 configure.log >&2; die 'FFmpeg configure failed'; }
grep -qxF "License: $license" configure.log || die "FFmpeg was not configured as $license"
make -j"$jobs" >make.log 2>&1 || { tail -40 make.log >&2; die 'FFmpeg build failed'; }
make install DESTDIR="$work/install" >install.log 2>&1 || { tail -20 install.log >&2; die 'FFmpeg install failed'; }
staged=$work/install/ffmpeg
# pkgconf and clang are Windows programs there: they need the prefix as S:/...
pc_prefix=$prefix
needles=("$work" "$prefix")
if [[ $platform == windows ]]; then
    pc_prefix=$(cygpath -m "$prefix")
    needles+=("$(cygpath -m "$work")" "$pc_prefix")
fi
sed -i "s|=/ffmpeg|=$pc_prefix|g" "$staged"/lib/pkgconfig/libav*.pc "$staged"/lib/pkgconfig/libsw*.pc
! grep -qE '(=|-[IL])/ffmpeg(/|$)' "$staged"/lib/pkgconfig/*.pc || die 'pkg-config files still name /ffmpeg'
# Static x264 is inside libavcodec: its build folder is only a leftover of the private link flags.
sed -i -e "s|-L$dep_native/lib||g" -e "s|-I$dep_native/include||g" "$staged"/lib/pkgconfig/*.pc
! grep -qF -- "$work" "$staged"/lib/pkgconfig/*.pc || die 'pkg-config files name the build folder'
built=()
for lib in "$staged"/bin/av*.dll "$staged"/bin/sw*.dll "$staged"/lib/*.dll.a "$staged"/lib/libav*.so.* "$staged"/lib/libsw*.so.*; do
    [[ -f $lib && ! -L $lib ]] || continue
    built+=("${lib#"$staged"/}")
    for needle in "${needles[@]}"; do
        ! grep -aqF -- "$needle" "$lib" || die "$lib names the folder $needle"
    done
done
((${#built[@]} >= 5)) || die "FFmpeg installed only ${built[*]:-no libraries}"
inspector=$(command -v llvm-objdump || command -v objdump) || die 'Missing llvm-objdump or objdump'
for lib in "${built[@]}"; do
    [[ $lib == *.dll.a ]] && continue
    dynamic=$("$inspector" -p "$staged/$lib") || die "$inspector failed on $lib"
    ! grep -qE '(DLL Name:|NEEDED).*x264' <<<"$dynamic" || die "$lib links x264 dynamically; it must be static"
done
licenses=$staged/share/licenses/ffmpeg
mkdir -p "$licenses"
cp -f "$src/LICENSE.md" "$src/COPYING.LGPLv2.1" "$licenses/"
if [[ $license == GPL* ]]; then cp -f "$src/COPYING.GPLv2" "$licenses/"; fi
cp -f "$dep_notices"/* "$licenses/" 2>/dev/null || true
printf '%s\n%s\n' "FFmpeg $version, $url (SHA-256 $sha256)" "./configure ${options[*]}" >"$licenses/BUILD.txt"
(cd "$staged" && sha256sum -- "${built[@]}") >"$licenses/dcp-libs.sha256"
printf '%s' "$expected" >"$licenses/dcp-build.stamp"

mkdir -p "$(dirname -- "$prefix")"
discard "$prefix.new"
cp -a "$staged" "$prefix.new"
discard "$prefix"
mv -- "$prefix.new" "$prefix"
discard "$work/install"
is_current || die "$prefix does not match the build just installed"
echo "FFmpeg $version installed in $prefix"
