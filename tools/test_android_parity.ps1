# Headless proof of the pieces the Android library took from Dragon's Crown Pro PC: the AudioOut conversion and the ring
# the AAudio sink plays from (tests\audio_frames_tests.c), the sink itself on a recording AAudio
# (tests\aaudio_sink_tests.c), the CA store choice of the TLS clients and the installer's
# direct file writer the storage benchmark measures (tests\android_parity_tests.cpp), and the Android host model
# (tests\android_host_model_tests.cpp). Built for the desktop host; the
# writer only touches an owned scratch directory. No game, launcher, GPU, window or audio device is started.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')

function Write-RunLines($Run) {
    ($Run.Text -split "`r?`n") | Where-Object { $_ -match '^\s+\[(ok|fail)\]|^FAIL|tests:|checks|timed out|refusing' } | ForEach-Object { Write-Host $_ }
}

$result = 0

# A queue level moves under the other thread, so a second read in the same statement is not bounded by the first.
$requeried = '(?:audio_ring|dcp_aaudio|stream)_queued\s*\([^;{}]*(?:audio_ring|dcp_aaudio|stream)_queued\s*\('
$consumer = 'audio_ring_take(&shared, block, sizeof(block))'
$audioTest = [IO.File]::ReadAllText((Join-Path $root 'tests\audio_frames_tests.c'))
$mutant = $audioTest.Replace($consumer, 'audio_ring_take(&shared, block, audio_ring_queued(&shared) < sizeof(block) ? audio_ring_queued(&shared) : sizeof(block))')
$offenders = @('src', 'android\native', 'tests' | ForEach-Object { Get-ChildItem -LiteralPath (Join-Path $root $_) -Recurse -File } |
    Where-Object { $_.Extension -in '.c', '.cpp', '.h' -and [IO.File]::ReadAllText($_.FullName) -cmatch $requeried } | ForEach-Object Name)
if (-not $audioTest.Contains($consumer) -or $mutant -cnotmatch $requeried) {
    Write-Host '  [fail] the threaded ring consumer must take sizeof(block), and the gate must flag the two-read line'
    $result = 1
} elseif ($offenders.Count) {
    Write-Host "  [fail] a queue level is read twice in one statement: $($offenders -join ', ')"
    $result = 1
} else {
    Write-Host '  [ok]   queue levels are read once per statement, and the ring consumer takes its buffer size'
}
$scratch = $null
$build = New-SosTestDirectory 'android_parity'
try {
    $scratch = New-SosTestDirectory 'android_parity_writer'
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $target = '--target=x86_64-w64-mingw32'

    $audio = Join-Path $build 'audio_frames_tests.exe'
    & (Join-Path $tc.Bin 'clang.exe') $target '-std=c11' '-Wall' '-Wextra' '-Werror' '-pthread' '-I' (Join-Path $root 'src') `
        (Join-Path $root 'tests\audio_frames_tests.c') '-o' $audio
    if ($LASTEXITCODE -ne 0) { throw 'could not compile tests\audio_frames_tests.c' }
    $run = Invoke-TimedProgram $audio 30
    Write-RunLines $run
    if ($run.Code -eq 0) {
        Write-Host '  [ok]   AudioOut conversion and the AAudio ring (audio_frames.h)'
    } else {
        Write-Host "  [fail] AudioOut conversion and the AAudio ring (exit $($run.Code))"
        $result = 1
    }

    $sink = Join-Path $build 'aaudio_sink_tests.exe'
    & (Join-Path $tc.Bin 'clang.exe') $target '-std=gnu11' '-Wall' '-Wextra' '-Werror' '-pthread' '-I' (Join-Path $root 'src') `
        '-I' (Join-Path $root 'android\native') '-I' (Join-Path $root 'tests\android\host') `
        (Join-Path $root 'android\native\aaudio_sink.c') (Join-Path $root 'tests\aaudio_sink_tests.c') '-o' $sink
    if ($LASTEXITCODE -ne 0) { throw 'could not compile tests\aaudio_sink_tests.c' }
    $run = Invoke-TimedProgram $sink 30
    Write-RunLines $run
    if ($run.Code -eq 0) {
        Write-Host '  [ok]   AAudio sink on a recording AAudio: playback, underflow, overflow, focus, background, disconnect and reopen, refusals, close'
    } else {
        Write-Host "  [fail] AAudio sink on a recording AAudio (exit $($run.Code))"
        $result = 1
    }

    $parity = Join-Path $build 'android_parity_tests.exe'
    & (Join-Path $tc.Bin 'clang++.exe') $target '-std=c++20' '-Wall' '-Wextra' '-Werror' '-I' (Join-Path $root 'src') `
        '-I' (Join-Path $root 'launcher') (Join-Path $root 'tests\android_parity_tests.cpp') (Join-Path $root 'src\net\websocket.cpp') `
        (Join-Path $root 'launcher\install_file_writer.cpp') '-o' $parity
    if ($LASTEXITCODE -ne 0) { throw 'could not compile tests\android_parity_tests.cpp' }
    $run = Invoke-TimedProgram $parity 30 ('"' + $root + '" "' + $scratch + '"')
    Write-RunLines $run
    if ($run.Code -ne 0) {
        Write-Host "  [fail] CA stores and installer writer (exit $($run.Code))"
        $result = 1
    }
    $hostModel = Join-Path $build 'android_host_model_tests.exe'
    $includes = 'android\native', 'src', 'gpu\shadps4', 'gpu\shim', 'launcher' | ForEach-Object { '-I'; (Join-Path $root $_) }
    $touchscreen = Join-Path $build 'dcp_touchscreen.o'
    & (Join-Path $tc.Bin 'clang.exe') $target '-std=gnu11' '-Wall' '-Wextra' '-Werror' '-c' $includes `
        (Join-Path $root 'android\native\dcp_touchscreen.c') '-o' $touchscreen
    if ($LASTEXITCODE -ne 0) { throw 'could not compile android\native\dcp_touchscreen.c' }
    & (Join-Path $tc.Bin 'clang++.exe') $target '-std=c++20' '-Wall' '-Wextra' '-Werror' '-pthread' $includes `
        (Get-StringDefine 'SOS_SOURCE_DIR' ($root -replace '\\', '/')) (Join-Path $root 'tests\android_host_model_tests.cpp') $touchscreen '-o' $hostModel
    if ($LASTEXITCODE -ne 0) { throw 'could not compile tests\android_host_model_tests.cpp' }
    $run = Invoke-TimedProgram $hostModel 60
    ($run.Text -split "`r?`n") | Where-Object { $_ -match '^FAIL|Android host model' } | ForEach-Object { Write-Host "  $_" }
    if ($run.Code -ne 0) {
        Write-Host "  [fail] Android host model: surface, waits, driver choice, recommendation, memory modes, performance hints, catalog, caches, pads (exit $($run.Code))"
        $result = 1
    } else {
        Write-Host '  [ok]   Android host model: surface, waits, driver choice, recommendation, memory modes, performance hints, catalog, caches, pads'
    }

    $residue = @(Get-ChildItem -LiteralPath $scratch -Force | ForEach-Object { $_.Name })
    if ($residue.Count) {
        Write-Host "  [fail] the writer test left files behind: $($residue -join ', ')"
        $result = 1
    }
} finally {
    try { Remove-SosTestDirectory $build } finally { if ($scratch) { Remove-SosTestDirectory $scratch } }
}
if ($result) { Write-Output 'FAIL  Android parity tests' } else { Write-Output 'PASS  Android parity tests' }
exit $result
