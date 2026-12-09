# SOS-8RNBA6 map photo freeze, headless: the production GPU command watch on live threads, the write-fault path the
# product uses (signals on the faulting thread, GPU-side owners served inline) and the photo readback path; on Windows
# and, when WSL has g++, on Linux. Mutated copies must fail.
# No game, launcher, window or GPU; the repository is only read.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')

$failures = 0
function Report([string]$Name, [bool]$Ok) {
    if ($Ok) { Write-Host "  [ok]   $Name" } else { Write-Host "  [fail] $Name"; $script:failures++ }
}

$files = @('tests/map_screenshots_tests.cpp', 'gpu/shim/common/fault_watch.h', 'gpu/shadps4/video_core/page_manager.cpp',
    'gpu/shadps4/video_core/amdgpu/liverpool.h', 'gpu/shadps4/video_core/amdgpu/liverpool.cpp',
    'gpu/shadps4/video_core/renderer_vulkan/vk_draw_pipe.h', 'gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp',
    'gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp', 'gpu/shadps4/video_core/buffer_cache/memory_tracker.h',
    'src/loader.c', 'src/runtime_stall.c', 'gpu/shim/dcp_startup_watch.cpp',
    'gpu/shadps4/video_core/texture_cache/texture_cache.h', 'gpu/shadps4/video_core/texture_cache/texture_cache.cpp',
    'gpu/shim/core/emulator_settings.h')

$mutations = @(
    @{ Name = 'write faults served by the userfaultfd thread'; File = 'gpu/shadps4/video_core/page_manager.cpp'; Old = 'impl = std::make_unique<SignalImpl>(rasterizer_);'; New = 'impl = std::make_unique<UffdImpl>(rasterizer_);' },
    @{ Name = 'the GPU command thread not a cache owner'; File = 'gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp'; Old = 'return OnStageA() || DrawPipe::OnStageB();'; New = 'return DrawPipe::OnStageB();' },
    @{ Name = 'an owner fault waits for a GPU command'; File = 'gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp'; Old = "    if (assume_locks) {`n        flush_request();`n    } else {`n        liverpool->SendCommand<true>(std::move(flush_request));`n    }"; New = '    liverpool->SendCommand<true>(std::move(flush_request));' },
    @{ Name = 'a slow command flagged as a stuck queue'; File = 'gpu/shim/common/fault_watch.h'; Old = '(taken < 0 || taken > waited)'; New = '(taken < 0 || taken >= 0)' },
    @{ Name = 'the last command waiter does not clear the start time'; File = 'gpu/shim/common/fault_watch.h'; Old = 'state.command_wait_since.store(0, std::memory_order_release);'; New = '' },
    @{ Name = 'the command wait not noted'; File = 'gpu/shadps4/video_core/amdgpu/liverpool.h'; Old = 'DcpFaultWatch::CommandWaitScope noted;'; New = '' },
    @{ Name = 'the watch left out of the stall report'; File = 'src/runtime_stall.c'; Old = 'dcpgpu_fault_watch_summary(progress, sizeof(progress));'; New = '' },
    @{ Name = 'an asynchronous image readback'; File = 'gpu/shadps4/video_core/texture_cache/texture_cache.h'; Old = 'deferred_readbacks = false;'; New = 'deferred_readbacks = true;' }
)

$temp = New-SosTestDirectory 'map_screenshots'
try {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $clang = Join-Path $tc.Bin 'clang++.exe'
    $build = {
        param([string]$Dir, [string]$Exe, [string[]]$Extra)
        & $clang '--target=x86_64-w64-mingw32' '-std=gnu++20' '-Wall' '-Wextra' '-Werror' '-O1' '-pthread' @Extra `
            '-I' (Join-Path $Dir 'gpu/shim') "-DSOS_SOURCE_DIR=$($Dir.Replace('\', '/'))" `
            (Join-Path $Dir 'tests/map_screenshots_tests.cpp') '-o' $Exe
    }

    $base = Join-Path $temp 'base'
    foreach ($relative in $files) { Copy-ToWorkspace $base (Join-Path $root $relative) $relative | Out-Null }
    $exe = Join-Path $base 'test.exe'
    & $build $base $exe @()
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the map screenshots test' }
    $run = Invoke-TimedProgram $exe 30
    Write-Host $run.Text.TrimEnd()
    Report 'map screenshots test (Windows)' ($run.Code -eq 0)

    $detected = 0
    foreach ($mutation in $mutations) {
        $work = Join-Path $temp ('mut_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
        foreach ($relative in $files) { Copy-ToWorkspace $work (Join-Path $root $relative) $relative | Out-Null }
        Edit-WorkspaceText (Join-Path $work $mutation.File) $mutation.Old $mutation.New
        $mutatedExe = Join-Path $work 'test.exe'
        $mutatedBuild = { & $build $work $mutatedExe @('-w') }.GetNewClosure()
        if (Test-MutationDetected $mutation.Name $mutatedBuild $mutatedExe) { $detected++ }
    }
    Report "map screenshots mutations: $detected of $($mutations.Count) detected" ($detected -eq $mutations.Count)

    $wsl = Get-Command wsl.exe -ErrorAction SilentlyContinue
    $gxx = $false
    if ($wsl) { $gxx = ((& wsl.exe -e sh -c 'command -v g++ >/dev/null 2>&1 && echo g++' 2>$null) -join '').Trim() -eq 'g++' }
    if (-not $gxx) {
        Write-Host '  [n/a]  map screenshots test (Linux): no WSL with g++ (not applicable, not a failure)'
    } else {
        $linux = Join-Path $temp 'linux'
        foreach ($relative in $files) { Copy-ToWorkspace $linux (Join-Path $root $relative) $relative | Out-Null }
        $dirWsl = ((& wsl.exe -e wslpath -a ($linux.Replace('\', '/'))) | Select-Object -First 1).Trim()
        $exe = '/tmp/sos_map_screenshots_' + [guid]::NewGuid().ToString('N').Substring(0, 8)
        $script = "cd '$dirWsl' && g++ -std=c++20 -Wall -Wextra -Werror -O1 -pthread -I gpu/shim -DSOS_SOURCE_DIR='$dirWsl' tests/map_screenshots_tests.cpp -o '$exe' || exit 97; timeout 30 '$exe'; code=`$?; rm -f '$exe'; exit `$code"
        $output = & wsl.exe -e sh -c $script 2>&1
        $code = $LASTEXITCODE
        $output | ForEach-Object { Write-Host "  $_" }
        if ($code -eq 97) { throw 'the map screenshots test did not compile under WSL' }
        Report 'map screenshots test (Linux, WSL g++)' ($code -eq 0)
    }
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}

exit $failures
