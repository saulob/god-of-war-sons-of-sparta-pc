. (Join-Path $PSScriptRoot '_common.ps1')

$root = $script:RepoRoot
$temp = New-SosTestDirectory 'pit_online'
try {
    $python = Get-Python
    if (-not $python) { throw 'Python 3 was not found' }
    & $python.Exe @($python.Args) '-I' '-B' (Join-Path $root 'scripts/pit_online_sites.py') '--check' '--fixtures' $temp
    if ($LASTEXITCODE -ne 0) { throw 'the Pit native image checks failed' }

    $toolchain = Resolve-Toolchain 'auto'
    $env:PATH = "$($toolchain.Bin);$env:PATH"
    $clang = Join-Path $toolchain.Bin 'clang.exe'
    $clangxx = Join-Path $toolchain.Bin 'clang++.exe'
    $src = Join-Path $root 'src'
    $object = Join-Path $temp 'cheat_patch.o'
    $exe = Join-Path $temp 'pit_online_native.exe'
    $flags = @('--target=x86_64-w64-mingw32', '-Wall', '-Wextra', '-Werror', '-O1', '-pthread', '-I', $src)
    & $clang @flags '-std=c11' '-c' (Join-Path $src 'sos_cheat_patch.c') '-o' $object
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the guest detour writer' }
    $online = @(Get-ChildItem -LiteralPath (Join-Path $src 'online') -Filter '*.cpp' | Where-Object Name -ne 'websocket_posix.cpp' | ForEach-Object FullName)
    $launcher = Join-Path $root 'launcher'
    & $clangxx @flags '-I' $launcher '-std=c++20' '-DNOMINMAX' '-Wl,--wrap=sos_cheat_detour_write' (Join-Path $root 'tests/pit_online_native_tests.cpp') (Join-Path $src 'sos_pit_online.cpp') `
        (Join-Path $src 'peer_channel.cpp') (Join-Path $launcher 'crypto_win.cpp') $object @online '-lws2_32' '-lbcrypt' '-lwinhttp' '-o' $exe
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the Pit native integration test' }
    & $exe $temp
    if ($LASTEXITCODE -ne 0) { throw 'the Pit native integration test failed' }
} finally {
    Remove-SosTestDirectory $temp
}
