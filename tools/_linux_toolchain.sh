# The compiler of the Linux port: the product, FFmpeg and the Linux tests build with Clang, never with the
# distribution's gcc, g++ or cc. Sourced by sh and bash, also under set -u.
SOS_CLANG_MAJOR=20

sos_major() { "$1" -dumpversion 2>/dev/null | cut -d. -f1; }

sos_family() {
    case $("$1" --version 2>/dev/null | head -n 1) in
        *clang*) echo clang ;;
        '') echo missing ;;
        *) echo gcc ;;
    esac
}

# The plain name while it is the port's Clang, else the versioned one: another project's default must not change it.
sos_pick() {
    if [ "$(sos_family "$1")" != clang ] || [ "$(sos_major "$1")" -lt "$SOS_CLANG_MAJOR" ]; then
        if command -v "$1-$SOS_CLANG_MAJOR" >/dev/null 2>&1; then
            echo "$1-$SOS_CLANG_MAJOR"
            return
        fi
    fi
    echo "$1"
}

# A caller's CC and CXX are kept, both or neither; otherwise the port's Clang.
sos_select_linux_toolchain() {
    case ${CC:+c}${CXX:+x} in
        c | x) echo "toolchain: set both CC and CXX or neither (CC='${CC:-}', CXX='${CXX:-}')" >&2; return 1 ;;
        '') CC=$(sos_pick clang) CXX=$(sos_pick clang++) ;;
    esac
    export CC CXX
    for sos_tool in "$CC" "$CXX"; do
        command -v "$sos_tool" >/dev/null 2>&1 || { echo "toolchain: $sos_tool was not found (PATH=$PATH)" >&2; return 1; }
    done
    if [ "$(sos_family "$CC") $(sos_major "$CC")" != "$(sos_family "$CXX") $(sos_major "$CXX")" ]; then
        echo "toolchain: CC=$CC and CXX=$CXX are not the same compiler family and version" >&2
        return 1
    fi
}

# Compiles and links with every standard the port uses. Prints key=value lines and stops at the first failure.
sos_check_linux_toolchain() {
    sos_select_linux_toolchain 2>&1 || return 1
    echo "distro=${WSL_DISTRO_NAME:-none}"
    echo "glibc=$(getconf GNU_LIBC_VERSION | cut -d' ' -f2)"
    echo "machine=$(uname -m)"
    echo "cc_name=$CC"
    echo "cc_path=$(readlink -f "$(command -v "$CC")")"
    echo "cc_version=$("$CC" --version | head -n 1)"
    echo "cxx_name=$CXX"
    echo "cxx_path=$(command -v "$CXX")"
    echo "family=$(sos_family "$CXX")"
    echo "major=$(sos_major "$CXX")"
    echo "stdlib=$("$CXX" -v 2>&1 | grep '^Selected GCC installation' || true)"
    echo "gcc13=$(gcc-13 --version 2>/dev/null | head -n 1)"
    sos_work=$(mktemp -d "${TMPDIR:-/tmp}/sos_toolchain_XXXXXX") || return 1
    printf 'int main(void) { return 0; }\n' >"$sos_work/c.c"
    printf '#include <concepts>\n#include <span>\nint main() { return 0; }\n' >"$sos_work/cxx20.cpp"
    printf '#include <expected>\nint main() { std::expected<int, int> value = 0; return *value; }\n' >"$sos_work/cxx23.cpp"
    sos_failed=
    for sos_case in gnu11:c.c c++20:cxx20.cpp gnu++20:cxx20.cpp c++23:cxx23.cpp gnu++23:cxx23.cpp; do
        sos_standard=${sos_case%%:*} sos_source=${sos_case#*:}
        case $sos_source in *.c) sos_tool=$CC ;; *) sos_tool=$CXX ;; esac
        if "$sos_tool" -std="$sos_standard" -Werror "$sos_work/$sos_source" -o "$sos_work/program" >"$sos_work/log" 2>&1; then
            echo "standard=$sos_standard ok"
        else
            echo "standard=$sos_standard failed: $(grep -m 1 error "$sos_work/log" || head -n 1 "$sos_work/log")"
            sos_failed=1
            break
        fi
    done
    case $sos_work in */sos_toolchain_??????) rm -rf -- "$sos_work" ;; esac
    [ -z "$sos_failed" ]
}
