#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Builds the FFmpeg release pinned in gpu/ffmpeg.txt as static libraries for one Android ABI: the game's videos (AvPlayer:
# MP4 with H.264, HEVC and AAC), Remote Play's H.264 decoder and the host's H.264 encoders: the device's MediaCodec
# (through the NDK, nothing bundled) and the pinned x264 as the software fallback, which makes this FFmpeg
# GPL-2.0-or-later as on desktop. Run by tools/build-android.ps1 in an MSYS2 login shell; also works on Linux with a
# Linux NDK.
#   bash tools/build-ffmpeg-android.sh <ndk> <arm64-v8a|x86_64> <api> <jobs> <work> <prefix>
set -euo pipefail
die() { echo "error: $*" >&2; exit 1; }
[ $# -eq 6 ] || { echo "usage: $0 <ndk> <arm64-v8a|x86_64> <api> <jobs> <work> <prefix>" >&2; exit 2; }
to_posix() { if command -v cygpath > /dev/null; then cygpath -u "$1"; else printf '%s\n' "$1"; fi; }
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
ndk=$(to_posix "$1") abi=$2 api=$3 jobs=$4 work=$(to_posix "$5") prefix=$(to_posix "$6")
case $abi in
    arm64-v8a) triple=aarch64-linux-android arch=aarch64 ;;
    x86_64) triple=x86_64-linux-android arch=x86_64 ;;
    *) die "unsupported ABI $abi" ;;
esac
case $api$jobs in *[!0-9]*) die "api and jobs must be numbers" ;; esac
[[ $work == /*/* && $prefix == /*/* ]] || die "work and prefix must be absolute folders below the root"
[[ "$root/" != "$prefix"/* && "$root/" != "$work"/* ]] || die "work and prefix must not contain the repository"

pin=$root/gpu/ffmpeg.txt
field() { awk -v key="$1" '{ gsub(/\r/, "") } $1 == key { $1 = ""; sub(/^ /, ""); print }' "$pin"; }
version=$(field version) url=$(field url) sha256=$(field sha256)
[[ -n $version && $url == https://* && $sha256 =~ ^[0-9a-f]{64}$ ]] || die "$pin needs version, an https url and sha256"
read -r x264_url x264_sha256 < <(awk '{ gsub(/\r/, "") } $1 == "dep" && $2 == "x264" { print $4, $5 }' "$pin")
[[ ${x264_url:-} == https://* && ${x264_sha256:-} =~ ^[0-9a-f]{64}$ ]] || die "$pin needs a dep line for x264"
for tool in curl tar xz bzip2 make sha256sum awk sed pkg-config; do
    command -v "$tool" > /dev/null || die "missing $tool"
done
# configure also compiles for the build machine (default gcc, which the MSYS2 shell lacks); choose it before the NDK is on PATH.
host_cc=$(command -v /clang64/bin/clang || command -v clang || command -v gcc) ||
    die 'no host C compiler: install the MSYS2 CLANG64 toolchain (tools\setup.ps1)'

host=$(ls "$ndk/toolchains/llvm/prebuilt" 2> /dev/null | head -n 1)
bin=$ndk/toolchains/llvm/prebuilt/$host/bin
[ -n "$host" ] && [ -d "$bin" ] || die "no NDK toolchain under $ndk"
unset CC CXX CPP AR RANLIB NM STRIP CFLAGS CXXFLAGS CPPFLAGS LDFLAGS LDLIBS MAKEFLAGS MFLAGS PKG_CONFIG_PATH
export PATH=$bin:$PATH
# The NDK's <triple><api>-clang is a .cmd script on Windows hosts that make cannot run; this is the same compiler call.
cc="clang --target=$triple$api"
echo '#include <stdio.h>' | $cc -E -x c - > /dev/null || die "$cc does not find the Android sysroot headers"

options=(--prefix=/ffmpeg --enable-cross-compile --target-os=android --arch=$arch --host-cc="$host_cc" --cc="$cc" --cxx="clang++ --target=$triple$api"
    --ar=llvm-ar --nm=llvm-nm --ranlib=llvm-ranlib --strip=llvm-strip --enable-pic --enable-static --disable-shared
    --disable-everything --disable-autodetect --disable-programs --disable-doc --disable-network --disable-avdevice
    --disable-avfilter --disable-debug --enable-pthreads --enable-decoder=h264,hevc,aac --enable-parser=h264,hevc,aac
    --enable-demuxer=mov --enable-protocol=file --extra-cflags=-fPIC --enable-gpl --enable-libx264 --enable-jni
    --enable-mediacodec --enable-encoder=libx264,h264_mediacodec --enable-bsf=h264_metadata --pkg-config-flags=--static)
x264_options=(--host=$triple --enable-static --enable-pic --disable-cli --disable-opencl --bit-depth=8 --chroma-format=420
    --disable-avs --disable-swscale --disable-lavf --disable-ffms --disable-gpac --disable-lsmash)
# Assembly for x86_64 needs nasm; the development ABI goes without it.
if [ "$arch" = x86_64 ]; then
    options+=(--disable-x86asm)
    x264_options+=(--disable-asm)
fi

stamp_text="ffmpeg=$version sha256=$sha256 x264=$x264_sha256 abi=$abi api=$api script=$(sha256sum < "${BASH_SOURCE[0]}" | cut -d' ' -f1)"
stamp=$prefix/sos-ffmpeg-android.txt
libs=(avformat avcodec swscale swresample avutil x264)
current() {
    [[ -f $stamp && $(< "$stamp") == "$stamp_text" ]] || return 1
    for lib in "${libs[@]}"; do [[ -f $prefix/lib/lib$lib.a ]] || return 1; done
}
if current; then echo "FFmpeg $version for $abi is current in $prefix"; exit 0; fi
if [[ -e $prefix && ! -f $stamp ]] && [[ -n $(ls -A -- "$prefix" 2> /dev/null) ]]; then
    die "$prefix holds files this script did not install"
fi

mkdir -p "$work"
tarball=$work/ffmpeg-$version.tar.xz
if ! echo "$sha256  $tarball" | sha256sum -c --status - 2> /dev/null; then
    echo "Fetching $url"
    curl -fsSL --retry 3 -o "$tarball.part" "$url"
    echo "$sha256  $tarball.part" | sha256sum -c --status - || { rm -f "$tarball.part"; die "$url does not match gpu/ffmpeg.txt"; }
    mv -f "$tarball.part" "$tarball"
fi
x264_tarball=$work/x264-${x264_sha256:0:16}.tar.bz2
if ! echo "$x264_sha256  $x264_tarball" | sha256sum -c --status - 2> /dev/null; then
    echo "Fetching $x264_url"
    curl -fsSL --retry 3 -o "$x264_tarball.part" "$x264_url"
    echo "$x264_sha256  $x264_tarball.part" | sha256sum -c --status - ||
        { rm -f "$x264_tarball.part"; die "$x264_url does not match gpu/ffmpeg.txt"; }
    mv -f "$x264_tarball.part" "$x264_tarball"
fi
build=$work/build-$abi
[[ $build == /*/* ]] || die "refusing to remove $build"
rm -rf -- "$build" "$work/install-$abi"
mkdir -p "$build/src" "$build/x264"
tar -xJf "$tarball" -C "$build/src" --strip-components=1
tar -xjf "$x264_tarball" -C "$build/x264" --strip-components=1
cd "$build"

# x264 is linked statically into libsos_android.so beside libavcodec.a; FFmpeg finds it through its pkg-config file.
deps=$build/deps
# The NDK compiler is a native program on Windows hosts: the pkg-config file must name the folder as E:/... there.
deps_native=$deps
command -v cygpath > /dev/null && deps_native=$(cygpath -m "$deps")
(cd x264 && CC="$cc" AR=llvm-ar RANLIB=llvm-ranlib STRIP=llvm-strip ./configure --prefix="$deps_native" "${x264_options[@]}" \
    > configure.log 2>&1) || { tail -40 x264/configure.log >&2; die 'x264 configure failed'; }
make -C x264 -j"$jobs" > x264/make.log 2>&1 || { tail -40 x264/make.log >&2; die 'x264 build failed'; }
make -C x264 install-lib-static > x264/install.log 2>&1 || die 'x264 install failed'
export PKG_CONFIG_PATH=$deps/lib/pkgconfig PKG_CONFIG_LIBDIR=$deps/lib/pkgconfig
src/configure "${options[@]}" > configure.log 2>&1 || { tail -40 configure.log >&2; die 'FFmpeg configure failed'; }
grep -qxF 'License: GPL version 2 or later' configure.log || die 'FFmpeg was not configured as GPL version 2 or later'
for encoder in libx264 h264_mediacodec; do
    grep -q "^#define CONFIG_$(echo "$encoder" | tr a-z A-Z)_ENCODER 1" config_components.h || die "FFmpeg left out the $encoder encoder"
done
# MediaCodec encodes multiples of 16 and crops with this filter (1080 lines are 1088), which configure does not select itself.
grep -q '^#define CONFIG_H264_METADATA_BSF 1' config_components.h || die 'FFmpeg left out the h264_metadata filter of h264_mediacodec'
make -j"$jobs" > make.log 2>&1 || { tail -40 make.log >&2; die 'FFmpeg build failed'; }
make install DESTDIR="$work/install-$abi" > install.log 2>&1 || { tail -20 install.log >&2; die 'FFmpeg install failed'; }
staged=$work/install-$abi/ffmpeg
cp -f "$deps/lib/libx264.a" "$staged/lib/"
for lib in "${libs[@]}"; do [[ -f $staged/lib/lib$lib.a ]] || die "lib$lib.a was not produced"; done
licenses=$staged/share/licenses/ffmpeg
mkdir -p "$licenses"
cp -f src/LICENSE.md src/COPYING.GPLv2 src/COPYING.LGPLv2.1 "$licenses/"
cp -f x264/COPYING "$licenses/x264-COPYING.txt"
printf '%s\n%s\n%s\n' "FFmpeg $version, $url (SHA-256 $sha256)" "./configure ${options[*]}" \
    "x264 $x264_url (SHA-256 $x264_sha256) ./configure ${x264_options[*]}" > "$licenses/BUILD.txt"
printf '%s' "$stamp_text" > "$staged/sos-ffmpeg-android.txt"
rm -rf -- "$prefix"
mkdir -p "$(dirname -- "$prefix")"
mv -- "$staged" "$prefix"
rm -rf -- "$work/install-$abi"
current || die "$prefix does not match the build just installed"
echo "FFmpeg $version for $abi installed in $prefix"
