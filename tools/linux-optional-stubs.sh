#!/usr/bin/env bash
# Stand-ins for the VA-API libraries the bundled FFmpeg is linked against (DT_NEEDED libva.so.2, libva-drm.so.2).
# The AppImage's AppRun puts one in the library path only when the host lacks the real library, so the game and its
# videos start everywhere; every call into a stand-in fails and vaGetDisplayDRM gives no display, which makes FFmpeg
# refuse VA-API and the stream fall back to x264 and software decoding.
#
#   tools/linux-optional-stubs.sh OUTDIR LIBRARY...
#
# OUTDIR gets one folder per library (libva/libva.so.2, libva-drm/libva-drm.so.2); it must not exist yet.
set -euo pipefail
die() { echo "linux-optional-stubs: $*" >&2; exit 1; }

out=${1:?usage: tools/linux-optional-stubs.sh OUTDIR LIBRARY...}
shift
[[ $out == /*/* && ! -e $out ]] || die "OUTDIR must be a new absolute folder: $out"
(($# > 0)) || die 'no libraries given'
for tool in readelf awk; do command -v "$tool" >/dev/null || die "Missing $tool"; done
compiler=${CC:-}
for candidate in "$compiler" clang gcc cc; do
    [[ -n $candidate ]] && command -v "$candidate" >/dev/null && { compiler=$candidate; break; }
done
command -v "$compiler" >/dev/null || die 'no C compiler (clang, gcc or cc)'

needed=() undefined=()
for lib in "$@"; do
    [[ -f $lib ]] || die "No such library: $lib"
    while IFS= read -r soname; do
        [[ -n $soname ]] && needed+=("$soname")
    done < <(readelf -d -W "$lib" | awk '/\(NEEDED\)/ { gsub(/[\[\]]/, "", $5); if ($5 ~ /^libva(-drm)?\.so\./) print $5 }')
    while IFS= read -r symbol; do
        [[ -n $symbol ]] && undefined+=("$symbol")
    done < <(readelf --dyn-syms -W "$lib" | awk '$7 == "UND" && $8 ~ /^va[A-Z]/ { print $8 }')
done
((${#needed[@]} > 0)) || die 'the libraries need no VA-API library'
declare -A symbol_version=()
for symbol in "${undefined[@]}"; do
    [[ $symbol == *@* ]] || continue
    version=${symbol#*@}
    symbol_version[${symbol%%@*}]=${version#@}
done

mkdir -p "$out"
work=$(mktemp -d)
trap '[[ $work == /*/* ]] && rm -rf -- "$work"' EXIT
build() { # soname source [version-script]
    local name=${1%.so.*} script=()
    mkdir -p "$out/$name"
    [[ -z ${3:-} ]] || script=(-Wl,--version-script="$3")
    "$compiler" -shared -fPIC -O1 -nostdlib -fno-stack-protector -fvisibility=default -Wl,-z,noexecstack \
        -Wl,-soname,"$1" "${script[@]}" -o "$out/$name/$1" "$2" || die "could not build $1"
}

mapfile -t sonames < <(printf '%s\n' "${needed[@]}" | sort -u)
for soname in "${sonames[@]}"; do
    source=$work/${soname%.so.*}.c
    version_script=
    case $soname in
        libva-drm.so.*)
            printf 'void* vaGetDisplayDRM(int fd) { (void)fd; return (void*)0; }\n' >"$source" ;;
        libva.so.*)
            {
                # VA_STATUS_ERROR_UNIMPLEMENTED; the two string getters return an empty string.
                printf 'static const char empty[] = "";\n'
                mapfile -t names < <(printf '%s\n' "${undefined[@]%%@*}" | sort -u)
                for name in "${names[@]}"; do
                    case $name in
                        vaGetDisplayDRM) ;;
                        vaErrorStr|vaQueryVendorString) printf 'const char* %s(void) { return empty; }\n' "$name" ;;
                        *) printf 'int %s(void) { return 20; }\n' "$name" ;;
                    esac
                done
            } >"$source"
            if ((${#symbol_version[@]} > 0)); then
                version_script=$work/${soname%.so.*}.map
                mapfile -t versions < <(printf '%s\n' "${symbol_version[@]}" | sort -u)
                {
                    for version in "${versions[@]}"; do
                        printf '%s { global:' "$version"
                        for name in "${!symbol_version[@]}"; do
                            [[ ${symbol_version[$name]} != "$version" ]] || printf ' %s;' "$name"
                        done
                        printf ' };\n'
                    done
                } >"$version_script"
            fi ;;
        *) die "no stand-in for $soname" ;;
    esac
    build "$soname" "$source" "$version_script"
    echo "  [stub]   $soname"
done
