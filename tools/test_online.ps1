# Headless checks of the online play stack: the Online page's tabs, sections, connection status and Connection test
# presentation, identity, friend codes, one remote player-two user registration, protocol bounds, Pit input/snapshot
# gates and interpolation, and the instance window-title suffix. No game or launcher.
[CmdletBinding()]
param([switch]$Worker)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')

$temp = New-SosTestDirectory 'online'
try {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $clang = Join-Path $tc.Bin 'clang.exe'
    $clangxx = Join-Path $tc.Bin 'clang++.exe'
    $exe = Join-Path $temp 'online_tests.exe'
    $sources = @(
        'tests\online_tests.cpp',
        'src\online\pit_sync.cpp',
        'src\online\protocol.cpp',
        'src\online\json.cpp',
        'src\online\identity.cpp',
        'src\online\random.cpp',
        'src\online\sha256.cpp',
        'src\online\rendezvous.cpp',
        'src\online\net_addr.cpp',
        'src\online\stun.cpp',
        'src\online\udp_transport.cpp'
    ) | ForEach-Object { Join-Path $root $_ }
    $cxx = @('--target=x86_64-w64-mingw32', '-std=gnu++20', '-DNOMINMAX', '-Wall', '-Wextra', '-Werror', '-O1', (Get-StringDefine 'SOS_SOURCE_ROOT' $root.Replace('\', '/')), '-I', (Join-Path $root 'src'), '-I', (Join-Path $root 'launcher'), '-I', (Join-Path $root 'gpu\shim'))
    if (-not (Invoke-ClangBuild $clangxx ($cxx + $sources + @('-lbcrypt', '-lws2_32', '-o', $exe)) @($temp))) { throw 'could not compile the online tests' }
    & $exe $temp
    if ($LASTEXITCODE -ne 0) { throw 'the online tests failed' }

    $usersExe = Join-Path $temp 'remote_users_tests.exe'
    if (-not (Invoke-ClangBuild $clang @('--target=x86_64-w64-mingw32', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-pthread', '-I', (Join-Path $root 'src'),
                (Join-Path $root 'tests\remote_users_tests.c'), (Join-Path $root 'src\runtime_users.c'), '-o', $usersExe) @($temp))) { throw 'could not compile the remote user tests' }
    & $usersExe
    if ($LASTEXITCODE -ne 0) { throw 'the remote user tests failed' }

    $viewExe = Join-Path $temp 'online_view_tests.exe'
    $online = @(Get-ChildItem -LiteralPath (Join-Path $root 'src\online') -Filter '*.cpp' | Where-Object Name -ne 'websocket_posix.cpp' | ForEach-Object FullName)
    $view = @('tests\online_view_tests.cpp', 'launcher\online_view.cpp', 'launcher\localization\ui_text.cpp') | ForEach-Object { Join-Path $root $_ }
    if (-not (Invoke-ClangBuild $clangxx ($cxx + $view + $online + @('-lws2_32', '-lbcrypt', '-lwinhttp', '-o', $viewExe)) @($temp))) { throw 'could not compile the online view tests' }
    & $viewExe
    if ($LASTEXITCODE -ne 0) { throw 'the online view tests failed' }

    if ($Worker) {
        Push-Location (Join-Path $root 'server\lobby')
        try {
            node --test 'test/*.test.js'
            if ($LASTEXITCODE -ne 0) { throw 'the Worker tests failed' }
        } finally {
            Pop-Location
        }
    }
    Write-Host 'online: identity, protocol, Pit sync, remote users and launcher view tests passed'
} finally {
    Remove-SosTestDirectory $temp
}
