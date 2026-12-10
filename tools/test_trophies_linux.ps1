# Linux (WSL) build and run of the trophy tests: the real trophy service, the NpToolkit2 request layer driven as the plugin
# drives it, the notice queue and drawing, on g++ with OpenSSL, libpng and SDL3. Everything is built and run inside the owned
# test directory (mounted into WSL); nothing is installed, no window is opened and no audio device is used. Where WSL or its
# libraries are missing the group reports it and passes nothing it did not run.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')

$wsl = Get-Command wsl.exe -ErrorAction SilentlyContinue
$ready = if ($wsl) {
    (& wsl.exe -e sh -c 'command -v g++ >/dev/null && command -v cc >/dev/null && test -f /usr/include/openssl/evp.h && test -f /usr/include/png.h && test -f /usr/include/zlib.h && test -f /usr/local/include/SDL3/SDL.h && echo ready' 2>$null) -join ''
} else { '' }
if ($ready.Trim() -ne 'ready') {
    Write-Host '  [n/a]  WSL with g++, OpenSSL, libpng, zlib and SDL3 is not available; the Linux trophy tests did not run.'
    exit 0
}

function ConvertTo-WslPath([string]$Path) {
    return ((& wsl.exe -e wslpath -a ($Path.Replace('\', '/'))) | Select-Object -First 1).Trim()
}

$script = @'
set -e
repo="$1"; out="$2"
cd "$out"
mkdir -p tmp
warn="-Wall -Wextra"
inc="-I $repo/launcher -I $repo/src -I $repo/gpu/shim"
cc -std=gnu11 $warn -O1 -pthread -I $repo/src -I $repo/launcher -c $repo/src/runtime_np_toolkit2.c -o np.o
g++ -std=c++20 $warn -O1 -pthread $inc -DSOS_TROPHY_SOURCE_DIR="\"$repo/src/trophies\"" -DSOS_SOURCE_ROOT="\"$repo\"" \
    $repo/tests/trophy_tests.cpp $repo/launcher/trophy_content.cpp $repo/launcher/crypto_openssl.cpp $repo/gpu/shim/dcp_png.cpp \
    $repo/src/trophies/trophy_data.cpp $repo/src/trophies/trophy_key.cpp $repo/src/trophies/trophy_pack.cpp \
    $repo/src/trophies/trophy_runtime.cpp $repo/src/trophies/trophy_service.cpp $repo/src/trophies/trophy_store.cpp \
    $repo/src/trophies/trophy_view.cpp $repo/src/trophies/trp_archive.cpp np.o -lcrypto -lpng -lz -o trophy_tests || exit 97
imgui=$repo/gpu/third_party/imgui
for name in imgui imgui_draw imgui_tables imgui_widgets; do
    g++ -std=c++20 -w -O1 -I $imgui -c $imgui/$name.cpp -o $name.o || exit 97
done
g++ -std=c++20 $warn -O1 -I $repo/src -I $imgui -I /usr/local/include -DSOS_SOURCE_ROOT="\"$repo\"" \
    $repo/tests/trophy_notice_tests.cpp imgui.o imgui_draw.o imgui_tables.o imgui_widgets.o \
    -L/usr/local/lib -Wl,-rpath,/usr/local/lib -lSDL3 -o notice_tests || exit 97
export TMPDIR="$out/tmp"
"$out/trophy_tests"
"$out/notice_tests"
'@

$failures = 0
$temp = New-SosTestDirectory 'trophy_linux'
try {
    [IO.File]::WriteAllText((Join-Path $temp 'build.sh'), $script.Replace("`r`n", "`n"))
    $repo = ConvertTo-WslPath $root
    $out = ConvertTo-WslPath $temp
    # Windows PowerShell 5.1 turns native stderr into terminating errors under Stop.
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { $lines = & wsl.exe -e sh "$out/build.sh" $repo $out 2>&1 | ForEach-Object { "$_" } }
    finally { $ErrorActionPreference = $previous }
    $code = $LASTEXITCODE
    $lines | Where-Object { $_ -notmatch 'DEBUG_SAULO|^Trophies: |^Runtime: |^\s*$' } | ForEach-Object { Write-Host "  $_" }
    $warnings = @($lines | Where-Object { $_ -match 'warning:' })
    Write-Host "  Linux compiler warnings: $($warnings.Count)"
    if ($code -eq 97) { throw 'the trophy tests did not build under WSL' }
    if ($code -ne 0 -or $warnings.Count) { $failures++ }
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}
exit $failures
