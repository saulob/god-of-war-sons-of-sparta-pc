# Linux (WSL) build and run of the Remote Play tests with -Werror: the stream protocol, Reed-Solomon parity and playout, the
# sealed host-guest channel on OpenSSL, the online session and identity layer, and the POSIX WebSocket transport (compiled, never
# connected). Everything is built and run inside the owned test directory (mounted into WSL); nothing is installed, no window is
# opened, no audio device is used and no network is reached. Where WSL or its libraries are missing the group reports it and
# passes nothing it did not run.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')

if (-not (Test-WslCompiler openssl)) {
    Write-GroupSkipped 'WSL with a C++ compiler and OpenSSL is not available; the Linux Remote Play tests did not run'
    exit 0
}

function ConvertTo-WslPath([string]$Path) {
    return ((& wsl.exe -d UbuntuBuild -e wslpath -a ($Path.Replace('\', '/'))) | Select-Object -First 1).Trim()
}

$script = $script:WslCompilers + @'
set -e
repo="$1"; out="$2"
cd "$out"
mkdir -p tmp
export TMPDIR="$out/tmp"
ssl="$(pkg-config --libs openssl)"
cxx="$GXX $(pkg-config --cflags openssl) -std=gnu++20 -Wall -Wextra -Werror -O1 -pthread -I $repo/src -I $repo/gpu/shim"
$cxx -DSOS_SOURCE_ROOT="\"$repo\"" $repo/tests/stream_tests.cpp $repo/src/online/stream_protocol.cpp -o stream_tests || exit 97
$cxx -I $repo/launcher $repo/tests/peer_channel_tests.cpp $repo/src/peer_channel.cpp $repo/src/online/random.cpp \
    $repo/launcher/crypto_openssl.cpp $ssl -o peer_channel_tests || exit 97
$cxx -DSOS_SOURCE_ROOT="\"$repo\"" $repo/tests/online_tests.cpp $repo/src/online/pit_sync.cpp $repo/src/online/protocol.cpp \
    $repo/src/online/json.cpp $repo/src/online/identity.cpp $repo/src/online/random.cpp $repo/src/online/sha256.cpp \
    $repo/src/online/rendezvous.cpp $repo/src/online/net_addr.cpp $repo/src/online/stun.cpp $repo/src/online/udp_transport.cpp -o online_tests || exit 97
$cxx -c $repo/src/online/websocket_posix.cpp -o websocket_posix.o || exit 97
timeout 120 "$out/stream_tests"
timeout 60 "$out/peer_channel_tests"
mkdir -p "$out/online"
timeout 120 "$out/online_tests" "$out/online"
'@

$failures = 0
$temp = New-SosTestDirectory 'remote_play_linux'
try {
    [IO.File]::WriteAllText((Join-Path $temp 'build.sh'), $script.Replace("`r`n", "`n"))
    $repo = ConvertTo-WslPath $root
    $out = ConvertTo-WslPath $temp
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { $lines = & wsl.exe -d UbuntuBuild -e sh "$out/build.sh" $repo $out 2>&1 | ForEach-Object { "$_" } }
    finally { $ErrorActionPreference = $previous }
    $code = $LASTEXITCODE
    $lines | Where-Object { $_ -notmatch '^\s*$' } | ForEach-Object { Write-Host "  $_" }
    $warnings = @($lines | Where-Object { $_ -match 'warning:' })
    Write-Host "  Linux compiler warnings: $($warnings.Count)"
    if ($code -eq 97) { throw 'the Remote Play tests did not build under WSL' }
    if ($code -ne 0 -or $warnings.Count) { $failures++ }
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}
exit $failures
