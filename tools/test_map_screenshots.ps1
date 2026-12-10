# SOS-8RNBA6 map photo freeze and SOS-76NZYH Eikon Reflection freeze, headless: the production GPU command and queue
# wait watch on live threads, the write-fault path the product uses (signals on the faulting thread, GPU-side owners
# served inline), the photo readback path, and the photo save sequence on the production save implementation; on
# Windows and, when WSL has g++ and gcc, on Linux. Mutated copies must fail.
# No game, launcher, window or GPU; the repository is only read and saves go to a disposable folder.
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
    @{ Name = 'an asynchronous image readback'; File = 'gpu/shadps4/video_core/texture_cache/texture_cache.h'; Old = 'deferred_readbacks = false;'; New = 'deferred_readbacks = true;' },
    @{ Name = 'a spinning graphics queue not noted'; File = 'gpu/shadps4/video_core/amdgpu/liverpool.cpp'; Old = "                    NoteQueueWait(noted, *wait_reg_mem, regs.reg_array, DcpFaultWatch::GraphicsQueue,`n                                  GfxQueueId, vo_port->IsVoLabel(wait_addr));`n"; New = '' },
    @{ Name = 'a flip label wait not noted'; File = 'gpu/shadps4/video_core/amdgpu/liverpool.cpp'; Old = "                        NoteQueueWait(noted, *wait_reg_mem, regs.reg_array, DcpFaultWatch::GraphicsQueue,`n                                      GfxQueueId, true);"; New = '' },
    @{ Name = 'a spinning compute queue not noted'; File = 'gpu/shadps4/video_core/amdgpu/liverpool.cpp'; Old = 'NoteQueueWait(noted, *wait_reg_mem, regs.reg_array, DcpFaultWatch::ComputeQueue, vqid + 1, false);'; New = '' },
    @{ Name = 'a finished queue wait left in the report'; File = 'gpu/shim/common/fault_watch.h'; Old = "            slot.since.store(0, std::memory_order_release);`n        }`n    }`n    void Saw("; New = "        }`n    }`n    void Saw(" },
    @{ Name = 'an earlier queue wait clears a later one'; File = 'gpu/shim/common/fault_watch.h'; Old = 'if (slot.owner.compare_exchange_strong(mine, 0, std::memory_order_acq_rel)) {'; New = 'if ((void)mine, slot.owner.exchange(0) || true) {' },
    @{ Name = 'an earlier queue wait overwrites the value of a later one'; File = 'gpu/shim/common/fault_watch.h'; Old = 'if (slot.owner.load(std::memory_order_acquire) == token) {'; New = 'if (token) {' },
    @{ Name = 'queue waits left out of the stall report'; File = 'gpu/shim/common/fault_watch.h'; Old = 'DescribeQueueWaits(state, now, out + n, size - static_cast<std::size_t>(n));'; New = '' }
)

$saveFiles = @('tests/screenshot_save_tests.c', 'src/runtime_savedata.c', 'src/runtime.h', 'src/compat_win.h', 'src/compat_win.c')
$saveMutations = @(
    @{ Name = 'an unmount that does not commit the photos'; Old = 'committed=commit(host,slots[slot].work);'; New = 'committed=0;' },
    @{ Name = 'a capture save cut short replaces the saved photos'; Old = "        remove_tree(work);`n        printf(`"Save: dropped"; New = "        rename(host,old); rename(work,host); remove_tree(old);`n        printf(`"Save: dropped" },
    @{ Name = 'a committed capture lost when its swap was interrupted'; Old = 'if (is_file(marker)) {'; New = 'if (0) {' },
    @{ Name = 'a second mount of an open photo bundle'; Old = 'if (slots[i].used && !strcmp(slots[i].host,host)) { pthread_mutex_unlock(&lock); return ERR_BAD_MOUNTED; }'; New = '' },
    @{ Name = 'a work copy left behind after a save'; Old = "    remove(marker);`n    remove_tree(old);`n    return 0;"; New = "    remove(marker);`n    return 0;" }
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

    $clangC = Join-Path $tc.Bin 'clang.exe'
    $buildSave = {
        param([string]$Dir, [string]$Exe, [string[]]$Extra)
        & $clangC '--target=x86_64-w64-mingw32' '-std=c11' '-Wall' '-Wextra' '-Werror' '-D_WIN32_WINNT=0x0A00' '-DNTDDI_VERSION=0x0A000007' `
            @Extra '-I' (Join-Path $Dir 'src') (Join-Path $Dir 'tests/screenshot_save_tests.c') (Join-Path $Dir 'src/runtime_savedata.c') `
            (Join-Path $Dir 'src/compat_win.c') '-lbcrypt' '-pthread' '-o' $Exe
    }
    $runSave = {
        param([string]$Dir, [string]$Exe)
        $saves = Join-Path $Dir 'user'
        New-Item -ItemType Directory -Force -Path $saves | Out-Null
        $env:SOS_TEST_SAVE_DIR = $saves
        try { return Invoke-TimedProgram $Exe 30 } finally { Remove-Item Env:SOS_TEST_SAVE_DIR -ErrorAction SilentlyContinue }
    }
    $saveBase = Join-Path $temp 'save'
    foreach ($relative in $saveFiles) { Copy-ToWorkspace $saveBase (Join-Path $root $relative) $relative | Out-Null }
    $saveExe = Join-Path $saveBase 'save.exe'
    & $buildSave $saveBase $saveExe @()
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the screenshot save test' }
    $run = & $runSave $saveBase $saveExe
    ($run.Text -split "`r?`n") | Where-Object { $_ -match '^\s+\[(ok|fail)\]|tests:|timed out' } | ForEach-Object { Write-Host $_ }
    Report 'screenshot save sequence (Windows)' ($run.Code -eq 0)

    $saveDetected = 0
    foreach ($mutation in $saveMutations) {
        $work = Join-Path $temp ('save_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
        foreach ($relative in $saveFiles) { Copy-ToWorkspace $work (Join-Path $root $relative) $relative | Out-Null }
        Edit-WorkspaceText (Join-Path $work 'src/runtime_savedata.c') $mutation.Old $mutation.New
        $mutatedExe = Join-Path $work 'save.exe'
        if (Test-Path -LiteralPath $mutatedExe) { Remove-Item -LiteralPath $mutatedExe -Force }
        & $buildSave $work $mutatedExe @('-w')
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $mutatedExe)) {
            Write-Host "  [fail] mutation '$($mutation.Name)' did not compile"
            continue
        }
        $mutatedRun = & $runSave $work $mutatedExe
        if ($mutatedRun.Code -ne 0) { $saveDetected++; Write-Host "  [ok]   mutation detected: $($mutation.Name)" }
        else { Write-Host "  [fail] mutation not detected: $($mutation.Name)" }
    }
    Report "screenshot save mutations: $saveDetected of $($saveMutations.Count) detected" ($saveDetected -eq $saveMutations.Count)

    $wsl = Get-Command wsl.exe -ErrorAction SilentlyContinue
    $gxx = $false
    if ($wsl) { $gxx = ((& wsl.exe -e sh -c 'command -v g++ >/dev/null 2>&1 && command -v gcc >/dev/null 2>&1 && echo ok' 2>$null) -join '').Trim() -eq 'ok' }
    if (-not $gxx) {
        Write-Host '  [n/a]  map screenshots test (Linux): no WSL with g++ and gcc (not applicable, not a failure)'
    } else {
        $linux = Join-Path $temp 'linux'
        foreach ($relative in ($files + $saveFiles | Select-Object -Unique)) { Copy-ToWorkspace $linux (Join-Path $root $relative) $relative | Out-Null }
        New-Item -ItemType Directory -Force -Path (Join-Path $linux 'user') | Out-Null
        $dirWsl = ((& wsl.exe -e wslpath -a ($linux.Replace('\', '/'))) | Select-Object -First 1).Trim()
        $exe = '/tmp/sos_map_screenshots_' + [guid]::NewGuid().ToString('N').Substring(0, 8)
        $script = "cd '$dirWsl' && g++ -std=c++20 -Wall -Wextra -Werror -O1 -pthread -I gpu/shim -DSOS_SOURCE_DIR='$dirWsl' tests/map_screenshots_tests.cpp -o '$exe' && " +
            "gcc -std=gnu11 -Wall -Wextra -O1 -pthread -I src tests/screenshot_save_tests.c src/runtime_savedata.c -o '$exe.save' || { rm -f '$exe' '$exe.save'; exit 97; }; " +
            "timeout 30 '$exe'; code=`$?; SOS_TEST_SAVE_DIR='$dirWsl/user' timeout 30 '$exe.save'; save=`$?; rm -f '$exe' '$exe.save'; " +
            "[ `$code -eq 0 ] && [ `$save -eq 0 ]"
        $output = & wsl.exe -e sh -c $script 2>&1
        $code = $LASTEXITCODE
        $shown = if ($code -eq 0) { $output | Where-Object { "$_" -match '^\s+\[(ok|fail)\]|checks,|tests:' } } else { $output }
        $shown | ForEach-Object { Write-Host "  $_" }
        if ($code -eq 97) { throw 'the map screenshots tests did not compile under WSL' }
        Report 'map screenshots and screenshot save tests (Linux, WSL g++/gcc)' ($code -eq 0)
    }
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}

exit $failures
