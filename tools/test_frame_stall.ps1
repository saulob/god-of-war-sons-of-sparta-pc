# SOS-8RNBA6 DEBUG_SAULO frame stall report, headless:
# 1. src/runtime_stall.c (episodes, return-address filter, report text, stall cause) and src/host_costs.c with stubbed
#    runtime and video core, on Windows
#    and, when WSL has a C compiler, on Linux.
# 2. The real src/runtime_thread.c wait snapshot (stack copy under the registry lock, bounds, GPU fault waits), Windows.
# 3. GnmDriver submit and GPU idle waits are noted (source check).
# Mutated copies must fail. No game, launcher, window or GPU; the repository is only read.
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

$reportFiles = @('src/runtime_stall.c', 'src/runtime_stall.h', 'src/runtime_performance.h', 'src/host_costs.c', 'src/startup_profile.h', 'src/guest_cpu.h',
    'src/runtime.h', 'src/compat_win.h', 'src/dcpgpu.h', 'src/runtime_log.h', 'tests/stall_report_tests.c')
$waitFiles = @('src/runtime_thread.c', 'src/runtime_wait.h', 'src/runtime.h', 'src/compat_win.h', 'src/guest_entry.c', 'src/guest_entry.h',
    'src/guest_cpu_native.c', 'src/guest_cpu.h', 'src/startup_profile.h', 'src/startup_phase.h', 'tests/stall_wait_tests.c')

$reportMutations = @(
    @{ Name = 'a stall reported a second early'; File = 'src/runtime_stall.c'; Old = 'stopped >= SOS_STALL_FIRST_MS ? 1u'; New = 'stopped + 1000 >= SOS_STALL_FIRST_MS ? 1u' },
    @{ Name = 'an excused sample ignored'; File = 'src/runtime_stall.c'; Old = 'if (count != t->count || excused) {'; New = 'if (count != t->count) {' },
    @{ Name = 'no report limit per session'; File = 'src/runtime_stall.c'; Old = ' || t->reports >= SOS_STALL_MAX_REPORTS) return SOS_STALL_NONE;'; New = ') return SOS_STALL_NONE;' },
    @{ Name = 'a jump read as a call'; File = 'src/runtime_stall.c'; Old = 'if (r[-5] == 0xE8) return 1;'; New = 'if (r[-5] == 0xE8 || r[-5] == 0xE9) return 1;' },
    @{ Name = 'stack words kept without a call before them'; File = 'src/runtime_stall.c'; Old = 'if (sos_stall_follows_call(before + sizeof(before))) out[found++] = word;'; New = 'out[found++] = word;' },
    @{ Name = 'the faulting instruction not described'; File = 'src/runtime_stall.c'; Old = 'if (runtime_is_guest_code(row->object))'; New = 'if (0 && runtime_is_guest_code(row->object))' },
    @{ Name = 'six rows at most (v0.3.0)'; File = 'src/runtime_stall.c'; Old = '#define STALL_ROWS 16'; New = '#define STALL_ROWS 6' },
    @{ Name = 'a stall the player left counted as recovered'; File = 'src/runtime_stall.c'; Old = 'advanced ? SOS_STALL_RESUMED : SOS_STALL_UNRESOLVED;'; New = 'advanced || 1 ? SOS_STALL_RESUMED : SOS_STALL_UNRESOLVED;' },
    @{ Name = 'Exit Game ends a freeze'; File = 'src/runtime_stall.c'; Old = 'if (advanced) t->frozen = 0;'; New = 't->frozen = 0;' },
    @{ Name = 'any stall counted as a freeze'; File = 'src/runtime_stall.c'; Old = 'if (stopped >= SOS_STALL_FROZEN_MS) t->frozen = 1;'; New = 't->frozen = 1;' },
    @{ Name = 'the PS4 call history left out of the report'; File = 'src/runtime_stall.c'; Old = "    runtime_history_dump();`n"; New = '' },
    @{ Name = 'a stall cause named by its largest part however small'; File = 'src/runtime_stall.c'; Old = 'if (most * 5 < wall * 2) {'; New = 'if (0) {' },
    @{ Name = 'other threads counted as the main thread'; File = 'src/host_costs.c'; Old = 'if (on_main_thread) add('; New = 'add(' },
    @{ Name = 'costs counted before anything watches them'; File = 'src/host_costs.c'; Old = '__atomic_load_n(&watching, __ATOMIC_RELAXED) ? now_ns() : 0'; New = 'now_ns()' }
)
$waitMutations = @(
    @{ Name = 'the stack copied without the thread stack bounds'; File = 'src/runtime_thread.c'; Old = 'if (from>=t->stack_low && from<t->stack_high) {'; New = 'if (from) {' },
    @{ Name = 'a GPU fault replaces a recorded wait'; File = 'src/runtime_thread.c'; Old = ' || __atomic_load_n(&t->wait_point,__ATOMIC_RELAXED)) return 0;'; New = ') return 0;' },
    @{ Name = 'the wait stack not recorded'; File = 'src/runtime_thread.c'; Old = "        __atomic_store_n(&t->wait_stack,stack,__ATOMIC_RELAXED);`n"; New = '' },
    @{ Name = 'the main thread listed like any other'; File = 'src/runtime_thread.c'; Old = 'if (t==main_thread && (waits'; New = 'if (0 && (waits' },
    @{ Name = 'the minimum wait ignored'; File = 'src/runtime_thread.c'; Old = ' && now>=since && now-since>=min_ms;'; New = '!=NULL;'; Expect = 'a wait shorter than the minimum is not listed' }
)

function New-Workspace([string]$Dir, [string[]]$Files) {
    foreach ($relative in $Files) { Copy-ToWorkspace $Dir (Join-Path $root $relative) $relative | Out-Null }
}

$temp = New-SosTestDirectory 'frame_stall'
try {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $clang = Join-Path $tc.Bin 'clang.exe'
    $flags = @('--target=x86_64-w64-mingw32', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-D_WIN32_WINNT=0x0A00',
        '-DNTDDI_VERSION=0x0A000007', '-pthread')
    $buildReport = {
        param([string]$Dir, [string]$Exe, [string[]]$Extra)
        $null = Invoke-ClangBuild $clang (@($flags) + @($Extra) + @('-I', (Join-Path $Dir 'src'), (Join-Path $Dir 'tests/stall_report_tests.c'),
            (Join-Path $Dir 'src/runtime_stall.c'), (Join-Path $Dir 'src/host_costs.c'), '-o', $Exe)) @($Dir)
    }
    $buildWait = {
        param([string]$Dir, [string]$Exe, [string[]]$Extra)
        $null = Invoke-ClangBuild $clang (@($flags) + @($Extra) + @('-I', (Join-Path $Dir 'src'), '-I', (Join-Path $root 'launcher'), '-I', (Join-Path $root 'gpu/shim'),
            (Join-Path $Dir 'tests/stall_wait_tests.c'), (Join-Path $Dir 'src/runtime_thread.c'), (Join-Path $Dir 'src/guest_entry.c'),
            (Join-Path $Dir 'src/guest_cpu_native.c'),
            (Join-Path $PSScriptRoot 'startup_profile_stubs.c'), '-o', $Exe)) @($Dir)
    }

    foreach ($suite in @(
            @{ Name = 'report'; Files = $reportFiles; Build = $buildReport; Mutations = $reportMutations },
            @{ Name = 'wait'; Files = $waitFiles; Build = $buildWait; Mutations = $waitMutations })) {
        $base = Join-Path $temp ($suite.Name + '_base')
        New-Workspace $base $suite.Files
        $exe = Join-Path $base 'test.exe'
        & $suite.Build $base $exe @()
        if ($LASTEXITCODE -ne 0) { throw "could not compile the stall $($suite.Name) test" }
        $run = Invoke-TimedProgram $exe 30
        Write-Host $run.Text.TrimEnd()
        Report "stall $($suite.Name) test (Windows)" ($run.Code -eq 0)
        $detected = 0
        foreach ($mutation in $suite.Mutations) {
            $work = Join-Path $temp ($suite.Name + '_mut_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
            New-Workspace $work $suite.Files
            Edit-WorkspaceText (Join-Path $work $mutation.File) $mutation.Old $mutation.New
            $mutatedExe = Join-Path $work 'test.exe'
            $build = { & $suite.Build $work $mutatedExe @('-w') }.GetNewClosure()
            if (Test-MutationDetected $mutation.Name $build $mutatedExe -File $mutation.File -Expect "$($mutation['Expect'])") { $detected++ }
        }
        Report "stall $($suite.Name) mutations: $detected of $($suite.Mutations.Count) detected" ($detected -eq $suite.Mutations.Count)
    }

    # A guest blocked in a GnmDriver submit names its wait (the R4089 watchdog forces sceGnmSubmitDone).
    $gnm = [IO.File]::ReadAllText((Join-Path $root 'gpu/shadps4/core/libraries/gnmdriver/gnmdriver.cpp'))
    Report 'GnmDriver submissions take the noted submit lock' (
        $gnm -notmatch 'scoped_lock\s+\w+\s*\{\s*m_submit_lock\s*\}' -and
        ([regex]::Matches($gnm, 'const auto lk = LockSubmissions\(\);')).Count -eq 5)
    Report 'GnmDriver notes the GPU idle and submit lock waits' (
        $gnm -match 'runtime_thread_note_wait\("GPU idle wait"' -and $gnm -match 'runtime_thread_note_wait\("GPU submit lock"')

    if (-not (Test-WslCompiler)) {
        Write-Host '  [n/a]  stall report test (Linux): no WSL with a C compiler (not applicable, not a failure)'
    } else {
        $linux = Join-Path $temp 'linux'
        New-Workspace $linux $reportFiles
        $dirWsl = ((& wsl.exe -d UbuntuBuild -e wslpath -a ($linux.Replace('\', '/'))) | Select-Object -First 1).Trim()
        $exe = '/tmp/sos_frame_stall_' + [guid]::NewGuid().ToString('N').Substring(0, 8)
        $script = $script:WslCompilers + "cd '$dirWsl' && `$GCC -std=gnu11 -Wall -Wextra -Werror -O1 -pthread -I src tests/stall_report_tests.c src/runtime_stall.c src/host_costs.c -o '$exe' || exit 97; timeout 30 '$exe'; code=`$?; rm -f '$exe'; exit `$code"
        $output = & wsl.exe -d UbuntuBuild -e sh -c $script 2>&1
        $code = $LASTEXITCODE
        $output | ForEach-Object { Write-Host "  $_" }
        if ($code -eq 97) { throw 'the stall report test did not compile under WSL' }
        Report 'stall report test (Linux, WSL)' ($code -eq 0)
    }
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}

exit $failures
