#!/usr/bin/env bash
# Linux side of tools/test_updater.ps1 without its mutations: versions, releases, checksums, ZIP safety, staging, jobs and
# rollback, then the controller and the HTTP layer against a loopback server. The update helper is a Windows program.
# Usage: tests/linux_updater_tests.sh <repository root> <port version> <scratch directory>
set -euo pipefail
root=$1 version=$2 work=$3
cxx=${CXX:-clang++} trg="$root/third_party/trg-launcher"
mkdir -p "$work/objects" "$work/bin" "$work/tmp"
export TMPDIR="$work/tmp"
read -r -a ssl_cflags <<<"$(pkg-config --cflags openssl)"
read -r -a ssl_libs <<<"$(pkg-config --libs openssl)"
compile() { # <standard> <source>
    "$cxx" "-std=$1" -O1 -Wall -Wextra "-DSOS_SOURCE_DIR=\"$root\"" "-DSOS_UPDATER_SRC_DIR=\"$root/launcher\"" "-DSOS_PORT_VERSION=\"$version\"" \
        -I"$root/launcher" -I"$root/tests" -I"$trg/include" ${ssl_cflags[@]+"${ssl_cflags[@]}"} -c "$2" -o "$work/objects/$(basename "${2%.cpp}").o"
}
in_objects() { local name; for name; do printf '%s\n' "$work/objects/$name.o"; done; }
core=(github_release install_transaction json sha256 update_job update_paths update_platform update_zip version)
"${CC:-clang}" -std=gnu11 -w -O1 -c "$root/launcher/updater/third_party/miniz/miniz.c" -o "$work/objects/miniz.o"
for name in "${core[@]}" update_controller update_http; do compile c++20 "$root/launcher/updater/$name.cpp"; done
compile c++20 "$root/launcher/update_config.cpp"
for name in settings platform download; do compile c++17 "$trg/src/$name.cpp"; done
for name in update_tests update_network_tests update_http_tests; do compile c++20 "$root/tests/$name.cpp"; done
link() { # <output> <object...>
    local output=$1 objects
    shift
    mapfile -t objects < <(in_objects "$@")
    "$cxx" "${objects[@]}" "${ssl_libs[@]}" -pthread -ldl -o "$work/bin/$output"
}
trg_core=(settings platform download)
link unit update_tests "${core[@]}" miniz
link network update_network_tests update_config update_controller update_http "${core[@]}" "${trg_core[@]}" miniz
link http update_http_tests update_http "${trg_core[@]}"
for name in unit network http; do
    echo "updater: $name"
    (cd "$work" && timeout 180 "$work/bin/$name")
done
