#!/usr/bin/env bash
# Mirrors a Windows working tree into $SOS_WSL_MIRROR, else $UB_WORK (UbuntuBuild), else ~/.cache/god-of-war-sons-of-sparta-pc-build,
# runs tools/build.sh --release --test and tools/package-linux.sh, and copies dist/ artifacts back
# (SonsOfSpartaPC-v<version>-x86_64.AppImage + .sha256; Windows counterpart is SonsOfSpartaPC-v<version>-windows-x64.zip).
# --package-only skips the headless tests, for sources that already passed them; the build stays incremental.
set -euo pipefail
[[ -z ${UB_RUN_ID:-} && -x /opt/ubuntu-build/bin/ub-run ]] && exec /opt/ubuntu-build/bin/ub-run --project gow --config release -- bash "$0" "$@"
tests=--test
case ${1:-} in
    '') ;;
    --package-only) tests= ;;
    *) echo "usage: tools/package-release-linux.sh [--package-only]" >&2; exit 2 ;;
esac
src_repo=$(cd -- "$(dirname -- "$0")/.." && pwd)
mirror="${SOS_WSL_MIRROR:-${UB_WORK:-$HOME/.cache/god-of-war-sons-of-sparta-pc-build}}"

command -v rsync >/dev/null || { echo "ERROR: rsync is required" >&2; exit 1; }

echo "==> Mirroring repository to $mirror"
mkdir -p "$mirror"
rsync -a --checksum --no-times --delete \
    --exclude='.git/' \
    --exclude='/build/' \
    --exclude='/dist/' \
    --exclude='/game/' \
    --exclude='/user/' \
    --exclude='/cache/' \
    --exclude='/logs/' \
    --exclude='/.venv/' \
    "$src_repo/" "$mirror/"

chmod +x "$mirror/tools/"*.sh "$mirror/packaging/linux/AppRun"

echo "==> Building Linux Release${tests:+ and running headless tests}"
bash "$mirror/tools/build.sh" --release $tests

echo "==> Packaging Linux x86_64 AppImage"
bash "$mirror/tools/package-linux.sh"

version=$(sed -nE 's/^project\s*\(\s*sons_of_sparta_pc\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+).*/\1/p' "$mirror/CMakeLists.txt" | tr -d '\r')
app_name="SonsOfSpartaPC-v${version}-x86_64"
app_file="SonsOfSpartaPC-v${version}-x86_64.AppImage"

echo "==> Copying Linux release artifacts back to $src_repo/dist"
mkdir -p "$src_repo/dist"
cp -f "$mirror/dist/${app_file}" "$src_repo/dist/"
cp -f "$mirror/dist/${app_file}.sha256" "$src_repo/dist/"
rm -rf -- "$src_repo/dist/${app_name}-symbols"
cp -a "$mirror/dist/${app_name}-symbols" "$src_repo/dist/"

(
    cd "$src_repo/dist"
    sha256sum -c "${app_file}.sha256"
)
echo "==> Linux release packaging complete"
