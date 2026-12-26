#!/bin/sh
# Linux half of tools/test_linkage.ps1: the check's self-test, then the production sources. Everything lives in a
# fresh mktemp directory that is removed at the end.
set -u
root=${1:?repository root}
work=$(mktemp -d "${TMPDIR:-/tmp}/sos_linkage.XXXXXXXX") || exit 98
case "$work" in "${TMPDIR:-/tmp}"/sos_linkage.*) ;; *) exit 98 ;; esac
trap 'rm -rf -- "$work"' EXIT
includes=
for flag in $(pkg-config --cflags-only-I sdl3 freetype2 2>/dev/null); do includes="$includes --include ${flag#-I}"; done
. "$root/tools/_linux_toolchain.sh"
sos_select_linux_toolchain || exit 96
code=0
for mode in --self-test production; do
    extra=
    [ "$mode" = --self-test ] && extra=--self-test
    # shellcheck disable=SC2086
    python3 -B -I "$root/scripts/link_interface_check.py" --root "$root" --work "$work/$mode" --platform posix \
        --cc "$(command -v "$CC")" --cxx "$(command -v "$CXX")" --nm nm $includes $extra || code=1
done
exit $code
