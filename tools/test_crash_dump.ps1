# Headless proof of crash dump discovery, same-execution pairing, MDMP/size/age validation, optional attachment,
# session-number reservation in runtime_log.c, and Vulkan device-lost vs generic crash diagnostics, plus mutations.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')

$temp = New-SosTestDirectory 'crash_dump'

try {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $prefix = Split-Path $tc.Bin -Parent
    $clang = Join-Path $tc.Bin 'clang.exe'
    $clangxx = Join-Path $tc.Bin 'clang++.exe'
    $target = '--target=x86_64-w64-mingw32'
    $cFlags = @($target, '-std=c11', '-Wall', '-Wextra', '-O1')
    $version = [regex]::Match((Get-Content -LiteralPath (Join-Path $root 'CMakeLists.txt') -Raw),
        'project\(sons_of_sparta_pc VERSION (\d+\.\d+\.\d+)').Groups[1].Value
    $cxxFlags = @($target, '-std=c++20', '-Wall', '-Wextra', '-O1', (Get-StringDefine 'SOS_PORT_VERSION' $version))

    $copyFiles = @(
        'launcher/bug_report.h',
        'launcher/bug_report.cpp',
        'launcher/session_outcome.h',
        'launcher/log_scrubber.h',
        'launcher/log_scrubber.cpp',
        'launcher/game_profile.h',
        'launcher/game_profile.cpp',
        'launcher/sos_resolution.h',
        'launcher/sos_resolution_sites.h',
        'launcher/utf8.h',
        'launcher/localization/ui_text.h',
        'launcher/localization/ui_text.cpp',
        'launcher/localization/pt_br_ui_text.inc',
        'src/runtime_log.h',
        'src/runtime_log.c',
        'src/runtime_session_log.c',
        'src/crash_guard.h',
        'src/crash_guard.c',
        'src/cxx_exception_type.h',
        'src/host_module.h',
        'src/host_module.c',
        'src/startup_phase.h',
        'src/startup_phase.c',
        'src/game_build.h',
        'src/net/json.h',
        'src/net/json.cpp'
    )

    $newWorkspace = {
        param([string]$Dir)
        foreach ($rel in $copyFiles) {
            Copy-ToWorkspace $Dir (Join-Path $root $rel) $rel | Out-Null
        }
    }

    $buildIn = {
        param([string]$Dir, [string]$Exe, [string[]]$Extra)
        $inc = @('-I', (Join-Path $Dir 'launcher'), '-I', (Join-Path $Dir 'src'), '-I', (Join-Path $prefix 'include'))
        $objs = New-Object System.Collections.Generic.List[string]
        foreach ($cSrc in @('src/runtime_log.c', 'src/runtime_session_log.c', 'src/crash_guard.c', 'src/host_module.c', 'src/startup_phase.c')) {
            $obj = Join-Path $Dir ([IO.Path]::GetFileNameWithoutExtension($cSrc) + '.o')
            $null = Invoke-ClangBuild $clang (@($cFlags) + @($Extra) + @($inc) + @('-c', (Join-Path $Dir $cSrc), '-o', $obj)) @($Dir)
            if ($LASTEXITCODE -ne 0) { return }
            $objs.Add($obj)
        }
        $cxxSources = @(
            (Join-Path $root 'tests/crash_dump_tests.cpp'),
            (Join-Path $Dir 'launcher/bug_report.cpp'),
            (Join-Path $Dir 'launcher/log_scrubber.cpp'),
            (Join-Path $Dir 'launcher/game_profile.cpp'),
            (Join-Path $Dir 'launcher/localization/ui_text.cpp'),
            (Join-Path $Dir 'src/net/json.cpp')
        )
        foreach ($src in $cxxSources) {
            $obj = Join-Path $Dir ([IO.Path]::GetFileNameWithoutExtension($src) + '.o')
            $null = Invoke-ClangBuild $clangxx (@($cxxFlags) + @($Extra) + @($inc) + @('-c', $src, '-o', $obj)) @($Dir)
            if ($LASTEXITCODE -ne 0) { return }
            $objs.Add($obj)
        }
        & $clangxx $target '-o' $Exe @($objs) '-ldbghelp'
    }

    $base = Join-Path $temp 'base'
    & $newWorkspace $base
    $exe = Join-Path $base 'crash_dump_tests.exe'
    & $buildIn $base $exe @()
    if ($LASTEXITCODE -ne 0) { throw 'could not compile crash_dump_tests' }
    $run = Invoke-TimedProgram $exe
    Write-Host $run.Text.TrimEnd()
    $result = $run.Code

    $mutations = @(
        @{ Name = 'a clipped log loses its latest display lines'; File = 'launcher/bug_report.cpp'; Old = 'if (!display.empty()) prefix +='; New = 'if (false) prefix +=' },
        @{ Name = 'only the end of the log is searched for display lines'; File = 'launcher/bug_report.cpp'; Old = 'kDisplayScanBytes = 8 * 1024 * 1024;'; New = 'kDisplayScanBytes = 256 * 1024;' },
        @{ Name = 'the display lines lose their order'; File = 'launcher/bug_report.cpp'; Old = '    std::sort(latest.begin(), latest.end());'; New = '' },
        @{ Name = 'the session facts lose the vblank'; File = 'launcher/bug_report.cpp'; Old = ', "VideoOut: vblank ",'; New = ',' },
        @{ Name = 'the session facts lose the rendering route'; File = 'launcher/bug_report.cpp'; Old = '"GPU: rendering=", '; New = '' },
        @{ Name = 'every dialogue event is a session fact'; File = 'launcher/bug_report.cpp'; Old = '"Skip Dialogue: off"'; New = '"Skip Dialogue: "' },
        @{ Name = 'a clipped log loses its fixed shaders'; File = 'launcher/bug_report.cpp'; Old = '{"Shader: interpolated integer fix, ", 8}, '; New = '' },
        @{ Name = 'a clipped log keeps one performance window'; File = 'launcher/bug_report.cpp'; Old = '{"Performance: ", 6}'; New = '{"Performance: ", 1}' },
        @{ Name = 'a clipped log loses the startup times'; File = 'launcher/bug_report.cpp'; Old = '{"Performance timeline: ", 1}, '; New = '' },
        @{ Name = 'a clipped log loses its start'; File = 'launcher/bug_report.cpp'; Old = 'if (!startup.empty()) prefix +='; New = 'if (false) prefix +=' },
        @{ Name = 'the startup section stops where the session facts do'; File = 'launcher/bug_report.cpp'; Old = 'kStartupScanBytes = 1024 * 1024;'; New = 'kStartupScanBytes = 128 * 1024;' },
        @{ Name = 'the causes of the stalls are not kept'; File = 'launcher/bug_report.cpp'; Old = '"Frame stall cause: ", '; New = '' },
        @{ Name = 'the startup section takes every line'; File = 'launcher/bug_report.cpp'; Old = '        if (!wanted) continue;'; New = '' },
        @{ Name = 'crowded sections push out the end mark'; File = 'launcher/bug_report.cpp'; Old = "            if (prefix.size() > kMostPrefixBytes) prefix.resize(prefix.rfind('\n', kMostPrefixBytes - 1) + 1);`n            prefix += ""== end of the log ==\n"";"; New = "            prefix += ""== end of the log ==\n"";`n            prefix.resize(std::min(prefix.size(), kMostPrefixBytes));" },
        @{ Name = 'unrelated dump name accepted as same execution'; File = 'launcher/bug_report.cpp'; Old = 'if (expected.empty() || Utf8(dump.filename()) != expected) return DumpProblem::kNotThisLog;'; New = 'if (expected.empty()) return DumpProblem::kNotThisLog;' },
        @{ Name = 'MDMP magic validation removed'; File = 'launcher/bug_report.cpp'; Old = 'if (size < kFewestDumpBytes || !StartsLikeMinidump(dump)) return DumpProblem::kNotADump;'; New = 'if (size < kFewestDumpBytes) return DumpProblem::kNotADump;' },
        @{ Name = 'dump max size limit removed'; File = 'launcher/bug_report.cpp'; Old = 'if (size > kMostDumpBytes) return DumpProblem::kTooLarge;'; New = 'if (false) return DumpProblem::kTooLarge;' },
        @{ Name = 'dump age pairing window removed'; File = 'launcher/bug_report.cpp'; Old = 'if (std::abs(std::difftime(dump_time, log.written)) > kDumpPairingSeconds) return DumpProblem::kNotThisLog;'; New = 'if (false) return DumpProblem::kNotThisLog;' },
        @{ Name = 'dump attachment becomes mandatory'; File = 'launcher/bug_report.cpp'; Old = '    const bool dump_valid = log.crash && CheckCrashDump(log, log.crash->path, now) == DumpProblem::kNone;'; New = '    const bool dump_valid = log.crash && CheckCrashDump(log, log.crash->path, now) == DumpProblem::kNone; if (!dump_valid) return std::nullopt;' },
        @{ Name = 'generic crash mislabeled as device lost'; File = 'launcher/bug_report.cpp'; Old = '    } else if (saw_crash_line) {'; New = '    } else if (saw_crash_line) { diag.device_lost = true; diag.device_lost_reason = "fabricated";' },
        @{ Name = 'later device-lost line replaces authoritative root cause'; File = 'launcher/bug_report.cpp'; Old = '        if (line.starts_with("GPU device lost: first detected in ")) {' + "`n" + '            if (!diag.device_lost) {'; New = '        if (line.starts_with("GPU device lost: first detected in ")) {' + "`n" + '            if (true) {' },
        @{ Name = 'the GPU trace summary is not extracted'; File = 'launcher/bug_report.cpp'; Old = 'if (diag.gpu_trace_summary.empty() && line.starts_with(kGpuTraceSummaryMark)) {'; New = 'if (false) {' },
        @{ Name = 'a later GPU trace summary replaces the first'; File = 'launcher/bug_report.cpp'; Old = 'if (diag.gpu_trace_summary.empty() && line.starts_with(kGpuTraceSummaryMark)) {'; New = 'if (line.starts_with(kGpuTraceSummaryMark)) {' },
        @{ Name = 'the GPU trace summary is not bounded'; File = 'launcher/bug_report.cpp'; Old = 'BoundedSingleLine(line.substr(kGpuTraceSummaryMark.size()), kMaxTraceSummaryChars)'; New = 'std::string(line.substr(kGpuTraceSummaryMark.size()))' },
        @{ Name = 'the trace summary is sent only with driver fault data'; File = 'launcher/bug_report.cpp'; Old = 'diag.device_lost && (diag.device_fault_available || !diag.gpu_trace_summary.empty())'; New = 'diag.device_lost && diag.device_fault_available' },
        @{ Name = 'the trace summary pushes out the driver fault'; File = 'launcher/bug_report.cpp'; Old = 'fault.empty() ? trace : fault + "; " + trace'; New = 'trace' },
        @{ Name = 'a clipped desktop log loses its session facts'; File = 'launcher/bug_report.cpp'; Old = '[&](std::string_view prefix) { return line.starts_with(prefix); });'; New = '[&](std::string_view) { return false; });' },
        @{ Name = 'the session facts carry the extension list'; File = 'launcher/bug_report.cpp'; Old = 'return !line.starts_with(kDesktopFactExclusion) &&'; New = 'return !line.empty() &&' },
        @{ Name = 'the log folder stamp ignores size and time'; File = 'launcher/bug_report.cpp'; Old = 'if (!entry) stamp.push_back({name, bytes, written});'; New = 'if (!entry) stamp.push_back({name, 0, {}});' },
        @{ Name = 'a refresh drops the player''s chosen log'; File = 'launcher/bug_report.cpp'; Old = 'if (chosen_by_player && selected < before.size()) {'; New = 'if (false) {' },
        @{ Name = 'an outcome added to a listed session is not a new failure'; File = 'launcher/bug_report.cpp'; Old = 'if (known == before.end() || (!known->failed && !known->Crashed())) return true;'; New = 'if (known == before.end()) return true;' },
        @{ Name = 'runtime_log ignores .dmp when choosing next session number'; File = 'src/runtime_log.c'; Old = '    if (!strcmp(rest, ".log") || !strcmp(rest, ".dmp")) return number;'; New = '    if (!strcmp(rest, ".log")) return number;' }
    )

    $detected = 0
    foreach ($mutation in $mutations) {
        $work = Join-Path $temp ('mut_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
        & $newWorkspace $work
        Edit-WorkspaceText (Join-Path $work $mutation.File) $mutation.Old $mutation.New
        $mutExe = Join-Path $work 'crash_dump_tests.exe'
        $build = { & $buildIn $work $mutExe @('-w') }.GetNewClosure()
        if (Test-MutationDetected $mutation.Name $build $mutExe) { $detected++ } else { $result = 1 }
    }
    Write-Host "crash-dump mutations: $detected of $($mutations.Count) detected"
    exit $result
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories -ClearReadOnly
}
