# Headless checks of the Leaderboards: the save integrity store, Pit run telemetry and its delivery queue, the launcher's
# leaderboard model, and the Worker's Pit, trophy and participation rules. No game, launcher, window or production service.
[CmdletBinding()]
param([switch]$WorkerOnly, [switch]$NativeOnly, [string[]]$WorkerTests = @())

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')

function Invoke-LeaderboardWorkerTests([string[]]$Files) {
    Invoke-SosIsolatedTemp 'leaderboards_worker' {
        param($owned)
        Push-Location (Join-Path $root 'server\lobby')
        try {
            $list = @(if ($Files.Count) { $Files } else { 'test/leaderboards.test.js', 'test/pit_telemetry.test.js' })
            $null | & node --test @list
            if ($LASTEXITCODE -ne 0) { throw 'the Leaderboards Worker tests failed' }
        } finally {
            Pop-Location
        }
    }
}

# The store's C entry points run inside the game's saves: none may let an exception through, and a container fingerprint
# reads each file with one allocation of its size.
function Test-SaveIntegrityBoundary {
    $source = [IO.File]::ReadAllText((Join-Path $root 'launcher\save_integrity.cpp'))
    $entries = @([regex]::Matches($source, '(?ms)^extern "C" \w+ (sos_save_integrity_\w+)\(.*?^\}'))
    $unguarded = @($entries | Where-Object { $_.Value -notmatch 'return sos::Guarded\("' } | ForEach-Object { $_.Groups[1].Value })
    if ($entries.Count -lt 5 -or $unguarded.Count) { throw "save integrity: C entry points without the exception guard: $($unguarded -join ', ') ($($entries.Count) found)" }
    $guard = [regex]::Match($source, '(?s)Result Guarded\(.*?\n\}').Value
    if ($guard -notmatch 'noexcept' -or $guard -notmatch 'catch \(const std::exception& error\)' -or $guard -notmatch 'catch \(\.\.\.\)') { throw 'save integrity: the guard does not catch every exception' }
    $read = [regex]::Match($source, '(?s)ReadAll\(const std::filesystem::path& path, bool& readable\) \{.*?\n\}').Value
    if (-not $read -or $read -match 'istreambuf_iterator' -or $read -notmatch 'std::ios::ate' -or $read -notmatch 'bytes\.resize\(static_cast<size_t>\(in\.gcount\(\)\)\)') { throw 'save integrity: ReadAll does not read a file with one allocation of its size' }
    Write-Host "  [ok  ] save integrity: $($entries.Count) C entry points guarded, files read with one allocation"
}

function Invoke-LeaderboardNativeTests {
    Test-SaveIntegrityBoundary
    $temp = New-SosTestDirectory 'leaderboards'
    try {
        $tc = Resolve-Toolchain 'auto'
        $env:PATH = "$($tc.Bin);$env:PATH"
        $clang = Join-Path $tc.Bin 'clang.exe'
        $clangxx = Join-Path $tc.Bin 'clang++.exe'
        $common = @('--target=x86_64-w64-mingw32', '-Wall', '-Wextra', '-Werror', '-O1', '-I', (Join-Path $root 'src'),
            '-I', (Join-Path $root 'launcher'))
        $exe = Join-Path $temp 'leaderboard_tests.exe'
        $objects = @()
        foreach ($c in @('src\pit_telemetry.c')) {
            $object = Join-Path $temp ([IO.Path]::GetFileNameWithoutExtension($c) + '.o')
            & $clang @common '-std=c11' '-c' (Join-Path $root $c) '-o' $object
            if ($LASTEXITCODE -ne 0) { throw "could not compile $c" }
            $objects += $object
        }
        $sources = @('tests\leaderboard_tests.cpp', 'launcher\save_integrity.cpp', 'launcher\save_lineage.cpp', 'launcher\leaderboard_model.cpp',
            'src\pit_telemetry_sender.cpp', 'src\pit_history.cpp', 'src\net\json.cpp', 'src\online\protocol.cpp',
            'src\online\json.cpp', 'src\online\random.cpp', 'src\online\sha256.cpp') | ForEach-Object { Join-Path $root $_ }
        & $clangxx @common '-std=gnu++20' @sources @objects '-lbcrypt' '-o' $exe
        if ($LASTEXITCODE -ne 0) { throw 'could not compile the Leaderboards tests' }
        Invoke-SosScratchTemp $temp {
            param($scratch)
            & $exe $scratch | Where-Object { $_ -notmatch '^Pit Telemetry:' } | Out-Host
            if ($LASTEXITCODE -ne 0) { throw 'the Leaderboards tests failed' }
        }

        # The game-side watcher on the real store and ledger, with the cheat and save hooks stood in for.
        $watcher = Join-Path $temp 'runtime_integrity.o'
        & $clang @common '-std=c11' '-pthread' '-c' (Join-Path $root 'src\runtime_integrity.c') '-o' $watcher
        if ($LASTEXITCODE -ne 0) { throw 'could not compile the runtime integrity watcher' }
        $watch_exe = Join-Path $temp 'runtime_integrity_tests.exe'
        $watch_sources = @('tests\runtime_integrity_tests.cpp', 'launcher\save_integrity.cpp', 'launcher\save_lineage.cpp',
            'src\net\json.cpp', 'src\online\random.cpp', 'src\online\sha256.cpp') | ForEach-Object { Join-Path $root $_ }
        & $clangxx @common '-std=gnu++20' @watch_sources $watcher '-pthread' '-lbcrypt' '-o' $watch_exe
        if ($LASTEXITCODE -ne 0) { throw 'could not compile the runtime integrity tests' }
        Invoke-SosScratchTemp $temp {
            param($scratch)
            & $watch_exe $scratch | Out-Host
            if ($LASTEXITCODE -ne 0) { throw 'the runtime integrity tests failed' }
        }

        # The Pit statistics hooks on the real method bytes of both builds.
        $python = Get-Python
        if (-not $python) { throw 'Python 3 was not found' }
        $fixtures = Join-Path $temp 'fixtures'
        New-Item -ItemType Directory -Path $fixtures | Out-Null
        & $python.Exe @($python.Args) '-I' '-B' (Join-Path $root 'scripts/pit_stats_sites.py') '--check' '--fixtures' $fixtures
        if ($LASTEXITCODE -ne 0) { throw 'the Pit statistics site table does not match the installed builds' }
        $native = Join-Path $temp 'pit_stats_native.exe'
        $patch = Join-Path $temp 'cheat_patch.o'
        & $clang @common '-std=c11' '-pthread' '-c' (Join-Path $root 'src\sos_cheat_patch.c') '-o' $patch
        if ($LASTEXITCODE -ne 0) { throw 'could not compile the guest detour writer' }
        & $clangxx @common '-std=gnu++20' '-Wl,--wrap=sos_cheat_detour_write' (Join-Path $root 'tests\pit_stats_native_tests.cpp') `
            (Join-Path $root 'src\sos_pit_stats.cpp') $patch @objects '-pthread' '-o' $native
        if ($LASTEXITCODE -ne 0) { throw 'could not compile the Pit statistics native test' }
        & $native $fixtures
        if ($LASTEXITCODE -ne 0) { throw 'the Pit statistics native test failed' }
        Get-ChildItem -LiteralPath $fixtures -File | Remove-Item
        Remove-Item -LiteralPath $fixtures
    } finally {
        Remove-SosTestDirectory $temp -AllowSubdirectories
    }
}

if (-not $WorkerOnly) { Invoke-LeaderboardNativeTests }
if (-not $NativeOnly) { Invoke-LeaderboardWorkerTests $WorkerTests }
Write-Host 'leaderboards: integrity store, Pit telemetry, delivery queue, model and Worker tests passed'
