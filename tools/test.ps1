<#
.SYNOPSIS
  The one headless validation command: build parity of CUSA57767 1.00 and 1.01, the pad and title input path, the controller
  prompts and Settings dialog glyphs, True Ultrawide, Skip Intro and AvPlayer (including the decoded NV12 frame copy), the graphics imports and pixel input state, the texture cache and tiled ownership checks, the Vulkan robustness groups (graceful device lost, low VRAM fallback, sampler lifetime, NVIDIA stability), the frame rate
  model, Hermes Mode early unlock, The Pit early unlock, the cheats, the shutdown lifecycle, display mode and cursor policy of the host, the updater (timeouts, size limits, redirects, retries, self-update selection) on a loopback server, the launcher tests, launcher robustness (placement, startup stages, Escape, Bug Report feedback) and the launcher renderer (60 Hz pacing, minimized wake policy, telemetry, Direct3D 11 primary on Windows with pinned modules, software fallback), online play and its isolated test instances, the Bug Report system (WebSocket protocol, resumable crash dump upload, private admin dashboard, My reports history), the progress reporter and git whitespace. No game,
  launcher, window or audio device is started.
.DESCRIPTION
  A group that passed is remembered under build\test-cache with a fingerprint of everything it depends on: the content of the
  working tree (committed, changed and new files), its test scripts and the helpers they load, the toolchain, the machine
  identity it needs (WSL toolchain, GPU and driver, Android SDK) and, for build-specific groups, the local game data. The next
  run reports such a group as CACHED PASS, with the run it comes from, instead of running it again, as long as the fingerprint is
  identical; any change, a failed, interrupted or incomplete result, a skipped part and the groups that need the connected
  device or measure the machine always run. An interrupted run resumes the same way. The report says why a group ran again.
  Groups that measure real time are reused only inside the run that ran them. A group whose compiled test reads a known set of
  files stays cached when only other files changed. With -Linux the Linux suites are cached the same way (their report counts
  CACHED). SOS_TEST_CACHE_MODE=off disables the cache; -Fresh ignores earlier results on both platforms.
  Each invocation has a session of its own and -Fresh applies to that invocation only: the next one without it reuses the earlier
  results again, and nothing is left in the PowerShell session.

  Without -Full, -AndroidTests or -Filter it runs the current development focus ($focus below: the Android port, the startup overlay and the
  validation tools); -Full runs every group and is the gate before a release (tools\package-release.ps1 runs it).
  Every group runs even after one fails; the exit code is non-zero when any failed. Nothing is built by this script: the
  groups compile their own small test programs in a temporary folder, as before.

  Independent groups run beside each other, each in its own worker process: 3 at a time (fewer on a small CPU), never more
  than 4 (-TestJobs, SOS_TEST_JOBS or -Sequential). Groups that share the WSL distribution, the GPU build tree or loopback
  ports take turns, and groups that measure real time run alone, after the others (see $groupSchedule). A group's output is
  printed whole when it ends, so with several jobs the groups finish in a different order than the list; the results and the
  exit code do not depend on it. The durations of passing groups are kept in build\test-history\timings.json and order the
  next run (the longest first). Before any group starts, the static audit checks the scripts of the selected groups
  (mutation anchors, named repository files, included headers): a group whose script is stale fails at once, in seconds.

  Run by hand, the script runs itself as one captured step: the terminal shows one progress area and a report, and the
  complete output is under build\logs\validation\run_NNN (latest\ is a copy of the newest run: summary.txt, summary.json,
  validation.log, one log per group under suites\). -Verbose, CI or -List keep the plain output in the terminal.

  While a group runs, a progress block (percentage, bar, completed groups, elapsed time, ETA, check count so far, previous
  group) is printed at its start and refreshed on a timer: one carriage-return line with a | / - \ spinner every 500 ms in a
  terminal, a RUNNING text line every 15 s when output is redirected. A timing table and the slowest groups follow the last
  group. The check count is the number the group's own output reports; no total is invented.

  Each group is BUILD-SPECIFIC or SHARED HOST. A build-specific group must report both supported builds (the versions of
  scripts\game_profiles.py, listed by scripts\build_parity_check.py --builds) in its output and must not skip a part for one
  of them; the first group checks every build-specific table against that inventory. To cover a new build-specific feature:
  register it in scripts\build_parity_check.py, then add its test as a 'build' group here.

  A supported build is a contract of the port, checked on every run whatever is installed here. Local game data is extra
  evidence: a real boot image (build\image, then build\research\image), the prepared game folder and the extracted package
  layers are only read, and a group that finds none of them for a build reports it as EVIDENCE lines instead of failing or
  skipping. The last block of the run sums it up for each build: the contract (PASS or FAIL), the real image (PASS, FAIL or
  DATA UNAVAILABLE) and the prepared content (AVAILABLE or NOT INSTALLED). DATA UNAVAILABLE is neither a pass nor a failure.
.PARAMETER TimeoutSeconds
  Fails a group that runs longer than this.
.PARAMETER Detail
  Shows the whole output of passing groups, not only its last line.
.PARAMETER Filter
  Runs only the groups whose name matches one of these wildcard patterns (comma-separated or repeated), for example
  -Filter session-diagnostics,posix-*. The order of the full run is kept.
.PARAMETER List
  Lists every group (name, scope, title) and exits without running anything.
.PARAMETER Full
  Every group: the complete headless gate (CODE REVIEW FINAL, release).
.PARAMETER Linux
  The Linux headless tests in the WSL distribution UbuntuBuild (tools/build.sh), resolved and started from here: no WSL command,
  path or bash by hand. Alone it builds what is stale and runs the whole Linux gate; with -Filter it runs only the Linux suites
  with those names (wildcards allowed) on the existing build, never the whole gate. Combines with -Full (Windows and Linux) and
  -AndroidTests, in one report that names the platform of every step. -SkipLinux does not apply.
.PARAMETER Serial
  The Android device the FEX tests use (adb serial); ANDROID_SERIAL is the default.
.PARAMETER AndroidTests
  The Android groups on their own (part of -AndroidAll). With -Filter, only the Android groups and FEX programs that match: a
  name such as native-hooks, cheats or skip-dialogue runs the matching programs of the android-fex group on the device (the report
  names them); android-fex runs all of them.
.PARAMETER AndroidAll
  The whole Android validation, one step after another: prerequisites, the Android tests, every Android build
  configuration (the ones this port cannot build are reported BLOCKED with the reason), the release signing check, the
  signed ARM64 Release (-RequireSigned -NoDist) and its final APK checks. A failed step does not stop the independent ones.
  No device, install or launch.
.PARAMETER All
  The incremental Windows build, the Linux build and its headless tests through WSL, the -Full tests and the Android builds
  of -AndroidAll, with one report.
.PARAMETER ValidationReport
  Only the tests of the validation reports, in this PowerShell, in Windows PowerShell 5.1 and in WSL. Nothing is compiled.
.PARAMETER TestJobs
  Groups to run at once (1 to 4). Default 3, fewer on a small CPU; SOS_TEST_JOBS sets it for a whole session.
.PARAMETER Sequential
  One group at a time, in the order of the list, in this process (the behavior before -TestJobs).
.PARAMETER FailFast
  Stops at the first failed group: running groups are stopped, the rest are not started and are reported as not run. The
  report and the logs are kept. Without it every group runs. With -All or -AndroidAll the steps after the first failed one
  are reported BLOCKED.
.PARAMETER Fresh
  Ignores the results of earlier runs: every selected group runs its checks again, including the groups the result cache could
  reuse. Compiled test programs whose inputs are unchanged are still reused (that is not Clean: nothing is deleted). Results of
  this same validation run (for example the Android groups that -Full already ran) are reused once, as the checks ran now.
.PARAMETER Preflight
  Only the cheap checks, in seconds: the static audit of every test script, the Linux FFmpeg build host (WSL) and the
  Android release signing. Nothing is compiled, downloaded or installed. Runs alone (with -SkipLinux or -Verbose).
.PARAMETER SkipLinux
  With -All or -ValidationReport: does not run the WSL steps (groups that check Linux parity through WSL still do).
.PARAMETER Verbose
  Prints every line in the terminal instead of the progress area and the report.
.EXAMPLE
  .\tools\test.ps1
.EXAMPLE
  .\tools\test.ps1 -Full
.EXAMPLE
  .\tools\test.ps1 -AndroidAll
.EXAMPLE
  .\tools\test.ps1 -Filter 'session-diagnostics','posix-fault-signal','crash-*'
.EXAMPLE
  .\tools\test.ps1 -Linux -Filter avplayer
.EXAMPLE
  .\tools\test.ps1 -AndroidTests -Filter native-hooks
.EXAMPLE
  .\tools\test.ps1 -List
#>
[CmdletBinding(PositionalBinding = $false)]
param([int]$TimeoutSeconds = 900, [switch]$Detail, [string[]]$Filter = @(), [switch]$List, [switch]$Full, [switch]$AndroidTests,
      [switch]$AndroidAll, [switch]$All, [switch]$ValidationReport, [switch]$SkipLinux, [int]$TestJobs = 0, [switch]$Sequential,
      [switch]$FailFast, [switch]$Preflight, [switch]$Linux, [switch]$Fresh, [string]$Serial = '', [Parameter(DontShow)][string]$GroupWorker = '', [Parameter(DontShow)][switch]$PrepareOnly)

. (Join-Path $PSScriptRoot '_test_scope.ps1')
if (Test-PublicTestRun $GroupWorker $PID) {
    $scope = Enter-TestScope ([bool]$Fresh) $PID
    $scopeCode = 1
    try {
        & $PSCommandPath @PSBoundParameters
        $scopeCode = if ($null -eq $LASTEXITCODE) { 0 } else { $LASTEXITCODE }
    } finally { Exit-TestScope $scope }
    exit $scopeCode
}

. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_progress.ps1')
. (Join-Path $PSScriptRoot '_test_runner.ps1')
. (Join-Path $PSScriptRoot '_validation.ps1')
. (Join-Path $PSScriptRoot '_test_scheduler.ps1')
. (Join-Path $PSScriptRoot '_test_history.ps1')
. (Join-Path $PSScriptRoot '_harness_audit.ps1')
. (Join-Path $PSScriptRoot '_test_cache.ps1')
. (Join-Path $PSScriptRoot '_wsl_deps.ps1')
$showVerbose = [bool]($PSBoundParameters.ContainsKey('Verbose') -and $PSBoundParameters['Verbose'])
$VerbosePreference = 'SilentlyContinue'
if ($Serial) { $env:ANDROID_SERIAL = $Serial }
$null = Initialize-TestSession
if (-not $GroupWorker -and ($shortTemp = Select-SosTestTempRoot)) {
    Write-Host "Test temp folder: $shortTemp (TEMP is too long or has spaces or non-ASCII characters for the test programs)"
    $env:TEMP = $env:TMP = $shortTemp
}
if ($Fresh) { $env:SOS_TEST_CACHE_MODE = 'rerun' }
if ($ValidationReport) {
    if (@($PSBoundParameters.Keys | Where-Object { $_ -notin 'ValidationReport', 'SkipLinux', 'Verbose' }).Count) { Stop-Tool '-ValidationReport runs alone (with -SkipLinux or -Verbose)' }
    . (Join-Path $PSScriptRoot '_validation_project.ps1')
    exit (Invoke-ValidationReportTests (New-ProjectValidationContext $script:RepoRoot ([bool]$SkipLinux)) $showVerbose)
}
if ($AndroidAll -or $All) {
    $other = @($PSBoundParameters.Keys | Where-Object { $_ -notin 'AndroidAll', 'All', 'SkipLinux', 'Verbose', 'TestJobs', 'Sequential', 'FailFast', 'Fresh' })
    if (($AndroidAll -and $All) -or $other.Count) { Stop-Tool '-AndroidAll and -All run alone (with -SkipLinux, -TestJobs, -Sequential, -FailFast, -Fresh or -Verbose)' }
    . (Join-Path $PSScriptRoot '_validation_project.ps1')
    $context = New-ProjectValidationContext $script:RepoRoot ([bool]$SkipLinux)
    $context.FailFast = [bool]$FailFast
    $context.TestArguments = @(if ($Sequential) { '-Sequential' } elseif ($TestJobs -gt 0) { '-TestJobs'; "$TestJobs" }) + @(if ($FailFast) { '-FailFast' })
    exit (Invoke-ProjectValidation $context ([bool]$All) $showVerbose)
}
if ($Linux) {
    $other = @($PSBoundParameters.Keys | Where-Object { $_ -notin 'Linux', 'Full', 'AndroidTests', 'Filter', 'TestJobs', 'Sequential', 'FailFast', 'Fresh', 'Serial', 'Verbose' })
    if ($other.Count) { Stop-Tool "-Linux combines with -Full, -AndroidTests, -Filter, -TestJobs, -Sequential, -FailFast, -Fresh, -Serial and -Verbose, not with -$($other -join ', -')" }
    if ($Full -and $Filter.Count) { Stop-Tool '-Full runs every group: it does not combine with -Filter' }
    if ($TestJobs -lt 0 -or $TestJobs -gt 4) { Stop-Tool '-TestJobs is 1 to 4' }
    if ($Sequential -and $TestJobs -gt 0) { Stop-Tool '-Sequential and -TestJobs do not combine' }
    . (Join-Path $PSScriptRoot '_validation_project.ps1')
    Sync-GpuDependencies
    $context = New-ProjectValidationContext $script:RepoRoot $false
    $context.FailFast = [bool]$FailFast
    $context.TestArguments = @(if ($Sequential) { '-Sequential' } elseif ($TestJobs -gt 0) { '-TestJobs'; "$TestJobs" }) + @(if ($FailFast) { '-FailFast' })
    $spec = @{ Mode = 'test'; Windows = [bool]$Full; Linux = $true; Android = [bool]$AndroidTests; Clean = $false; Full = [bool]$Full
               Filter = @($Filter | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
               Command = ((@('test.ps1') + @(ConvertTo-ScriptArguments $PSBoundParameters)) -join ' ') }
    exit (Invoke-PlatformRun $context $spec $showVerbose)
}
if ($Preflight -and @($PSBoundParameters.Keys | Where-Object { $_ -notin 'Preflight', 'SkipLinux', 'Verbose' }).Count) { Stop-Tool '-Preflight runs alone (with -SkipLinux or -Verbose)' }
if ($SkipLinux -and -not $Preflight) { Stop-Tool '-SkipLinux applies to -All, -AndroidAll, -Preflight and -ValidationReport' }
if ($TestJobs -lt 0 -or $TestJobs -gt 4) { Stop-Tool '-TestJobs is 1 to 4' }
if ($Sequential -and $TestJobs -gt 0) { Stop-Tool '-Sequential and -TestJobs do not combine' }
if ($Full -and ($Filter.Count -or $AndroidTests)) { Stop-Tool '-Full runs every group: it does not combine with -Filter or -AndroidTests' }
if ($PrepareOnly -and ($Full -or -not $Filter.Count)) { Stop-Tool '-PrepareOnly measures the preparation of the groups -Filter names; it runs none' }
if (-not ($env:SOS_VALIDATION_CHILD -or $env:CI -or $showVerbose -or $List -or $GroupWorker -or $PrepareOnly)) {
    # The supported build evidence block of the run goes into the report.
    $evidence = {
        param($step, $status)
        $text = Read-ValidationText $step.Log
        $start = $text.IndexOf('Supported build evidence')
        if ($start -lt 0) { return }
        $block = $text.Substring($start) -split '\r?\n' | Where-Object { $_.Trim() -and $_ -notmatch '^Failed: ' }
        return @{ Info = @($block | Select-Object -First 16) }
    }
    $platform = if ($AndroidTests) { 'Android' } else { 'Windows' }
    exit (Invoke-CompactScript $PSCommandPath $PSBoundParameters $(if ($AndroidTests) { 'Android tests' } else { 'Tests' }) $(if ($AndroidTests) { 'Android tests' } else { 'Tests' }) $platform.ToUpperInvariant() 'tests.log' $false $false $evidence)
}
# Only this run reports to the validation run: a test that starts its own test runner does not.
if ($env:SOS_VALIDATION_SUITES) {
    Enable-ValidationMarkers $env:SOS_VALIDATION_SUITES
    Remove-Item Env:\SOS_VALIDATION_SUITES
}
$root = $script:RepoRoot
$shell = (Get-Process -Id $PID).Path
if ($Preflight) {
    . (Join-Path $PSScriptRoot '_validation_project.ps1')
    $context = New-ProjectValidationContext $root ([bool]$SkipLinux)
    $found = Invoke-PreflightChecks $context $true
    $found.Lines | ForEach-Object { Write-Host "  $_" -ForegroundColor Green }
    $found.Errors | ForEach-Object { Write-Host "  $_" -ForegroundColor Red }
    Write-Host "Preflight: $($found.Errors.Count) problem(s)"
    exit $(if ($found.Errors.Count) { 1 } else { 0 })
}
$script:GroupChecks = [long]0
$script:SupportedBuilds = $null
$script:Skipped = New-Object System.Collections.Generic.List[string]
$script:DataUnavailable = New-Object System.Collections.Generic.List[string]
$script:EvidenceRecords = New-Object System.Collections.Generic.List[object]
$script:Outcomes = New-Object System.Collections.Generic.List[object]
$script:CoverageLines = New-Object System.Collections.Generic.List[string]
$script:CurrentStep = $null
# The current group's output, exit codes and timeout, for its own log and result marker in a validation run.
$script:GroupLines = New-Object System.Collections.Generic.List[string]
$script:GroupCodes = New-Object System.Collections.Generic.List[long]
$script:GroupTimedOut = $false
$script:GroupCancelled = $false
$script:GroupCleanup = $null

function Result([string]$State, [string]$Reason = '') { [pscustomobject]@{ State = $State; Reason = $Reason } }

# PASS, FAIL or SKIPPED of a group as the status of a validation step: a crash code or a timeout is told apart.
function Get-GroupStatus([string]$State) {
    if ($State -eq 'PASS') { return 'passed' }
    if ($State -ne 'FAIL') { return 'skipped' }
    if ($script:GroupTimedOut) { return 'timeout' }
    foreach ($code in $script:GroupCodes) {
        $unsigned = [uint32]($code -band 0xFFFFFFFFL)
        if ($unsigned -ge [uint32]3221225472 -or $unsigned -eq [uint32]2147483651) { return 'crashed' }
    }
    return 'failed'
}

# The run that started this group worker asks it to stop by creating this file: nothing new starts, the program running is ended,
# the group's folder is emptied and the worker leaves through its own cleanup.
$script:CancelMarker = 'SOS-GROUP-CANCELLED'
# Taken out of the environment: a runner started by this group must not adopt this worker's folder or its stop.
$script:WorkerCancelFile = if ($GroupWorker) { "$env:SOS_CANCEL_FILE" } else { '' }
$script:WorkerGroupTemp = if ($GroupWorker) { "$env:SOS_GROUP_TEMP" } else { '' }
Remove-Item Env:\SOS_CANCEL_FILE, Env:\SOS_GROUP_TEMP -ErrorAction SilentlyContinue
function Test-GroupCancelled { return [bool]($script:WorkerCancelFile -and (Test-Path -LiteralPath $script:WorkerCancelFile)) }

# The lines a result is judged by: 20,000, and beyond them the ones that decide something. The log of the group holds every line.
$script:KeptLineCount = 20000
$script:KeptCharacters = 8MB
$script:TellingLines = '\[(fail|skip|n/a|data)\s*\]|FAIL|(CLEANUP|SKIPPED|HOOK|FEX|PATCHED|-PHASES)\||EVIDENCE|CUSA\d|\bchecks\b'
$script:GroupLog = ''
function New-KeptLines { return (New-Object SosKeptLines $script:KeptLineCount, $script:KeptCharacters, $script:TellingLines) }

# Takes the lines a program printed: "@@sos-progress" lines of instrumented suites feed the check count, the others are kept, and
# all of them go to the log of the group, through the run that started this worker or directly.
function Add-NativeLines([string[]]$Batch, $Kept) {
    foreach ($line in @($Batch -clike '@@sos-progress *')) {
        $child = ConvertFrom-ChildProgress $line
        if ($child) { $null = Set-ProgressChecks $script:Progress $script:Clock.Elapsed.TotalSeconds $child.Checks $child.Expected $child.Estimate }
    }
    $lines = [string[]]@($Batch -cnotmatch '^@@sos-progress checks=\d+( total=\d+)?( estimate=[01])?\s*$')
    if (-not $lines.Count) { return }
    $Kept.AddRange($lines)
    if ($GroupWorker) { Write-Host ((Format-PartialLine '') + ($lines -join ("`n" + (Format-PartialLine '')))) }
    elseif ($script:GroupLog) { Write-SuiteLog $script:GroupLog $lines }
    $before = $script:GroupChecks
    foreach ($line in @($lines -match '\bchecks\b|^\s*(ok|\[ok\s*\])(\s|$)')) { $script:GroupChecks += Get-LineCheckCount $line }
    if ($script:GroupChecks -gt $before) { $null = Set-ProgressChecks $script:Progress $script:Clock.Elapsed.TotalSeconds $script:GroupChecks }
}

# Runs a program with stdout and stderr merged into Lines, read by threads of their own while the progress is refreshed.
function Invoke-Native([string]$File, [string[]]$Arguments = @(), [string]$WorkingDirectory = $root) {
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $File
    $info.Arguments = ConvertTo-ArgumentString $Arguments
    $info.StandardOutputEncoding = [Text.Encoding]::UTF8
    $info.StandardErrorEncoding = [Text.Encoding]::UTF8
    $info.WorkingDirectory = $WorkingDirectory
    $info.EnvironmentVariables['SOS_TEST_PROGRESS'] = '1'
    $owner = Set-ChildEnvironment $info $File
    try { $child = Start-ChildProcess $info -Lines -KeepDescendants }
    catch { return [pscustomobject]@{ Lines = @("could not start ${File}: $($_.Exception.GetBaseException().Message)"); Code = -1 } }
    $process = $child.Process
    $process | Add-Member -NotePropertyName SosOwner -NotePropertyValue $owner
    $kept = New-KeptLines
    $started = $script:Clock.Elapsed.TotalSeconds
    $timedOut = $false
    $cancelled = $false
    try {
        while (-not $child.Finished($SosDrainMilliseconds)) {
            if ($child.LinesWaiting) { Add-NativeLines $child.TakeLines() $kept } else { $child.WaitActivity(200) }
            $null = Update-Progress $script:Progress $script:Clock.Elapsed.TotalSeconds
            if ($timedOut -or $cancelled) { continue }
            if ($script:Clock.Elapsed.TotalSeconds - $started -gt $TimeoutSeconds) { $timedOut = $true } elseif (Test-GroupCancelled) { $cancelled = $true } else { continue }
            Stop-NativeTree $process
            if (-not $process.HasExited) { throw "$File (PID $($process.Id)) could not be ended" }
        }
        if ($cancelled) {
            if ($script:SosIsolatedTempCurrent) { Remove-SosTestDirectory $script:SosIsolatedTempCurrent -AllowSubdirectories -ClearReadOnly }
            throw $script:CancelMarker
        }
        $code = if ($timedOut) { 124 } else { $child.ExitCode }
        $notes = @(if ($timedOut) { "TIMEOUT: stopped after $TimeoutSeconds s"; $script:GroupTimedOut = $true })
        $notes += @(Get-HeldPipeText $child | Where-Object { $_ } | ForEach-Object { "NOTE: $_" })
        $left = @(Stop-LeftProcesses $child)
        if ($left.Count) { $notes += "NOTE: ended what the program left running: $($left -join ', ')" }
        if ($notes.Count) { Add-NativeLines $notes $kept }
        $lines = $kept.ToArray()
        $script:GroupLines.AddRange([string[]]$lines)
        if ($code -ne 0) { $script:GroupCodes.Add($code) }
        return [pscustomobject]@{ Lines = $lines; Code = $code }
    } finally {
        if (-not $process.HasExited) { Stop-NativeTree $process }
        $child.Dispose()
    }
}

function Get-SupportedBuilds {
    if ($null -eq $script:SupportedBuilds) {
        $python = Get-Python
        $script:SupportedBuilds = @()
        if ($python) {
            $listing = Invoke-Native $python.Exe (@($python.Args) + @('-I', '-B', (Join-Path $root 'scripts\build_parity_check.py'), '--builds'))
            if ($listing.Code -eq 0) { $script:SupportedBuilds = @($listing.Lines | Where-Object { $_ -match '^CUSA\d+-\d+\.\d+$' }) }
        }
    }
    return $script:SupportedBuilds
}

# A build-specific group counts only when it reported every supported build and skipped none of them.
function Test-BuildCoverage($Lines) {
    $builds = @(Get-SupportedBuilds)
    if ($builds.Count -eq 0) { return 'the supported builds could not be listed (scripts\build_parity_check.py --builds needs Python)' }
    $text = $Lines -join "`n"
    foreach ($build in $builds) {
        $title, $version = $build -split '-', 2
        if ($text -notmatch ('{0}[- ]{1}' -f [regex]::Escape($title), [regex]::Escape($version))) { return "the output never names ${title} ${version}: a supported build was not validated" }
    }
    foreach ($line in $Lines) {
        if ($line -match '^\s*\[skip\]' -and $line -match 'CUSA\d+') { return "a part was skipped for a supported build: $($line.Trim())" }
    }
    return $null
}

# The EVIDENCE lines of a group (what local game data it read, per build) and its DATA UNAVAILABLE notes, kept for the final summary.
function Add-GroupEvidence($Lines, [string]$Scope, [bool]$Passed) {
    $name = if ($script:CurrentStep) { $script:CurrentStep.Name } else { 'group' }
    foreach ($line in $Lines) {
        $record = ConvertFrom-EvidenceLine $line
        if ($record) {
            $script:EvidenceRecords.Add([pscustomobject]@{ Group = $name; Scope = $Scope; Passed = $Passed; Cleanup = [bool]$script:GroupCleanup; Kind = $record.Kind; Build = $record.Build; State = $record.State; Detail = $record.Detail })
        } elseif ($line -match '^\s*\[data\]') {
            $script:DataUnavailable.Add(('{0}: {1}' -f $name, ($line.Trim() -replace '^\[data\]\s*', '')))
        }
    }
}

# The outcome of a finished group: exit code, failure lines under exit code 0, and the build coverage of build groups.
function Get-GroupResult($Run, [string]$Scope, [string]$Label) {
    $lines = @($Run.Lines)
    foreach ($line in $lines) {
        if ($line -match '^\s*\[(skip|n/a)\]') { $script:Skipped.Add(('{0}: {1}' -f $Label, $line.Trim())) }
    }
    $problem = $null
    $cleanup = @($lines | Where-Object { $_ -match '^CLEANUP\|FAILED\|' } | Select-Object -First 1)
    $reported = @($lines | Where-Object { $_ -match '^\s*(\[fail\s*\]|FAIL|FAILED)(\s|:|$)' }).Count
    if ($Run.Code -ne 0) { $problem = "$Label exited with $($Run.Code)" }
    elseif ($reported) { $problem = "$Label exited with 0 but reported a failure" }
    elseif ($Scope -eq 'build') { $problem = Test-BuildCoverage $lines }
    $cleanupOnly = $Run.Code -ne 0 -and $cleanup.Count -and -not $reported -and -not ($Scope -eq 'build' -and (Test-BuildCoverage $lines))
    if ($cleanupOnly) {
        $parts = $cleanup[0].Split('|', 4)
        $script:GroupCleanup = "cleanup failed: $($parts[2]): $($parts[3])"
        $problem = $script:GroupCleanup
    }
    Add-GroupEvidence $lines $Scope (-not $problem -or [bool]$script:GroupCleanup)
    if ($problem) {
        $lines | ForEach-Object { Write-Host "    $_" }
        return Result 'FAIL' $problem
    }
    if ($Detail) { $lines | ForEach-Object { Write-Host "    $_" -ForegroundColor DarkGray } }
    else { $lines | Where-Object { $_.Trim() } | Select-Object -Last 1 | ForEach-Object { Write-Host "    $_" -ForegroundColor DarkGray } }
    foreach ($line in $lines) { if ($line -match '^\s*SKIPPED\|(.+)$') { return Result 'SKIPPED' $Matches[1].Trim() } }
    return Result 'PASS'
}

function Invoke-Helper([string]$Script, [string]$Scope, [string[]]$Arguments = @()) {
    $run = Invoke-Native $shell (@('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot $Script)) + $Arguments)
    Get-GroupResult $run $Scope $Script
}

# Several scripts as one group: it fails when one fails and is SKIPPED when one could not run.
function Invoke-Helpers([string[]]$Scripts, [string]$Scope) {
    $runs = @(foreach ($script in $Scripts) { Invoke-Native $shell @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot $script)) })
    $code = @(@($runs | ForEach-Object { $_.Code }) + 0 | Where-Object { $_ -ne 0 } | Select-Object -First 1)
    Get-GroupResult ([pscustomobject]@{ Lines = @($runs | ForEach-Object { $_.Lines }); Code = $(if ($code.Count) { $code[0] } else { 0 }) }) $Scope ($Scripts -join ', ')
}

function Invoke-PythonCheck([string[]]$Arguments, [string]$Scope) {
    $python = Get-Python
    if (-not $python) { return Result 'FAIL' 'Python 3 was not found (tools\setup.ps1)' }
    $run = Invoke-Native $python.Exe (@($python.Args) + @('-I', '-B') + $Arguments)
    Get-GroupResult $run $Scope $Arguments[0]
}

function Invoke-CoverageCheck {
    $python = Get-Python
    if (-not $python) { return Result 'FAIL' 'Python 3 was not found (tools\setup.ps1)' }
    $runs = @(foreach ($mode in '--check', '--self-test') { Invoke-Native $python.Exe (@($python.Args) + @('-I', '-B', (Join-Path $root 'scripts\feature_coverage.py'), $mode)) })
    $code = @(@($runs | ForEach-Object { $_.Code }) + 0 | Where-Object { $_ -ne 0 } | Select-Object -First 1)
    Get-GroupResult ([pscustomobject]@{ Lines = @($runs | ForEach-Object { $_.Lines }); Code = $(if ($code.Count) { $code[0] } else { 0 }) }) 'host' 'feature_coverage.py'
}

# One lifecycle area of the host (shutdown, display or cursor): an optional helper program, the source gate and the gate's
# self-test on mutated copies, reported as one group.
function Invoke-LifecycleArea([string]$Area, [string]$Helper = '') {
    $python = Get-Python
    if (-not $python) { return Result 'FAIL' 'Python 3 was not found (tools\setup.ps1)' }
    $gate = Join-Path $root 'scripts\window_lifecycle_check.py'
    $runs = New-Object System.Collections.Generic.List[object]
    if ($Helper) { $runs.Add((Invoke-Native $shell @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot $Helper)))) }
    $runs.Add((Invoke-Native $python.Exe (@($python.Args) + @('-I', $gate, '--area', $Area))))
    $runs.Add((Invoke-Native $python.Exe (@($python.Args) + @('-I', $gate, '--area', $Area, '--self-test'))))
    $code = 0
    foreach ($run in $runs) { if ($run.Code -ne 0) { $code = $run.Code } }
    $merged = [pscustomobject]@{ Lines = @($runs | ForEach-Object { $_.Lines }); Code = $code }
    Get-GroupResult $merged 'host' "window_lifecycle_check.py --area $Area"
}

function Invoke-GitWhitespace {
    $problems = New-Object System.Collections.Generic.List[string]
    foreach ($arguments in @('diff', '--check'), @('diff', '--cached', '--check')) {
        $run = Invoke-Native 'git' (@('-C', $root) + $arguments)
        if ($run.Code -ne 0) { $problems.Add("git $($arguments -join ' ') reported problems:"); $run.Lines | ForEach-Object { $problems.Add("  $_") } }
    }
    $untracked = Invoke-Native 'git' @('-C', $root, 'ls-files', '--others', '--exclude-standard')
    $textual = '.c', '.h', '.cpp', '.inc', '.py', '.ps1', '.sh', '.js', '.md', '.txt', '.json', '.cmake', '.toml', '.yml'
    $new = 0
    foreach ($relative in @($untracked.Lines | Where-Object { $_ })) {
        if ($textual -notcontains [IO.Path]::GetExtension($relative).ToLowerInvariant()) { continue }
        $path = Join-Path $root $relative
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { continue }
        $new++
        $number = 0
        foreach ($line in [IO.File]::ReadAllLines($path)) {
            $number++
            if ($line -match '[ \t]$') { $problems.Add("${relative}:${number}: trailing whitespace (new file)") }
            elseif ($line -match '^(<<<<<<<|>>>>>>>) ') { $problems.Add("${relative}:${number}: conflict marker (new file)") }
        }
    }
    # A submodule entry without .gitmodules breaks a fresh clone: fetched sources belong in .gitignore.
    $index = Invoke-Native 'git' @('-C', $root, 'ls-files', '--stage')
    foreach ($line in @($index.Lines | Where-Object { $_ -match '^160000 ' })) {
        $path = ($line -split "`t", 2)[1]
        $declared = Invoke-Native 'git' @('-C', $root, 'config', '--file', (Join-Path $root '.gitmodules'), '--get-regexp', '\.path$')
        if (@($declared.Lines | Where-Object { ($_ -split ' ', 2)[1] -eq $path }).Count -eq 0) {
            $problems.Add("$path is tracked as a submodule without .gitmodules: git rm --cached $path")
        }
    }
    foreach ($path in @(Get-UnignoredDependencies $root)) { $problems.Add("$path is fetched by a deps manifest but not listed in .gitignore") }
    if ($problems.Count) {
        $problems | Select-Object -First 40 | ForEach-Object { Write-Host "    $_" }
        return Result 'FAIL' 'whitespace errors, conflict markers or undeclared submodules'
    }
    Write-Host "    clean, plus $new new text files" -ForegroundColor DarkGray
    return Result 'PASS'
}

$parity = Join-Path $root 'scripts\build_parity_check.py'

$steps = @(
    @{ Name = 'temp-dirs'; Scope = 'host'; Title = 'Test temporary directories: canonical base and owned directory captured before TMP/TEMP are redirected, cleanup after they are restored or changed, refusal of empty, relative, dot, repository, .git, .claude, foreign and reparse-point paths, ownership kept when the helpers are loaded again and across nested, child, parallel and stopped processes, and residue reported instead of deleted'; Block = { Invoke-Helper 'test_temp_dirs.ps1' 'host' } },
    @{ Name = 'recomplauncher-prepare'; Scope = 'host'; Title = 'RecompLauncher headless setup, data paths, cancellation and recovery'; Block = { Invoke-Helper 'test_install.ps1' 'host' @('-RecompLauncher') } },
    @{ Name = 'recomplauncher-updater'; Scope = 'host'; Title = 'RecompLauncher ZIP staging, protected paths and rollback'; Block = { Invoke-Helper 'test_updater.ps1' 'host' @('-RecompLauncher') } },
    @{ Name = 'recomplauncher-manifest'; Scope = 'host'; Title = 'RecompLauncher schema, settings and release packaging contract'; Block = { Invoke-PythonCheck @((Join-Path $root 'tests\recomplauncher_manifest_tests.py')) 'host' } },
    @{ Name = 'build-parity'; Scope = 'build'; Title = 'Build parity: every build-specific table (identity, Skip Intro sites, Xbox prompt sites and hook, dialog glyph sites, resolution sites) covers CUSA57767 1.00 and 1.01 and nothing else, the builds agree where they must, any local eboot or boot image is the supported build it is for, the builds register, agree on image size and fingerprint and share their base layer, and the AvPlayer caller (InitEx, 6 video buffers, auto start off, file callbacks, SetAvSyncMode None) is equivalent in both, and no two installers write the same byte or code another one verifies'; Block = { Invoke-PythonCheck @($parity) 'build' } },
    @{ Name = 'build-contract'; Scope = 'build'; Title = 'Build contract of CUSA57767 1.00 and 1.01 from the source tables alone (registration, fingerprints, every feature in every build, patched and verified ranges inside the image and shared by no two features, unknown builds refused) and mutated tables that must fail'; Block = { Invoke-Helper 'test_build_contract.ps1' 'build' } },
    @{ Name = 'build-evidence'; Scope = 'host'; Title = 'Local build evidence: boot image lookup (build\image, then build\research\image), game folders and extracted layers, and the gates and the run summary with only 1.00, only 1.01, both, a research image alone, no prepared folder and no data at all (temporary synthetic folders, no game data)'; Block = { Invoke-Helper 'test_build_evidence.ps1' 'host' } },
    @{ Name = 'feature-coverage'; Scope = 'host'; Title = 'Feature coverage contract (tests\feature_coverage.json, scripts\feature_coverage.py): every loader installer, setting, launcher page, cheat, native hook, test group, Linux suite, FEXCore program and source file belongs to a feature, every named test and its evidence exist, and the self-test proves that a new entry without coverage, a removed test, stale evidence and each failing, skipped, blocked or missing result is told apart from a pass'; Block = { Invoke-CoverageCheck } },
    @{ Name = 'build-parity-selftest'; Scope = 'host'; Title = 'Build parity gate self-test: it fails for a build missing from a table, an unknown build, a changed patch byte, fingerprint or layout, a test that names one build, an installer moved onto or into the site of another, and each AvPlayer setup change (mutated copies of the data, nothing written)'; Block = { Invoke-PythonCheck @($parity, '--self-test') 'host' } },
    @{ Name = 'supported-builds'; Scope = 'host'; Title = 'Supported builds: CUSA57767 1.00 alone and the optional 1.01 update are discovered, selected, installed and removed independently, with the expected package layers and shared files'; Block = { Invoke-Helper 'test_supported_builds.ps1' 'host' } },
    @{ Name = 'graphics-imports'; Scope = 'build'; Title = 'Graphics imports (GnmDriver, VideoOut, Razor) of the eboot and every loaded module in CUSA57767 1.00 and 1.01: each has a named host function, no stub that returns success or aborts has a guest caller, and class and caller presence match scripts\graphics_imports.json'; Block = { Invoke-PythonCheck @((Join-Path $root 'scripts\graphics_import_check.py')) 'build' } },
    @{ Name = 'graphics-imports-selftest'; Scope = 'host'; Title = 'Graphics import gate self-test: it fails for an import missing from the inventory or from one build, an import with no host function, a class change, an unnamed import, a new guest caller, a called stub, and a build or inventory entry that is not supported'; Block = { Invoke-PythonCheck @((Join-Path $root 'scripts\graphics_import_check.py'), '--self-test') 'host' } },
    @{ Name = 'gpu-production-link'; Scope = 'host'; Title = 'Production GPU link: the CURRENT sources of the real target dcpgpu (CMake source registration incl. device_lost.cpp, compile and link integration) built incrementally once, and every object linked with the loader runtime by dcpgpu_link_smoke (undefined and duplicate symbols); later GPU groups reuse it'; Block = { $result = Invoke-Helper 'test_gpu_production.ps1' 'host'; if ($result.State -eq 'PASS') { $env:SOS_GPU_PRODUCTION_CURRENT = '1' }; $result } },
    @{ Name = 'build-graph'; Scope = 'host'; Title = 'Production build graph: touching a GPU source or header recompiles exactly its consumers, rebuilds libdcpgpu.a and relinks sons_of_sparta.exe, and an unchanged build does no work (content untouched, timestamps restored)'; Block = { Invoke-Helper 'test_build_graph.ps1' 'host' } },
    @{ Name = 'linkage'; Scope = 'host'; Title = 'C/C++ linkage of the production executable: every source of sons_of_sparta and its libraries compiled with the production flags and linked (Windows clang64 and Linux GCC under WSL), no reference lost to a missing extern "C" (sos_skip_dialogue_uses), and the check rejects an unguarded header'; Block = { Invoke-Helper 'test_linkage.ps1' 'host' } },
    @{ Name = 'build-run-rebuild'; Scope = 'host'; Title = 'build.ps1 incremental safety: -Run reuses the current dcpgpu artifacts, an unchanged runtime identity rewrites nothing, a changed compiler, configuration, FFmpeg pin or video-core dependency pin or patch resets only the GPU artifacts, a changed dependency pin is noticed with the checkout present, the build mutex is released on failure and a failed build never launches the game'; Block = { Invoke-Helper 'test_build_run_rebuild.ps1' 'host' } },
    @{ Name = 'build-install'; Scope = 'host'; Title = 'Build/install split: build.ps1 only builds and refreshes installed boot images, the launcher owns package extraction and prepared views, and incomplete, stale and malformed installations are rejected'; Block = { Invoke-Helper 'test_build_install.ps1' 'host' } },
    @{ Name = 'install'; Scope = 'host'; Title = 'Game installer with synthetic packages: original 1.00, separate 1.01 update, Issue #8 consolidated 1.01 as PKG or folder, executable and module fingerprints, root-relative diagnostics, verified reinstall and rollback, SOS-6Y8NVY long paths, the production manifest, cancellation, filesystem errors, mutations and Linux under WSL. Every run uses isolated temporary directories.'; Block = { Invoke-Helper 'test_install.ps1' 'host' } },
    @{ Name = 'cpu-tick'; Scope = 'host'; Title = 'Host tick counter of the video core (scripts\cpu_tick_check.py): one counter in dcp_cpu.h on x86-64 and ARM64, its frequency calibrated by the runtime or read from CNTFRQ_EL0 with no fixed rate, included where used, calibrated outside the fault handler; each check also fails on a mutated copy'; Block = { Invoke-PythonCheck @((Join-Path $root 'scripts\cpu_tick_check.py')) 'host' } },
    @{ Name = 'localization'; Scope = 'host'; Title = 'Localization coverage (tools\localization_audit.py, files read only): every English text the launcher, the overlays and the Android screens draw has a Portuguese (Brazil) row or is listed as never translated (proper names, identifiers), Android screens set text only through AndroidText.t, rows keep their placeholders, no row is left in English, holds Portuguese as English, disagrees with a duplicate or is unused'; Block = { Invoke-PythonCheck @((Join-Path $root 'tools\localization_audit.py')) 'host' } },
    @{ Name = 'localization-selftest'; Scope = 'host'; Title = 'Localization audit self-test: each problem kind is found in a copy mutated in memory (hard-coded Android text, removed, placeholder-less, untranslated, Portuguese, unused and disagreeing rows, overlay text drawn without Tr), and log-only, diagnostic, identifier and format text adds no problem'; Block = { Invoke-PythonCheck @((Join-Path $root 'tools\localization_audit.py'), '--self-test') 'host' } },
    @{ Name = 'graphics-state-source'; Scope = 'host'; Title = 'Fragment input path in the video core: stage info cleared before it is filled, inputs filled for exactly NUM_INTERP entries from SPI_PS_INPUT_CNTL and by nothing else, equal table sizes, every consumer bounded by the count'; Block = { Invoke-PythonCheck @((Join-Path $root 'scripts\graphics_state_check.py')) 'host' } },
    @{ Name = 'graphics-state-selftest'; Scope = 'host'; Title = 'Fragment input gate self-test: each invariant fails on a mutated copy of the sources (no clearing, loop bound, dropped flat bit, wrong field, second writer, table size, layout, stale equality, unbounded consumer)'; Block = { Invoke-PythonCheck @((Join-Path $root 'scripts\graphics_state_check.py'), '--self-test') 'host' } },
    @{ Name = 'graphics-state'; Scope = 'build'; Title = 'Pixel input state on the production runtime info (A -> B -> A, poisoned storage, stale entries, mutated fixtures) and the shaders embedded in the CUSA57767 1.00 and 1.01 eboots decoded by the production GCN decoder'; Block = { Invoke-Helper 'test_graphics_state.ps1' 'build' } },
    @{ Name = 'renderer-paths'; Scope = 'host'; Title = 'Graphics and Display option paths behind the production renderer state: texture filtering, SMAA, FSR 1, RCAS, VSync, presentation and frame pacing helpers'; Block = { Invoke-Helper 'test_renderer_paths.ps1' 'host' } },
    @{ Name = 'sampler-filter'; Scope = 'host'; Title = 'Texture filtering on real AmdGpu sampler descriptors: only the intended samplers change, the device limit is respected and the cache key follows the setting'; Block = { Invoke-Helper 'test_sampler_filter.ps1' 'host' } },
    @{ Name = 'pad-input'; Scope = 'build'; Title = 'Pad delivery: buttons, Back as Touchpad (not on DualShock 4/DualSense), Map action in the game code, sticks, press/hold/release, 30-240 Hz, one remote virtual player-2 pad released with the connection, the online session''s player 1 delivered while an overlay holds the physical pad, the host''s accepted guest menu press added to its own pad (also under its own overlay), counted per game read and never sent back as its input, the Skip Dialogue keyboard key and controller button kept apart from A/Cross and the menu keys, focus, overlay and release gates, baseline commit'; Block = { Invoke-Helper 'test_pad_input.ps1' 'build' } },
    @{ Name = 'move'; Scope = 'host'; Title = 'PlayStation Move state and handles: no controller exposed, synthetic distinct handles and shadPS4-compatible errors'; Block = { Invoke-Helper 'test_move.ps1' 'host' } },
    @{ Name = 'np-toolkit'; Scope = 'host'; Title = 'NpToolkit2 runtime exports against UnityNpToolkit2.prx imports and the generated binding table, and the trophy request layout and function types of both builds'; Block = { Invoke-Helper 'test_np_toolkit2.ps1' 'host' } },
    @{ Name = 'controller-database'; Scope = 'host'; Title = 'User gamepad database (user/gamecontrollerdb.txt) and unmapped joystick diagnostics: path resolution, load-once before classification, missing/empty/malformed/unreadable handling, hotplug, SDL_GAMECONTROLLERCONFIG priority, built-in preservation, name/GUID/VID:PID diagnostics, log-once lifetime, and mutated copies that must fail'; Block = { Invoke-Helper 'test_controller_database.ps1' 'host' } },
    @{ Name = 'title-patches'; Scope = 'build'; Title = 'Title input path and patch combinations on the real game code'; Block = { Invoke-Helper 'test_title_patches.ps1' 'build' } },
    @{ Name = 'hermes-unlock'; Scope = 'build'; Title = 'Hermes Mode early unlock (CUSA57767 1.00 and 1.01): Gameplay setting On/Off and default Off, the six-byte branch patch on both real boot images, off leaving the game bytes untouched, unknown-build and changed-image safety, save-mode identity and the cheat-code flag path'; Block = { Invoke-Helper 'test_hermes_unlock.ps1' 'build' } },
    @{ Name = 'pit-unlock'; Scope = 'build'; Title = 'The Pit early unlock (CUSA57767 1.00 and 1.01): Gameplay setting and default Off, the two-byte branch patch on both real boot images, Hermes and Exit Game independence, unknown-build, changed-image and missing-content refusal, the static proof from the game code and scenes, and mutated copies that must fail'; Block = { Invoke-Helper 'test_pit_unlock.ps1' 'build' } },
    @{ Name = 'online'; Scope = 'host'; Title = 'Online launcher view, identity, remote users and the Remote Play session: input protocol (malformed, stale, duplicate, foreign-session and wrong-seat datagrams refused), the guest''s whole pad as the host''s native player 2 in menus and play, buttons released when the guest falls silent, relay-only paths refused, invitations, departures, leaderboard runs and the peer key on the wire (match.endpoint and match.peer)'; Block = { Invoke-Helper 'test_online.ps1' 'host' } },
    @{ Name = 'stream'; Scope = 'host'; Title = 'Host game stream: video and audio protocol, fragmenting, Reed-Solomon parity and reassembly, random packet loss and key frame recovery, bounded queues, the adaptive playout delay (jitter covered at once, falling back after it, never accumulating) and A/V sync, audio mixing, congestion control and pacing; the sealed host-guest channel (X25519 keys the Worker delivers only to the other seat, HKDF and AES-256-GCM against their RFC vectors, authenticated hellos, forged or substituted keys refused, replay window, tampering, size limits, other rooms, players, builds and older sessions refused); the AppImage keeps VA-API optional (stand-in libraries, AppRun and packager gates); then H.264 backend selection (NVENC, AMF, Media Foundation, VA-API, x264), session proof, encoding and decoding of synthetic 1080p60 frames on the pinned FFmpeg with measured latency, in-place rate changes, loss recovery, resolution changes and hardware decoding'; Block = { Invoke-Helper 'test_stream.ps1' 'host' } },
    @{ Name = 'online-overlay'; Scope = 'host'; Title = 'Real SDL event and Dear ImGui frame paths for the F10 notice, configured hotkey, temporary notices, the Invite Friend hint placement over letterboxed pictures, the friend picker and incoming invitation as selectable rows (keyboard, Xbox, PlayStation and mouse), invitations presented and answered once, the guest''s joining status, the guest''s ONLINE SESSION menu (F9 and the guide button, never opened by itself over the host''s menus, Continue Playing, Disconnect with confirmation, player 2 released while it is open, the guest''s own game back afterwards), the unsaved-progress warning and the return-to-title dialog and the host departure notice'; Block = { Invoke-Helper 'test_online_overlay.ps1' 'host' } },
    @{ Name = 'pit-online-native'; Scope = 'build'; Title = 'Native Select Challengers and Pit run lifecycle detours on CUSA57767 1.00 and 1.01 (ten hooks: fingerprints, ABI, stack, patch overlap, rollback), Two Challengers enforcement while the remote controller registers, and the host and guest session paths of the Remote Play runtime: the sealed channel per room, players and the Worker-delivered peer key (no key, no stream), the remote player 2 registered once and released on leave, loss and session end, and the guest''s neutral local pad; leaving the local game for its title before an invitation is taken (save and load waits, failure and cancel with no seat or stream, leftover Pit fade, paced local frames)'; Block = { Invoke-Helper 'test_pit_online.ps1' 'build' } },
    @{ Name = 'leaderboards'; Scope = 'build'; Title = 'Leaderboards: save integrity store (atomic, locked, scoped marks never cleared, unknown never clean) and save lineage ledger (renamed, copied, restored, imported and edited saves, preexisting adoption, ambiguity, unreadable ledger, Unicode paths), Pit run telemetry and eligibility (cheat on, used or turned off, timing, cash-out, solo, local and online co-op, guest watching), native player deaths and revives on both builds (slot attribution, per-frame dedupe, solo Deimos, online guest share, partial interrupted runs, unknown older runs), the persistent delivery queue (interrupted runs, consent narrowing, account change, bounds, backoff), local history, the launcher model, the ten Pit statistics detours on the real CUSA57767 1.00 and 1.01 method bytes, and the Worker''s Pit, duo (guest reconnection and replacement, teardown, delayed delivery), trophy and participation rules'; Block = { Invoke-Helper 'test_leaderboards.ps1' 'build' } },
    @{ Name = 'online-instance'; Scope = 'host'; Title = 'Online test instances for both builds: actual child argv and environment, production endpoint, separate Connection Test results, light-profile restoration, profile locks and concurrent UDP isolation'; Block = { Invoke-Helper '..\tests\online_instance_tests.ps1' 'host' } },
    @{ Name = 'reveal-full-map'; Scope = 'build'; Title = 'Reveal Full Map (CUSA57767 1.00 and 1.01): terrain and travel marker hook fingerprints, coexistence, all-or-none installation, and the visual marker lifecycle'; Block = { Invoke-Helper 'test_reveal_full_map.ps1' 'build' } },
    @{ Name = 'skip-dialogue'; Scope = 'build'; Title = 'Skip Dialogue and Cutscene Fast Forward: guest click tail jump, native mixer branch, IntroCinematic clip replay after Close, the real Port3 s040 timeline of SOS-SYM9S8 frame by frame (launch and walk time, every gameplay event once and in order), both PS4 hook profiles, and its own keyboard key and controller button (never the confirm/jump A/Cross, one request per press, blocked by menus, focus and the release gate), and the online guest''s automatic advance of the line the host left (only that conversation and entry, with the setting off or the window unfocused, counted apart from skips_used, cleared by a menu)'; Block = { Invoke-Helper 'test_skip_dialogue.ps1' 'build' } },
    @{ Name = 'native-hooks'; Scope = 'build'; Title = 'Native hooks executed (tools\test_native_hooks.ps1): the detour engine (plain, return, tail and branch stubs, shared blocks, address reuse, toggling while threads run the code) and every hook the loader installs on the real code of CUSA57767 1.00 and 1.01, found by comparing the images: registers, flags, ymm, stack, red zone and memory equal to the original run, the handler called once with the game''s registers, no shared byte, cheats Off restoring the code, plus mutated sources'; Block = { Invoke-Helper 'test_native_hooks.ps1' 'build' } },
    @{ Name = 'cheats'; Scope = 'build'; Title = 'Cheats (CUSA57767 1.00 and 1.01): every cheat Off by default, saved launcher values with F10 session overrides that are never saved and are cleared by a new session, Online Play locking every toggle and multiplier, dropping pending one-shot actions and removing native hooks, God Mode, Infinite Spartan Spirit, Infinite Magic, Damage Multiplier, Movement Speed, Jump Height and Pass Through Gates executed through the real stubs on synthetic code holding the game''s own site instructions (player only, inline event and child mana tick, restoration, rollback, enemies, NaN, infinity, restore of the shared damage config), registers, flags and the red zone kept, Add 1000 Blood Orbs and Add 10 Upgrade Materials on the game thread only, each site verified, refused when changed, moved or from the other build, and every site in and out byte for byte on both real boot images, the Cheats menu (F10 by default, rebindable in Controls > Port hotkeys) below a shown frame counter and labelled with the saved key, its D-pad, left stick, A/Cross and B/Circle navigation with controlled repeat and the release gate (unplugged controller included), the launcher page and saved setting contracts, hook run and effect counters (a removed hook no longer runs), static contracts that a guest code change clears the block caches of every FEX thread and that the CPU self-test checks a code change and a cheat detour on another thread (run on the device), and mutated copies that must fail; the same test program runs in the Linux suite of tools/build.sh'; Block = { Invoke-Helper 'test_cheats.ps1' 'build' } },
    @{ Name = 'exit-game'; Scope = 'build'; Title = 'Title menu Exit Game (CUSA57767 1.00 and 1.01 hooks, static scene/layout/navigation, all 23 text languages, host close once, unknown-build and partial-patch safety, and mutations)'; Block = { Invoke-Helper 'test_exit_game.ps1' 'build' } },
    @{ Name = 'ultrawide'; Scope = 'build'; Title = 'True Ultrawide (CUSA57767 1.00 and 1.01): render target shapes (16:9 unchanged, 21:9 and 32:9 wider, vertical resolution kept where the game accepts it), the game''s seven Screen.SetResolution(1920, 1080) requests rewritten on both boot images, Hor+ orthographic view, presenter fit without stretch, the boot splash video kept at 16:9, no room-bound mask or centred 16:9 fallback, unknown-build and partial-patch refusal, the static gate on the game code and scenes with its self-test, the render resolution suite, and mutated copies that must fail'; Block = { Invoke-Helper 'test_ultrawide.ps1' 'build' } },
    @{ Name = 'controller-prompts'; Scope = 'build'; Title = 'Controller prompts (Automatic hook, PlayStation, Xbox patch)'; Block = { Invoke-Helper 'test_controller_prompts.ps1' 'build' } },
    @{ Name = 'settings-dialog'; Scope = 'build'; Title = 'Settings dialog and campfire menu glyphs (Xbox A/B, restoration, hooks on the real code, mutations)'; Block = { Invoke-Helper 'test_prompt_dialog.ps1' 'build' } },
    @{ Name = 'image-glyphs'; Scope = 'build'; Title = 'Menu glyphs including Map and Region Report L1/R1, pause/vendor/Pit L2/R2, all controller styles, scene assets, and coexistence with Reveal Full Map and other hooks on CUSA57767 1.00 and 1.01'; Block = { Invoke-Helper 'test_image_glyphs.ps1' 'build' } },
    @{ Name = 'controller-icons'; Scope = 'host'; Title = 'Controller icons (Xbox left-stick glyphs and interaction icons in resources.assets and the Addressables icon bundle, prepared copies, cache, mutations; the base game''s files serve both builds)'; Block = { Invoke-Helper 'test_controller_icons.ps1' 'host' } },
    @{ Name = 'guest-file-paths'; Scope = 'host'; Title = 'Guest file paths, prepared icon aliases and isolated writable mounts over one read-only app0'; Block = { Invoke-Helper 'test_file_paths.ps1' 'host' } },
    @{ Name = 'skip-intro'; Scope = 'build'; Title = 'Skip Intro (patch flow, title stub, player), the AvPlayer API tests and the decoded NV12 frame copy (rows at the guest pitch for any decoder row size, padded height, mutated copies)'; Block = { Invoke-Helper 'test_skip_intro.ps1' 'build' } },
    @{ Name = 'startup-overlay'; Scope = 'host'; Title = 'Loading indicator: shown with Skip Intro on or off, never over an intro video or during gameplay, moving without new frames, translated, placed and scaled at every resolution and rotation (the production overlay rasterized on the CPU), mutations'; Block = { Invoke-Helper 'test_startup_overlay.ps1' 'host' } },
    @{ Name = 'startup-overlay-present'; Scope = 'host'; Title = 'Loading indicator on a Vulkan device of this computer (tools\test_startup_overlay.ps1 -Present): the production overlay, video watch, compatibility layer and, where the driver has a headless surface, the production swapchain, pixels read back, both Skip Intro modes, pre-rotation, long load, sizes, language, menu and gameplay, with mutations'; Block = { Invoke-Helper 'test_startup_overlay.ps1' 'host' @('-Present') } },
    @{ Name = 'android-startup-overlay-present'; Scope = 'host'; Title = 'Loading indicator presented on a connected device (tools\test_startup_overlay.ps1 -Android -Present): the production swapchain on a real ANativeWindow, on the system Vulkan driver and on the APK''s bundled Turnip where the device runs it, the surface destroyed, recreated and resized, pause and resume, pixels read from the buffers the display receives, no Activity, with mutations'; Block = { Invoke-Helper 'test_startup_overlay.ps1' 'host' @('-Android', '-Present') } },
    @{ Name = 'android-startup-overlay'; Scope = 'host'; Title = 'Loading indicator on ARM64 (tools\test_startup_overlay.ps1 -Android): the same state and drawing tests run through adb shell on a connected device, no Activity, install or launch, its pictures compared with this computer''s, Android-only mutations'; Block = { Invoke-Helper 'test_startup_overlay.ps1' 'host' @('-Android') } },
    @{ Name = 'image-reuse'; Scope = 'host'; Title = 'Texture cache address reuse (linear/tiled layouts, depth never aliases color), write-back before fences, boundary pages, repeated 1280x720 and 256x144 captures over the memory of the previous one'; Block = { Invoke-Helper 'test_image_reuse.ps1' 'host' } },
    @{ Name = 'redzone'; Scope = 'host'; Title = 'Red-zone analysis: hand-made functions and malformed tables, jump-table functions run under a handled fault (synthetic, and the game''s Transform writer in 1.00 and 1.01) with the shapes that must stay unresolved, parallel analysis against a sequential decode at several worker counts, install digest, cache rejections and cached startup reuse'; Block = { Invoke-Helper 'test_redzone.ps1' 'host' } },
    @{ Name = 'clear-startup-cache'; Scope = 'host'; Title = 'Startup cache tool: missing, present and nested caches, status mode, deletion limited to the red-zone folder, and refusals for links and unsafe paths'; Block = { Invoke-Helper 'test_clear_startup_cache.ps1' 'host' } },
    @{ Name = 'tiled-ownership'; Scope = 'host'; Title = 'Tiled CPU/GPU ownership on the real TileImage/DetileImage shaders (headless Vulkan compute, no window), also the 8 and 16 bpp shaders through 32-bit words used without 8/16-bit storage buffers'; Block = { Invoke-Helper 'test_tiled_ownership.ps1' 'host' } },
    @{ Name = 'device-lost'; Scope = 'host'; Title = 'Graceful Vulkan device lost with per-timeline GPU ticks (draw, present, flip, sparse bind keep their own submitted and completed ticks; every failure and wait names its timeline; the root report lists them): the first VK_ERROR_DEVICE_LOST (submit, sparse bind, semaphore read or wait, fence wait, acquire, present, idle, query) owns the root cause and the process end, later faults and other Vulkan errors never replace it, no submission, sparse bind, read or wait reaches a lost device or blocks, workers stop, VK_EXT_device_fault is asked once and bounded, every renderer call site is guarded, and mutated copies of the monitor and the semaphore helpers must fail'; Block = { Invoke-Helper 'test_device_lost.ps1' 'host' } },
    @{ Name = 'first-gpu-ops'; Scope = 'host'; Title = 'First guest GPU operations (SOS-BXG9UT): the first shader translation, SPIR-V module, graphics and compute pipeline (with VkResult), draw, dispatch and swapchain acquire are each logged started/finished once, concurrent first callers elect one owner, the crash reports name the operation in flight with its shaders; mutations'; Block = { Invoke-Helper 'test_first_ops.ps1' 'host' } },
    @{ Name = 'intel-uhd630'; Scope = 'host'; Title = 'Legacy Intel Vulkan (SOS-FMMSGD): Gen9/Gen9.5 device selection, classic render pass compatibility, MRT holes and framebuffer/clear indices, preservation of inactive depth or stencil, and mutations'; Block = { Invoke-Helper 'test_intel_uhd630.ps1' 'host' } },
    @{ Name = 'intel-gen9-render'; Scope = 'host'; Title = 'Legacy Intel Gen9 rendering (issues #2 and #9): the production Instance under the SOS_EMULATE_GPU=intel-gen9 capability profile, Scheduler, Rasterizer and BufferCache render normal and accented font-atlas letters from sparse and resident arenas (SOS-CAKPCQ) with reuse, merge, the 16 KiB stream threshold and readback, R8/R8G8 linear and sRGB texels, an MRT hole, stencil after a depth-only pass, depth after a stencil-only pass, content across passes and a B10G11R11 target through Classic Render Pass, pixel-compared with Dynamic Rendering; recompiled GCN V_INTERP shaders (perspective, linear, centroid, flat P0 with provoking first and last, integer, alpha) checked per pixel against a CPU reference on the fallback and native routes, and a B10G11R11 vertex attribute decoded with real values (headless Vulkan, no window), and mutations'; Block = { Invoke-Helper 'test_intel_gen9_render.ps1' 'host' } },
    @{ Name = 'interpolation-spirv'; Scope = 'host'; Title = 'Production SPIR-V for packed and native vertex attributes (SOS-FMMSGD), plus driver interpolation routes, flat inputs and the integer fix under WSL (SOS-BXG9UT); fails when UbuntuBuild lacks a dependency'; Block = { Invoke-Helper 'test_interpolation_spirv.ps1' 'host' } },
    @{ Name = 'gpu-crash-trace'; Scope = 'host'; Title = 'GPU crash trace: lock-free, allocation-free ring of the newest 512 GPU events (no torn events under concurrent writers), pipelines of unfinished draw ticks and the newest 32 dispatches, bounded prefixed dump printed once by the device-lost monitor (SOS_SIMULATE_DEVICE_LOST, exit 25) and by a GPU assertion (exit 23), summary read by the Bug Report and the dashboard; mutations'; Block = { Invoke-Helper 'test_gpu_crash_trace.ps1' 'host' } },
    @{ Name = 'thread-runtime'; Scope = 'host'; Title = 'Guest thread cancellation on the real runtime thread layer: scePthreadCancel is deferred (invalid and fake handles, finished, running without and with cancellation points, disabled cancel state, detached, raced with completion, many threads finishing while cancelled, concurrent join), never blocks, never ends the process and keeps join, result and reaping valid; the startup reserves both guest TLS indices once before the launcher, later calls reuse them after inline TLS exhaustion, a simulated late index 78 stops safely, and mutated copies, among them the old fatal cancel of an active thread, must fail'; Block = { Invoke-Helper 'test_thread_runtime.ps1' 'host' } },
    @{ Name = 'guest-entry'; Scope = 'host'; Title = 'Guest entry boundary: the main entry and every guest thread are called through a SysV trampoline that clears the frame pointer (so the guest C++ unwinder stops at the host/guest boundary instead of reading host stack data), passes both arguments, uses a supplied guest stack, returns the entry result, restores the host RSP/RBP, the loader and thread layer use it, and removing the zero frame pointer must fail; the guest call marshalling of FEX hosts (void, scalar, pointer, Vector2 and Bounds results, Vector2 and bool? arguments, the cheat thunks), the ARM64 guest CPUID bits and the GuestThread prefix the guest reads (+0xc8..+0xdc) on Windows x86-64, Android ARM64 and Android x86-64, a host field inserted before it refused'; Block = { Invoke-Helper 'test_guest_entry.ps1' 'host' } },
    @{ Name = 'intel-arc-linux'; Scope = 'host'; Title = 'Intel Arc 140T / Graphics ARL on Linux (issue #6): the reporter''s v0.1.0 log read with the production rules (its extension list gives the driver-interpolation route with the integer fix, no AMD or barycentric path, no mixed samples; it ends silently after semaphore id=2 exactly as the issue #5 Steam Deck log; never a normal session, a startup crash once the current report is there), the Linux fatal paths that must reach the log file (fault handler, GPU assertion, device loss, runtime_exit) and the issue #5 main stack fix as source contracts, a SIGSEGV after semaphore id=2 through the real log pipe (WSL), and the ARL vertex/fragment/compute shaders on the real recompiler passes spirv-val (WSL); mutations; fails when UbuntuBuild lacks a dependency'; Block = { Invoke-Helper 'test_intel_arc_linux.ps1' 'host' } },
    @{ Name = 'linux-main-stack'; Scope = 'host'; Title = 'Guest main stack bounds (issue #5): on POSIX the guest main thread runs on its own 8 MiB low stack and scePthreadAttrGet/Getstackaddr/Getstacksize report exactly that mapping (low = first byte, high = exclusive top, rsp inside, the IL2CPP-style scan from rsp to high stays inside) while the guest entry runs, the host stack before and after it; the v0.1.0 bounds reproduced; guest threads keep their own stacks; under a translated backend (Android FEX) guest threads report their guest stack and host threads the private guest stack, as the IL2CPP mark loop needs; Windows keeps its TEB stack; loader wiring after the module initializers; host threads that run game callbacks release their guest record, TLS and translated CPU state exactly once when they end and the released records are reused (sequential and parallel workers, a second detach is a no-op); WSL; mutations'; Block = { Invoke-Helper 'test_linux_main_stack.ps1' 'host' } },
    @{ Name = 'sos-plteys'; Scope = 'host'; Title = 'SOS-PLTEYS (SteamOS, Steam Deck RADV VANGOGH, v0.1.0, build 1.00): the reporter''s log on the production session rules (the game started, never launcher-only or a clean exit, a silent end while starting; its last 24 lines equal the issue #5 Steam Deck log and its guest startup equals the 1.01 issue #6 log), the IL2CPP stack bound imports of 1.00 and 1.01, a SIGSEGV after semaphore id=2 reaching the log (WSL), and the linux-main-stack fix test; mutations'; Block = { Invoke-Helper 'test_sos_plteys.ps1' 'host' } },
    @{ Name = 'sos-4eccug'; Scope = 'host'; Title = 'SOS-4ECCUG (SteamOS, Steam Deck RADV VANGOGH, v0.1.0, build 1.01): the reporter''s log on the production session rules (the game started, never launcher-only or a clean exit, a silent end while starting; its last 24 lines equal the issue #5 log and its guest startup equals SOS-PLTEYS and issue #6; the xkbcommon locale error precedes the guest start), the real 1.01 image is the reporter''s eboot and imports the IL2CPP stack bound exports, then the sos-plteys group (SIGSEGV to CRASH under WSL, linux-main-stack fix); mutations'; Block = { Invoke-Helper 'test_sos_4eccug.ps1' 'host' } },
    @{ Name = 'sos-b8sl6n'; Scope = 'host'; Title = 'SOS-B8SL6N (Windows, AMD RX 6700 XT, 3840 x 2160, v0.2.0, build 1.01; access violation reading 0x2C at eboot.bin+0x143E699): the production patch that grows Unity''s graphics heap with the render target on every resolution and shape of 1.00 and 1.01, altered bytes and incomplete tables refused with nothing written, the limited log line of a refused allocation, the session outcome; the game''s own allocator, depth surface and register setup code of both builds under Unicorn, where the shipped heap reproduces the crash and the patched one does not; mutations'; Block = { Invoke-Helper 'test_sos_b8sl6n.ps1' 'host' } },
    @{ Name = 'umtx'; Scope = 'host'; Title = 'umtx semaphores on the production source: the timed semaphore wait of CUSA57767 1.01 blocks until a post, a wake or its timeout, failures follow the POSIX errno contract, and mutated copies must fail'; Block = { Invoke-Helper 'test_umtx.ps1' 'host' } },
    @{ Name = 'pthread-sched'; Scope = 'host'; Title = 'Guest pthread scheduling: priority and policy translation, affinity, renames and errors on the production thread layer'; Block = { Invoke-Helper 'test_pthread_sched.ps1' 'host' } },
    @{ Name = 'gc-suspend'; Scope = 'host'; Title = 'IL2CPP stop-the-world handshake: SIGUSR1 acknowledgement through a kernel semaphore and event flag, guest stack capture and resume on the real thread, signal, semaphore and event-flag layers'; Block = { Invoke-Helper 'test_gc_suspend.ps1' 'host' } },
    @{ Name = 'android-tutorial-freeze'; Scope = 'host'; Title = 'Android tutorial freeze (ANDROID-ODIN2-FREEZE-REPORT-C8F4A7): the collector of the game stuck at 10 of 11 acknowledgements reproduced on the production thread, signal and wait layers with a model translator, then released by the real eleventh one (waits, native calls, masked signals, threads created and ended, 200 stops, exit during a stop; Linux x86-64 in UbuntuBuild), the same handshake on Windows, the stall report with more than six threads, and mutated copies that must fail'; Block = { Invoke-Helpers @('test_android_tutorial_freeze.ps1', 'test_gc_suspend.ps1', 'test_frame_stall.ps1') 'host' } },
    @{ Name = 'memory-map'; Scope = 'host'; Title = 'Guest memory map: reservations, direct memory, protection, allocation exhaustion and recovery'; Block = { Invoke-Helper 'test_memory_map.ps1' 'host' } },
    @{ Name = 'unwind-info'; Scope = 'host'; Title = 'Unwind-table lookup behind sceKernelGetModuleInfoForUnwind and the PS4 libc stop-code names'; Block = { Invoke-Helper 'test_unwind_info.ps1' 'host' } },
    @{ Name = 'runtime-log'; Scope = 'host'; Title = 'Concurrent runtime logging: distinct native session filenames and intact lines from both processes'; Block = { Invoke-Helper 'test_runtime_log.ps1' 'host' } },
    @{ Name = 'history'; Scope = 'host'; Title = 'Runtime history ring: the last 32 transitions are retained, module and host events survive wrapping, and caller text appears only for a guest caller'; Block = { Invoke-Helper 'test_history.ps1' 'host' } },
    @{ Name = 'frame-stall'; Scope = 'host'; Title = 'SOS-8RNBA6 temporary frame stall report (DEBUG_SAULO): episodes start after 3 s without a guest flip (or, while the guest flips, without a successful present), are reported again at 20 s, end with the next one and stop after six reports per session; guest return addresses only after each call form; the report text with the waiting threads, the faulting instruction, semaphores and the PS4 call history, the host cost totals per thread and the stall cause (Windows, and Linux under WSL gcc); the real thread layer copies the stack above a tracked wait within its bounds and records a GPU memory fault only outside another wait; mutations'; Block = { Invoke-Helper 'test_frame_stall.ps1' 'host' } },
    @{ Name = 'performance'; Scope = 'host'; Title = 'Performance lines of a session (tests\performance_tests.cpp): frame time mean, median, 95th and 99th percentile of the presented frames, one line per 30 s window (per-frame CPU, GPU waits, render passes and why they ended, guest translation, memory, figures the platform does not give named unavailable), the startup times repeated for clipped logs, the list of guest blocks kept between sessions (another build, a damaged or cut file and addresses outside the code refused) and the wiring on desktop and Android; mutated copies must fail'; Block = { Invoke-Helper 'test_performance.ps1' 'host' } },
    @{ Name = 'image-layout'; Scope = 'host'; Title = 'View formats declared for the game''s images (tests\image_layout_tests.cpp): the declared list and its overflow, the switch and the platform default, the layout a tiled Adreno driver derives from them (undeclared formats and BGRA views cost a render target its tiling, storage use its compression) and the renderer recreating an image only for a view it was not made for; mutated copies must fail'; Block = { Invoke-Helper 'test_image_layout.ps1' 'host' } },
    @{ Name = 'pass-merge'; Scope = 'host'; Title = 'Draws that share a render pass (tests\pass_merge_tests.cpp): which draw may record into the open pass (targets, clears, layouts, samples, images used in another way), the layout of a depth target that is only tested, why barriers end a pass, the image collector''s reading of memory held by freed images and of images needed again, the sleeping wait for the draw recording thread (live threads), GPU frame times from timestamps, SMAA''s output format and the desktop defaults; mutated copies must fail'; Block = { Invoke-Helper 'test_pass_merge.ps1' 'host' } },
    @{ Name = 'map-screenshots'; Scope = 'host'; Title = 'SOS-8RNBA6 map photo freeze and SOS-76NZYH Eikon Reflection freeze (DEBUG_SAULO): the WAIT_REG_MEM or flip label a graphics or compute queue spins on, in the frame stall report (live threads); the photo save sequence on the production save implementation (cleanup, id reuse, repeated captures on new threads, a save deferred while the bundle is open, captures cut short); write faults served by signals on the faulting thread on Windows and Linux (the userfaultfd thread stays unused), the GPU command and draw recording threads serve their own faults inline, only other threads wait for a GPU command and hold no tracker lock meanwhile; the GPU command watch flags waiters only when the GPU thread took no command during the wait (live threads); synchronous photo readback through the backing view (Windows, and Linux under WSL g++); mutations'; Block = { Invoke-Helper 'test_map_screenshots.ps1' 'host' } },
    @{ Name = 'isa'; Scope = 'host'; Title = 'ISA compatibility: SSE4a emulation, INSERTQ rewrite, feature selection against a software reference, and for CUSA57767 1.00 and 1.01 the instruction boundaries and instruction-set inventory of the real executables (no AVX2, FMA, BMI2 or non-VEX SSE4 in the code the game runs; AES only behind its CPUID check; pinned counts)'; Block = { Invoke-Helper 'test_isa.ps1' 'host' } },
    @{ Name = 'cpu-compat'; Scope = 'build'; Title = 'Processors without AVX2 (issue #1), the authoritative check of the feature with no game, launcher or setting: the production plan and install (cpu_compat_plan/cpu_compat_install, as the loader and runtime_module.c call them) on the real boot images of CUSA57767 1.00 and 1.01 and on libfmod/libfmodstudio through runtime_module.c, for 18 CPU profiles (modern AVX2, AVX without AVX2, Sandy Bridge, Ivy Bridge, AMD FX Bulldozer and Piledriver, no AVX, no LZCNT, no BMI1, no MOVBE, no F16C, no SSE4a...) and with everything forced: normal path untouched, compatibility path byte-exact against the generated tables and an independent decode, refusals with nothing written; every stub form and every runnable real site run natively against the original (registers, flags, ymm, MXCSR, memory, rsp, red zone; Windows and Linux); F16C bit-exact; the loader and module-loader wiring; red-zone view; generator; port binaries and compiler flags free of AVX2; mutations; the Linux build with gcc-13 and Zydis must run'; Block = { Invoke-Helper 'test_cpu_compat.ps1' 'build' } },
    @{ Name = 'module-read'; Scope = 'host'; Title = 'Dynamic module file reads, including Il2cppUserAssemblies.prx on the prepared build'; Block = { Invoke-Helper 'test_module_read.ps1' 'host' } },
    @{ Name = 'import-preflight'; Scope = 'host'; Title = 'Import preflight for CUSA57767 1.00 and 1.01: every prepared PRX import table and PLT/GOT call site is checked against the real NID mappings, RuntimeExport names and NID-keyed resolver tables; SaveData.prx has no called import without a resolver, VwadwBBBJ80 maps to sceSaveDataUmountWithBackup, the full inventory covers the prepared modules in both builds, and removing the export or its NID mapping must fail'; Block = { Invoke-Helper 'test_import_preflight.ps1' 'host' } },
    @{ Name = 'posix-sigpipe'; Scope = 'host'; Title = 'POSIX SIGPIPE: the loader installs SIG_IGN at the start of main on non-Windows targets only; a write to a socketpair whose peer closed kills a child by default and returns EPIPE under the startup policy, other signals untouched (runs under WSL when present, otherwise not applicable on Windows); mutated policy and loader must fail'; Block = { Invoke-Helper 'test_sigpipe.ps1' 'host' } },
    @{ Name = 'posix-fault-signal'; Scope = 'host'; Title = 'POSIX fatal signals (Linux, under WSL): SIGSEGV, SIGBUS, SIGILL, SIGFPE and SIGABRT write one CRASH report with the startup phase and last completed stage into the session log, then the process ends by its own signal (core dump policy and wait status kept, never _exit), recoverable faults return, nested and concurrent faults report once, SIGHUP is logged, SIGTERM/SIGINT stay with SDL; mutations'; Block = { Invoke-Helper 'test_fault_signal.ps1' 'host' } },
    @{ Name = 'appimage-libs'; Scope = 'host'; Title = 'AppImage library policy (package-linux.sh is_host_lib run under WSL bash): the host glibc, Vulkan loader, GL/EGL, display server and driver stacks (Mesa RADV, NVIDIA, VA-API, VDPAU, OpenCL) are never bundled, ordinary libraries are (libselinux, libpcre2, libcap included for SteamOS); the closure walk, the AppDir dependency/RPATH/SONAME/link check and --package-only over fixture libraries; mutations'; Block = { Invoke-Helper 'test_appimage_libs.ps1' 'host' } },
    @{ Name = 'save-mount-diagnostics'; Scope = 'host'; Title = 'Save mount diagnostics on the real save implementation: sceSaveDataMount and sceSaveDataMount2 log directory (placeholder when invalid), error and mode of every failed mount, nothing for a successful one, and return the unchanged error; while an online guest run holds saves, unmounts drop the work copy, keep the committed save and parameter and still succeed; mutated copies must fail'; Block = { Invoke-Helper 'test_save_mount.ps1' 'host' } },
    @{ Name = 'save-backup'; Scope = 'host'; Title = 'Save backup notification on the real save implementation: save and backup are on disk before it, the first poll after a backup is busy, notifications keep their order and errors, concurrent saves lose nothing, and the CUSA57767 1.01 save model completes in every timing; mutated copies must fail'; Block = { Invoke-Helper 'test_save_backup.ps1' 'host' } },
    @{ Name = 'memory-fallback'; Scope = 'host'; Title = 'Low VRAM fallback: memory types tried preferred first, other device-local next, system memory last, only after VK_ERROR_OUT_OF_DEVICE_MEMORY, never outside memoryTypeBits or without the required properties, telemetry only for a real fallback, the sparse backing and frame image wiring, and mutated copies of the policy that must fail'; Block = { Invoke-Helper 'test_memory_fallback.ps1' 'host' } },
    @{ Name = 'buffer-arena'; Scope = 'host'; Title = 'Buffer arenas: sparse layout unchanged on sparse devices; without sparse binding/residency or a sparse-capable queue, or on a legacy Intel Windows driver (or SOS_FORCE_NON_SPARSE_ARENAS) fully resident arenas instead of a stop: mode selection, pages within the buffer and allocation limits, 128 MiB BDA table, migration copies then publishes then repoints then retires, stale bindings followed, device-local first with the low VRAM fallback, rasterizer/HLE/detile refresh before binds, indirect binds after the argument lookup, and mutated copies that must fail'; Block = { Invoke-Helper 'test_buffer_arena.ps1' 'host' } },
    @{ Name = 'trophies'; Scope = 'host'; Title = 'Local trophies: TRP unpacking, trophy-list decryption, Trophy Key, per-user progress, the sceNpTrophy service, the NpToolkit2 trophy register and unlock requests with their persistence, and the Trophies page model, including the prepared trophy pack'; Block = { Invoke-Helper 'test_trophies.ps1' 'host' } },
    @{ Name = 'trophy-notice'; Scope = 'host'; Title = 'Trophy notifications: settings, animation timeline independent of the frame rate, queue order and exactly-once delivery, layout over letterboxed and ultrawide pictures, Portuguese text, silent chime and drawing through a real Dear ImGui frame'; Block = { Invoke-Helper 'test_trophy_notice.ps1' 'host' } },
    @{ Name = 'lobby-worker'; Scope = 'host'; Title = 'Worker of the online lobby (server\lobby, tools\test_lobby.ps1) on Node, with no network or deployment: sign-in, presence, friends, rooms, invitations, relay, security, sessions, admin pages, older clients, the invitation a launcher holds for its game, the compatibility rule between game versions 1.00 and 1.01 shared with the C++ client, every test file of the Worker run by some group, and mutated copies of those rules that must fail'; Block = { Invoke-Helper 'test_lobby.ps1' 'host' } },
    @{ Name = 'crossplay'; Scope = 'host'; Title = 'Crossplay on the real online runtimes (tools\test_crossplay.ps1): Windows, Linux (WSL) and ARM64 (adb shell on a connected device, no Activity, install or launch) processes on the lobby server of server\lobby run locally, host and guest in all nine combinations of platforms on all four of 1.00 and 1.01 (36 sessions): settings from the launcher to the game, public lobby, friends, invitations, direct UDP, the H.264 stream, sound, touch and gamepad controls, Leaderboards, reconnection, the end of a run, refused relays, invitations accepted in the launcher in the same 36 combinations, joined by the game started afterwards, the hand-over under a slow start, a lost link, cancel, quit, expiry, another player, reuse and a lost host, the Pit hooks each version gets, refused online protocols and unsupported game versions, packet loss, an outage and crashes; MediaCodec and x264 on the device; mutated Android programs and mutated lobby servers must fail for what they do, never by a crash or a timeout. Network integration, not gameplay. Cases whose machine is missing are BLOCKED and the group is then SKIPPED, never PASS'; Block = { Invoke-Helper 'test_crossplay.ps1' 'host' } },
    @{ Name = 'remote-play-linux'; Scope = 'host'; Title = 'Linux (WSL) g++ -Werror build and run of the Remote Play tests: the stream protocol with Reed-Solomon parity and playout, the sealed host-guest channel on OpenSSL, the online session, identity and protocol layer, and the POSIX WebSocket transport compiled; reported as not available where WSL or g++ is missing'; Block = { Invoke-Helper 'test_remote_play_linux.ps1' 'host' } },
    @{ Name = 'trophies-linux'; Scope = 'host'; Title = 'Linux (WSL) build and run of the trophy service, the NpToolkit2 trophy requests with their persistence and the notification queue and drawing; reported as not available where WSL or its libraries are missing'; Block = { Invoke-Helper 'test_trophies_linux.ps1' 'host' } },
    @{ Name = 'audio-ajm'; Scope = 'host'; Title = 'Audio HLE (Ajm): contexts, modules, instances, batches and errors through the runtime exports, other codecs, and ATRAC9 decoding from an installed FMOD bank'; Block = { Invoke-Helper 'test_ajm.ps1' 'host' } },
    @{ Name = 'sampler-lifetime'; Scope = 'host'; Title = 'Sampler lifetime: a sampler is stamped with the scheduler tick of its draw and destroyed only after the GPU completed it (pinned samplers do not hide idle ones, bounded under a lagging GPU, destroyed once), the texture cache wiring, and mutated copies of the collector that must fail'; Block = { Invoke-Helper 'test_sampler_lifetime.ps1' 'host' } },
    @{ Name = 'nvidia-stability'; Scope = 'host'; Title = 'NVIDIA stability: the fragment shader reads the emulated clip-distance attribute exactly when the hardware vertex stage writes it (vertex, geometry, tessellation, no pixel shader, A -> B -> A, no stale fragment state), the pipeline cache and SPIR-V emitter wiring, the thread-naming exception left alone by the crash guard, and mutated copies of the rule that must fail (decoded NV12 rows are in the AvPlayer group)'; Block = { Invoke-Helper 'test_nvidia_stability.ps1' 'host' } },
    @{ Name = 'gpu-compat'; Scope = 'host'; Title = 'Vulkan GPU compatibility: VkAttachmentSampleCountInfoAMD only on genuinely mixed-sample pipelines (Steam Fossilize), interpolation route and integer fix per driver (Steam Deck and NVIDIA unchanged, Intel/NVK fixed), integer nudge, provokingVertexLast queried, surface/debug-utils entry points null-checked, shader binary version bumped, sparse buffer requirement named, heap labels and once-per-heap budget warning, NaN-safe float min/max/med3/saturate in SPIR-V and GLSL (read from the isolated copy of the sources), and mutated copies that must fail'; Block = { Invoke-Helper 'test_gpu_compat.ps1' 'host' } },
    @{ Name = 'vulkan-compat'; Scope = 'host'; Title = 'Vulkan 1.1/1.2/1.3 compatibility on synthetic devices (tests\vulkan_compat_tests.cpp): API negotiation, extension equivalents, the Mali-G57 (realme 10), Turnip and proprietary Adreno (no shaderInt64: Int64-free fault shader) profiles, the bounded fault report with atomic fault bits and the guest address limit, forced fallbacks (SOS_VULKAN_PROFILE, SOS_VULKAN_FALLBACKS), synchronization2 conversion, render pass emulation, BC fallbacks, and the wiring in the renderer, the launcher check and both shader builds, plus mutated copies that must fail'; Block = { Invoke-Helper 'test_vulkan_compat.ps1' 'host' } },
    @{ Name = 'vulkan-compat-gpu'; Scope = 'host'; Title = 'GPU shader harness from Dragon''s Crown Pro PC on this machine''s GPU, headless (tests\vulkan_compat_gpu_tests.cpp): Vulkan 1.1 and 1.2 profiles with and without the render pass, legacy barrier and descriptor set fallbacks, the fault report, rect and quad lists through the generated tessellation and geometry stages (Issue #84), quad list interpolation on both routes, the indexed triangles route and NaN-safe float min/max/med3/clamp; skipped parts listed without glslang, the product build''s sirit, a Vulkan loader or a device'; Block = { Invoke-Helper 'test_vulkan_compat_gpu.ps1' 'host' } },
    @{ Name = 'pipeline-cache'; Scope = 'host'; Title = 'Pipeline cache recovery: sealed blobs, bounded IO, per-build identity for CUSA57767 1.00 and 1.01, invalidation when the rendering backend or vertex input mode changes, game pipelines ahead of warm-up builds, and mutations'; Block = { Invoke-Helper 'test_pipeline_cache.ps1' 'host' } },
    @{ Name = 'frame-rate'; Scope = 'build'; Title = 'Frame rate model'; Block = { Invoke-Helper 'test_frame_model.ps1' 'build' } },
    @{ Name = 'presentation-swapchain'; Scope = 'host'; Title = 'Swapchain health on the production state machine: SUCCESS, SUBOPTIMAL and OUT_OF_DATE are distinct, a SUBOPTIMAL acquire is a usable image presented before any recreation, 121 persistently suboptimal frames recreate once, a clean SUCCESS cycle re-arms one more, OUT_OF_DATE, resize, VSync and HDR recreations are never suppressed, VSync on stays FIFO through every recreation, each recreation logs a bounded reason, the loading frame follows the same rules, device lost is never a recreation and acquire and present stay behind the device-lost guard on the Present timeline with no device wait, and mutated copies must fail'; Block = { Invoke-Helper 'test_presentation_swapchain.ps1' 'host' } },
    @{ Name = 'frame-pacing'; Scope = 'host'; Title = 'Frame pacing in simulated time on the production limiter: absolute slots without drift (60 to 480 Hz, 10 s to 10 min, late wakes and jitter), a late frame or a stall of 500 ms or seconds reanchors with no catch-up burst, every Frame rate setting against 60 to 240 Hz and unknown displays, original 60 and 30 (never halved twice), 90 FPS cadence, game step untouched, real flips before redraws, the setting applied at startup only, VSync switched live moves the guest vblank, monotonic clock and one reusable high-resolution timer, and mutated copies must fail'; Block = { Invoke-Helper 'test_frame_pacing.ps1' 'host' } },
    @{ Name = 'runtime-hot-path'; Scope = 'host'; Title = 'Recursive lock helper of the draw path on the production source: nesting locks once, any release order, shared locks, no allocation after a thread''s first lock, and mutated copies must fail'; Block = { Invoke-Helper 'test_runtime_hot_path.ps1' 'host' } },
    @{ Name = 'runtime-settings'; Scope = 'host'; Title = 'Launcher settings to runtime: every display, graphics and gameplay key read by the video core, the Cheats menu and window mode hotkeys, their translation and their source wiring'; Block = { Invoke-Helper 'test_runtime_settings.ps1' 'host' } },
    @{ Name = 'equeue-lifetime'; Scope = 'host'; Title = 'Kernel equeue lifetime and concurrency on the production sources: synchronized shared_ptr registry (no contains/operator[], no raw GetEqueue or Find().get()), value-captured timer handles, lookup/timer/periodic/wait/trigger vs delete interleavings, waiter wakeup on delete with EBADF, VideoOut/vblank/GnmDriver IRQ strong ownership and stale subscription cleanup, locked zero-timeout poll, multi-waiter level-triggered notification, and mutated copies must fail'; Block = { Invoke-Helper 'test_equeue_lifetime.ps1' 'host' } },
    @{ Name = 'shutdown-lifecycle'; Scope = 'host'; Title = 'Shutdown lifecycle: every exit path ends the process with _Exit/_exit (no exit(), no main return after the video core starts), the window is never destroyed, no thread_local needs a joining or Vulkan teardown, no library unload or D3D12 path exists, and the gate fails on mutated copies of the sources'; Block = { Invoke-LifecycleArea 'shutdown' } },
    @{ Name = 'display-mode'; Scope = 'host'; Title = 'Display mode: Borderless is applied to the hidden window before it is shown and before the first surface and swapchain, Windowed is unchanged, F11 stays a runtime toggle, no synthetic startup key exists, and the gate fails on mutated copies of the sources'; Block = { Invoke-LifecycleArea 'display' } },
    @{ Name = 'cursor-policy'; Scope = 'host'; Title = 'Input-aware cursor policy: mouse shows, keyboard and controller hide, stick/trigger deadzones with hysteresis, overlay override and post-close restoration, focus safety, Windowed/Borderless parity, SDL call deduplication, window wiring, and mutated copies of the policy and wiring that must fail'; Block = { Invoke-LifecycleArea 'cursor' 'test_cursor_policy.ps1' } },
    @{ Name = 'touchscreen'; Scope = 'host'; Title = 'SteamOS/Gamescope touchscreen: STEAM_TOUCH_CLICK_MODE Passthrough claimed on focus on the game and Gamescope roots, rewritten once a second, each root restored on focus loss and every exit path, never in the launcher, SOS_TOUCH_GAMESCOPE=0 kill switch, two-finger DualShock 4 touchpad contacts on the letterboxed picture, no synthetic-mouse double input, Windows and desktop unchanged, and mutated copies that must fail'; Block = { Invoke-Helper 'test_touchscreen.ps1' 'host' } },
    @{ Name = 'launcher-renderer'; Scope = 'host'; Title = 'Launcher renderer and performance on the production headers in simulated time: Windows prefers Direct3D 11 with d3d11.dll and dxgi.dll pinned first and software always behind it (SOS_LAUNCHER_RENDERER=software forces software; an unpinnable or failing renderer is skipped, nothing is retried, the selection is logged once), the Dragon teardown gate (one named renderer creation, no module unload, teardown order, game window without SDL renderer), 60 Hz absolute-deadline pacing independent of the renderer (no drift over 10 minutes or 7 days, late frames and 2 s stalls never burst, a blocking present is not halved), minimized launcher draws nothing and wakes ten times a second with an immediate restore, telemetry (render Hz, build, submit, present, UI thread CPU, minimized share, sustained-fast and present stall detection, rate limits, bounded lines), the host wiring, host.cpp and launcher.cpp compiled with -Werror, and mutated copies that must fail'; Block = { Invoke-Helper 'test_launcher_renderer.ps1' 'host' } },
    @{ Name = 'launcher-robustness'; Scope = 'host'; Title = 'Launcher robustness on the production helpers with synthetic displays and time: placement lines (position, size, display index and name, bounds, work area, scale at 100, 150 and 225 percent, negative coordinates, missing display, stale saved placement, bounded and free of personal data), restoration that keeps maximized and fullscreen when the rectangle is off-screen and a minimized window keeping its state, startup stages and the slow-stage threshold, the show gate (hidden until the renderer exists and a first frame was presented, shown once, never in screenshot mode, no pacing delay), Escape ownership (one press, one owner, never closes the launcher, error dialog and package chooser on a headless Dear ImGui, Bug Report text kept, Escape not bindable), the Bug Report session (duplicate submit blocked, text sent before dump upload, partial success, dump retry, ticket kept, receipt never shown, async result applied after leaving the page), and mutated copies that must fail'; Block = { Invoke-Helper 'test_launcher_robustness.ps1' 'host' } },
    @{ Name = 'updater'; Scope = 'host'; Title = 'Updater hardening on the production transport and retry layer against a loopback HTTP server, never GitHub: connect, receive and total timeouts (the total spans redirects and retries), byte limits for metadata, checksum and package, Content-Length (exact, short, larger, smaller, invalid, overflowing), interrupted transfers and the .part file (destination kept on every failure, stale .part truncated, atomic promotion), redirects (limit, loop, relative and dot-segment targets, HTTPS downgrade, scheme and origin comparison, credential headers stripped across origins only), transient statuses 408, 429, 500, 502, 503 and 504 against permanent 4xx, bounded retries with Retry-After and cancellation, the structured result, log privacy, self-update decisions (newer, same, older, malformed, draft, prerelease, wrong platform, architecture or similar asset, official asset names, one version source), a failed download leaving the installed package untouched, a 20 s stalled release check that neither delays creating the updater nor closing it, the stale temporary folder sweep running after the check and honouring cancellation, and mutated copies that must fail'; Block = { Invoke-Helper 'test_updater.ps1' 'host' } },
    @{ Name = 'mods'; Scope = 'host'; Title = 'Mod loader: mod.json files good and bad, saved choices, and real libraries started, refused and reported'; Block = { Invoke-Helper 'test_mods.ps1' 'host' } },
    @{ Name = 'launcher'; Scope = 'host'; Title = 'Launcher headless tests: pages, linked Globe icon and incremental regeneration, Online settings, port hotkeys, process arguments, supported builds, TRG patches, window fit and data folders'; Block = { Invoke-Helper 'test_launcher.ps1' 'host' } },
    @{ Name = 'android-storage'; Scope = 'host'; Title = 'Android Game Storage on simulated volumes (tests\android_storage_tests.cpp): location record, layout without a record, install targets and their recovery, space plan and FAT32, moves with cancellation, corruption, I/O errors, interruptions and removed or swapped cards, old copies, removal safety and no broad storage permission'; Block = { Invoke-Helper 'test_android_storage.ps1' 'host' } },
    @{ Name = 'mobile-launcher'; Scope = 'host'; Title = 'Android launcher layout drawn headless on Dear ImGui (tests\mobile_launcher_tests.cpp): bottom bar and sheets reaching every page once, portrait, landscape and rotation keeping the page, system font scale, touch heights, no sideways scrolling, Back/Escape/gamepad B and outside taps closing sheets and dialogs, the GPU Driver section commands (refresh, select, retry, rate, remove, diagnose) and its dialogs, Automatic and System first then drivers by name, GPU Memory Mode by touch and controller in portrait and landscape, catalog timeouts and retry, the header sponsor button, the On-screen Controller and Show Settings Button switches writing the game screen file (and keeping what the game screen saved meanwhile), the Game Storage page (destinations, move progress, unavailable card, old copies), controller navigation at 100, 150 and 225 percent, the selected page style of the bottom bar and its sheet, the ActionButton style scope, and the manifest/activity/host sources'; Block = { Invoke-Helper 'test_mobile_launcher.ps1' 'host' } },
    @{ Name = 'trg-patches'; Scope = 'host'; Title = 'TRG Launcher patch chain with git only (tools\test_trg_patches.ps1): every patch applies in order to the pinned archive and the result equals third_party\trg-launcher, stamp fingerprint, no two patches create the same file, the mobile patches fail without their dependencies, reverse application rolls back to the desktop chain, a corrupted patch fails without changing the tree, the patches hold no CR and equal their committed blobs, the chain applies in a checkout under core.autocrlf true, false and input, and the patched launcher.cpp calls its helpers with the arguments they declare, names only declared constants, balances the ImGui style stack and marks selected pages with the action colours'; Block = { Invoke-Helper 'test_trg_patches.ps1' 'host' } },
    @{ Name = 'pixel-diagnostics'; Scope = 'host'; Title = 'Pixel diagnostics without a GPU (tests\pixel_diag_tests.cpp): black and non-black statistics, BGRA, 10-bit and half-float conversion with padded rows, the 1/5/15/30 s schedule stopping after a visible final image, the 16-PNG budget, session-numbered image names the Android log collector takes, off unless SOS_PIXEL_DIAG=1, Capture next start on Android, the image folder set before the video core and the final image read before its present layout'; Block = { Invoke-Helper 'test_pixel_diag.ps1' 'host' } },
    @{ Name = 'pre-rotation'; Scope = 'host'; Title = 'Android swapchain pre-rotation without a GPU (tests\pre_rotation_tests.cpp): currentTransform followed on Android and identity on desktop, unsupported and mirror transforms, portrait and landscape image and display sizes, destination rectangles and overlay points in IDENTITY/ROTATE_90/180/270 staying inside the image with their area, the Remote Play picture keeping its shape, VK_SUBOPTIMAL_KHR recreating only on a new size or orientation, and the present path sources (turned pass, overlay, ultrawide mask, pixel diagnostics, touch size, upright Remote Play capture, Realme surface guards), and dcp_overlay.h defined by the overlay every platform compiles'; Block = { Invoke-Helper 'test_pre_rotation.ps1' 'host' } },
    @{ Name = 'issue84'; Scope = 'host'; Title = 'Quad and rect list compatibility without a GPU (tests\issue84_tests.cpp): render target sampling routes with and without VK_EXT_attachment_feedback_loop_layout (snapshot copy), provoking vertex pass breaks, the pipeline key audit, cache invalidation by the shader binary, shader meta and pipeline key versions, bounded SOS_ISSUE84_DIAG summaries, TES corner selection, clip distance forwarding, the opt-in SOS_QUAD_LIST_ROUTE geometry and indexed triangles routes (off by default), per-route quad draw counters, quad to triangle index conversion (provoking vertex, winding, restart, unaligned data) and its renderer and Android boot wiring read from the sources'; Block = { Invoke-Helper 'test_issue84.ps1' 'host' } },
    @{ Name = 'crash-dump'; Scope = 'host'; Title = 'Crash dump discovery and diagnostics: same-execution log/dump pairing, runtime_log session-number reservation, MDMP/size/age/type validation, optional attachment, Crash detected state, authoritative Vulkan device-lost vs generic crash classification, bounded VK_EXT_device_fault extraction, privacy scrubbing, the Bug Report page left open while sessions end (the folder stamp skips the running launcher log and notices an added outcome, a new log or dump; a session that just failed is selected unless the player chose a log; consecutive crashes; normal exit and user close are no failure), and mutated copies that must fail'; Block = { Invoke-Helper 'test_crash_dump.ps1' 'host' } },
    @{ Name = 'crash-report'; Scope = 'host'; Title = 'Bug Report system: the Dragon incident protocol over WebSocket (incident.file/status/read/feedback/dump/dump_end), resumable chunked minidump upload with mid-transfer drop recovery, receipt ownership, status revisions and player feedback, the private Bearer-authenticated admin list/detail/log/dump/status/delete dashboard, My reports history persistence, Worker configuration, and mutated copies that must fail'; Block = { Invoke-Helper 'test_crash_report.ps1' 'host' } },
    @{ Name = 'android-bug-report'; Scope = 'host'; Title = 'Bug Report of the Android app (ANDROID-ODIN2-FREEZE-REPORT-C8F4A7): the Worker released with v0.3.0 refuses sos_android_NNN.log and the current one stores that report, strict names of both platforms, minidumps from the desktop only, the launcher''s production package of a 284 KB session (freeze report, device, driver, outcome, UTF-8, privacy) filed over a local WebSocket, read back, answered in My Reports after a restart, listed and downloaded in the admin, how the app records the end of a session (Java), and mutated copies that must fail'; Block = { Invoke-Helper 'test_android_bug_report.ps1' 'host' } },
    @{ Name = 'startup-diagnostics'; Scope = 'host'; Title = 'Startup stability diagnostics: shared-host startup stage progression across configuration, boot image, renderer, Vulkan instance/device, swapchain, modules, guest entry, audio and first present, last-stage crash diagnosis, DeviceLost exit log flush, and mutated copies that must fail'; Block = { Invoke-Helper 'test_startup_diagnostics.ps1' 'host' } },
    @{ Name = 'session-diagnostics'; Scope = 'host'; Title = 'Session diagnostics (SOS-VLHSWP): flushed Stage lines with durations and results for PLAY, its input source, game files recheck, graphics preflight, settings save, launcher teardown and runtime handoff; the never-killing stage watchdog; the system report (SteamOS, Gamescope, Gaming/Desktop Mode, memory, no paths); launcher input/focus telemetry and the Gamescope gamepad policy; the graphics card probe in a separate process (slow, hung, cancelled, crashed and failed probes, closing during it, PLAY waiting for it); session outcomes shared with the dashboard; mutations'; Block = { Invoke-Helper 'test_session_diagnostics.ps1' 'host' } },
    @{ Name = 'package-release'; Scope = 'host'; Title = 'Release packaging failure paths on a copy of package-release.ps1 with stand-ins for the gate and the packager (nothing is built or packaged): a failed gate builds no package, a failed packaging step or checksum leaves nothing that looks like a release in dist, and a successful run still writes the package, its checksum and the notes'; Block = { Invoke-Helper 'test_package_release.ps1' 'host' } },
    @{ Name = 'progress-reporter'; Scope = 'host'; Title = 'Test progress: percentage, bar, durations, ETA, check counts, previous group, timing summary, redirected output and a synthetic long group (synthetic time, no sleeping)'; Block = { Invoke-Helper 'test_progress.ps1' 'host' } },
    @{ Name = 'android-package'; Scope = 'host'; Title = 'Android package rules without a build (tests\android\android_package_tests.ps1): the checks a build and -VerifyOnly share, system and packaged libraries, API 30 stubs, build fingerprints, removable outputs, release signing and the pinned certificate, port version marker, video core capability, libadrenotools hooks, the seven bundled driver pins (Stable Turnip v2 included), GPU memory modes, Android Performance Hints and Quad Rendering wiring, OpenSSL cache, version and MSYS2 preflight, -Check writing nothing, desktop video core sources built on Android, and StrictMode-safe counts (FEX patch marker)'; Block = { Invoke-Helper 'test_android.ps1' 'host' @('-Part', 'package') } },
    @{ Name = 'android-logs'; Scope = 'host'; Title = 'Android log collection without a device (tests\android\android_logs_tests.ps1): device choice, Release/Debug package choice, run-as only for Debug, Android/data and Download copies for Release, exec-out exit markers and .partial reads, credential redaction, crash buffer selection, logged builds, numbered collections and archives with SHA-256, diagnostic images, and the entry point itself against a fake adb (every helper it calls loaded)'; Block = { Invoke-Helper 'test_android.ps1' 'host' @('-Part', 'logs') } },
    @{ Name = 'android-fex'; Scope = 'host'; Title = 'Guest code on the real FEXCore of a connected ARM64 device through adb shell, no Activity, install or launch (tools\test_android_fex.ps1): the CPU self-test, the stop of translated loops by a signal, the detour engine, every native hook of both builds, cheats, Skip Dialogue and the map points, plus mutated sources; BLOCKED and skipped without a device or a FEXCore build'; Block = { Invoke-Helper 'test_android_fex.ps1' 'host' @(if ($env:SOS_FEX_ONLY) { '-Only'; $env:SOS_FEX_ONLY }) } },
    @{ Name = 'android-native'; Scope = 'host'; Title = 'Android native library contracts without a build (tests\android\android_native_tests.ps1): JNI exports against NativeBridge.java, the 16-field driver descriptor (order, types, arrays and parameters across Java, JNI and the C struct, with mutated copies that must fail), every native source built, Android replacements for libScePad and the red zone, load-check status, lobby label, the configurable Skip Dialogue button, the FFmpeg host encoders (MediaCodec, x264) and the PanVK device name rule, guest call includes and backend linking, and no direct call into guest code from thread exit'; Block = { Invoke-Helper 'test_android.ps1' 'host' @('-Part', 'native') } },
    @{ Name = 'android-avplayer'; Scope = 'host'; Title = 'AvPlayer game callbacks as guest code (tools\test_avplayer.ps1 -GuestCalls): the libSceAvPlayer API tests built with the ARM64 guest call path, every allocator, file and event callback reached through guest_call_full (also from worker threads, 32-bit results with undefined upper halves, none after Close), every worker releases its guest attachment, the 64 KiB AVIO buffer (callbacks per clip, bytes identical, also after a seek), frames converted straight into the guest buffer equal the NV12 copy (padded pitch and rows), decoder threads, Pause and Resume against Buffering, the end of the file and Stop; copies that call the open callback directly, use a 4 KiB AVIO buffer, skip the padding rows or resume a Pause taken from Buffering into Buffering must fail; the previous frame''s buffer held until two frames are prepared without ever stalling playback, the demuxer at most 120 video packets ahead while audio drains (copies that give the buffer back at once or drop that limit must fail); needs the pinned FFmpeg and generated clips'; Block = { Invoke-Helper 'test_avplayer.ps1' 'host' @('-GuestCalls') } },
    @{ Name = 'android-parity'; Scope = 'host'; Title = "Android pieces from Dragon's Crown Pro PC, built for the desktop host (tools\test_android_parity.ps1): AudioOut conversion and the ring the AAudio sink plays from, the CA store choice of the report, online and download TLS clients (Android's system CA directory, peer verification kept), and the installer's direct file writer the storage benchmark measures, in an owned scratch directory; the Android host model (game surface ownership, cancellable waits, Vulkan driver choice with the per-device recommendation, GPU memory mode policy, Android Performance Hints sessions, catalog, ratings, per-driver caches, pad mapping, the screen tap that clicks the touchpad only with the on-screen controller hidden)"; Block = { Invoke-Helper 'test_android_parity.ps1' 'host' } },
    @{ Name = 'android-link'; Scope = 'host'; Title = 'Symbols libsos_android.so takes from this project (tools\test_android_link.ps1): Android system locale, input focus, WAV decoding and the trophy chime on the AAudio sink built for the host, window functions and touch release on Android, libjnigraphics, no SDL library, the link model and, with current Android objects, no unresolved symbol (llvm-nm, nothing linked)'; Block = { Invoke-Helper 'test_android_link.ps1' 'host' } },
    @{ Name = 'android-javac'; Scope = 'host'; Title = 'Android Java compile: every app source against the SDK android.jar with a BuildConfig stub (javac only, no Gradle); skipped when no JDK or SDK platform is installed'; Block = { Invoke-Helper 'test_android.ps1' 'host' @('-Part', 'javac') } },
    @{ Name = 'android-java'; Scope = 'host'; Title = 'Android launcher pure Java parts on a desktop JDK (diagnostic logs, execution environment, install operations and sources, driver packages and store, touch controls with the optional settings button, the immersive system bar policy, Android text); skipped when no JDK is installed'; Block = { Invoke-Helper 'test_android.ps1' 'host' @('-Part', 'java') } },
    @{ Name = 'android-device'; Scope = 'host'; Title = 'Android device deploy without a device (tests\android\android_device_tests.ps1): signing preflight before any build, -RequireSigned and -NoDist, the device choice by -Serial, APK checks (package, ABI, pinned certificate, build record, SHA-256), -CopyOnly taking only a validated local APK, the verified transfer to Download through a simulated adb and MediaStore, never an install, uninstall or start'; Block = { Invoke-Helper 'test_android.ps1' 'host' @('-Part', 'device') } },
    @{ Name = 'validation'; Scope = 'host'; Title = 'Validation runs on synthetic steps (tests\validation_tests.ps1): numbered run folders and latest, statuses PASS/FAIL/CRASH/TIMEOUT/SKIPPED/BLOCKED/INTERRUPTED, child result markers, log redaction, owned process trees, the Android configurations (those that cannot be built reported as skipped with their reason) the -AndroidAll/-All plans, compact build and test wrappers, and the stop of the whole validation (later platforms and groups BLOCKED) on a filesystem safety failure, which ordinary failures and -FailFast do not cause'; Block = { Invoke-Helper '..\tests\validation_tests.ps1' 'host' } },
    @{ Name = 'test-runner'; Scope = 'host'; Title = 'Test runner helpers (tests\test_runner_tests.ps1): exit code text, argument quoting, the group status of a validation run (pass, fail, crash, timeout, skip), group logs and result lines, the child environment (Windows PowerShell 5.1 started from PowerShell 7 keeps Get-FileHash, run owner mark), stopping only the process tree a group started, and owned WSL processes (never --shutdown or --terminate)'; Block = { Invoke-Helper '..\tests\test_runner_tests.ps1' 'host' } },
    @{ Name = 'scheduler'; Scope = 'host'; Title = 'Parallel test scheduling (tests\scheduler_tests.ps1): job policy (3 by default, never more than 4, -Sequential, SOS_TEST_JOBS), which queued group starts next (resources wsl, gpu and net take turns in list order, alone groups last, longest first), the worker record, and the runner on cheap groups as workers, in parallel, with the duration history, -Sequential and refused combinations'; Block = { Invoke-Helper '..\tests\scheduler_tests.ps1' 'host' } },
    @{ Name = 'harness-audit'; Scope = 'host'; Title = 'Static audit of the test scripts (tests\harness_audit_tests.ps1): stale mutation anchors, mutated or named files that do not exist, includes that resolve nowhere, helpers called without their library (a function taken from the syntax tree of a library is accepted only when the script names the library and defines it), on a synthetic tree, and no finding in the scripts of this repository (nothing is compiled or run)'; Block = { Invoke-Helper '..\tests\harness_audit_tests.ps1' 'host' } },
    @{ Name = 'runner-performance'; Scope = 'host'; Title = 'How the runner runs programs and prepares a run (tests\runner_performance_tests.ps1): output of any size on both streams, programs that hang, die or leave processes and files behind, bounded memory, the first failure kept beside a residue stop, and the files read, hashed and parsed for the fingerprints and the static audit, counted; every kind of change that must invalidate a key. Synthetic programs in Windows PowerShell 5.1 and PowerShell 7'; Block = {
            Invoke-Helper '..\tests\runner_performance_tests.ps1' 'host' } },
    @{ Name = 'mutation-reuse'; Scope = 'host'; Title = 'Object reuse and cache of the mutation harnesses (tests\mutation_reuse_tests.ps1): the persistent result and program cache (fingerprints, invalidation by code, header, script, flags, toolchain and game data, damaged and concurrent entries, resume, a session of its own per invocation with -Fresh lasting for that invocation only, hardware policies), the arguments a compiler receives (macros, parentheses, spaces, quotes, Windows paths), a header placed ahead of the one an object was built with, compile slots shared by the groups of a run, and a mutation build keeps the baseline object of a unit only when its dependency file does not list the mutated file, anything unknown is recompiled; the cheats and controller-icons harnesses keep -Werror, dependency files and a guarded test directory'; Block = { Invoke-Helper '..\tests\mutation_reuse_tests.ps1' 'host' } },
    @{ Name = 'clang-cache'; Scope = 'host'; Title = 'Compile cache and host mutation runner against the real Clang (tools\test_clang_cache.ps1), on a small synthetic project with its own cache: first build, reuse in another folder, recompilation of only the unit a source or header change touches, a unit that does not compile is never a detection, and Invoke-HostMutationTest: detected mutation, mutation that does not compile or is not detected (failures), reuse of the baseline and the mutated programs, invalidation by a changed input; compiles a few small programs, no window, GPU, launcher or game'; Block = { Invoke-Helper 'test_clang_cache.ps1' 'host' } },
    @{ Name = 'ffmpeg-preflight'; Scope = 'host'; Title = 'FFmpeg build host check (tools\test_ffmpeg_preflight.ps1): tools\build-ffmpeg.sh --preflight names the missing package and the install command (libva-dev for VA-API) before any download or compile, never installs, and VA-API stays enabled; run against a pkg-config stand-in in WSL when present'; Block = { Invoke-Helper 'test_ffmpeg_preflight.ps1' 'host' } },
    @{ Name = 'linux-toolchain'; Scope = 'host'; Title = 'Linux compiler of the Linux checks (tools\test_linux_toolchain.ps1, tests\linux_toolchain_tests.sh): Clang 20 is selected by name and never the distribution gcc or g++, stand-in compilers on a private PATH (old default g++, another clang major, missing, unable to build C++23, mixed CC and CXX, PATH order), C11, C++20, GNU++20 and C++23 proven in UbuntuBuild, a wrong distribution or newer glibc refused, its part of the result cache, and the runner stopping before the first group while Windows-only selections still run'; Block = { Invoke-Helper 'test_linux_toolchain.ps1' 'host' } },
    @{ Name = 'git-whitespace'; Scope = 'host'; Title = 'git diff --check (staged, unstaged and new files), no submodule entry without .gitmodules and every fetched dependency git-ignored'; Block = { Invoke-GitWhitespace } }
)

# The current development focus, the run without -Full: the Android port, online play, the startup overlay and the validation tools.
$focus = 'android-*', 'performance', 'image-layout', 'pass-merge', 'mobile-launcher', 'trg-patches', 'pixel-diagnostics', 'pre-rotation', 'issue84', 'validation', 'test-runner', 'progress-reporter', 'scheduler', 'runner-performance', 'harness-audit', 'feature-coverage', 'native-hooks', 'skip-dialogue', 'startup-overlay', 'startup-overlay-present', 'startup-diagnostics', 'frame-pacing', 'presentation-swapchain', 'exit-game', 'localization*', 'online*', 'lobby-worker', 'crossplay', 'stream', 'pit-online-native', 'leaderboards', 'remote-play-linux', 'launcher', 'renderer-paths', 'mutation-reuse', 'clang-cache', 'ffmpeg-preflight', 'linux-toolchain', 'package-release', 'git-whitespace'
$androidGroups = 'android-*', 'crossplay', 'performance', 'image-layout', 'pass-merge', 'mobile-launcher', 'trg-patches', 'pixel-diagnostics', 'pre-rotation'

# The programs of tools\test_android_fex.ps1 that each shared feature name runs on the device.
$fexPrograms = [ordered]@{
    'selftest' = 'selftest'; 'interrupt' = 'interrupt'; 'hooks' = 'hooks'; 'map-points' = 'map-points'; 'skip-dialogue' = 'skip-dialogue'; 'cheats' = 'cheats'
    'hook-execution' = 'hook-execution'; 'patch-execution' = 'patch-execution'
    'native-hooks' = 'hooks,hook-execution,patch-execution'; 'guest-entry' = 'selftest,interrupt'; 'reveal-full-map' = 'map-points'
    'hermes-unlock' = 'patch-execution'; 'pit-unlock' = 'patch-execution'; 'title-patches' = 'patch-execution'; 'skip-intro' = 'patch-execution'
    'controller-prompts' = 'patch-execution'; 'ultrawide' = 'patch-execution'; 'patch-tests' = 'patch-execution'
}

# -AndroidTests -Filter: the Android groups the patterns name, and the FEX programs of the android-fex group when they name a
# feature the device tests. Unmatched lists the patterns that name neither. Fex is $null when the whole android-fex group runs.
function Resolve-AndroidFilter([string[]]$Patterns, [string[]]$GroupNames, $Programs) {
    $groups = New-Object System.Collections.Generic.List[string]
    $fex = New-Object System.Collections.Generic.List[string]
    $unmatched = New-Object System.Collections.Generic.List[string]
    foreach ($pattern in $Patterns) {
        $named = @($GroupNames | Where-Object { $_ -like $pattern })
        $features = @($Programs.Keys | Where-Object { $_ -like $pattern })
        if ($named.Count) { foreach ($name in $named) { if (-not $groups.Contains($name)) { $groups.Add($name) } } }
        elseif ($features.Count) { foreach ($feature in $features) { foreach ($program in ($Programs[$feature] -split ',')) { if (-not $fex.Contains($program)) { $fex.Add($program) } } } }
        else { $unmatched.Add($pattern) }
    }
    $whole = $groups.Contains('android-fex')
    if ($fex.Count -and -not $whole) { $groups.Add('android-fex') }
    return [pscustomobject]@{ Groups = $groups.ToArray(); Fex = $(if ($whole -or -not $fex.Count) { $null } else { $fex.ToArray() }); Unmatched = $unmatched.ToArray() }
}

# What the groups contend for, and what is expected of them. Resources: wsl (the Linux distribution), gpu (the GPU build
# tree), net (loopback servers and ports), device (the connected Android device); a group needing one waits for the groups that hold it, in the order of the list.
# Alone: groups that measure real time or stress threads run when nothing else runs. Seconds: a first-run estimate (the
# measured run of the whole suite); the history of passing runs replaces it.
$groupSchedule = @{
    'controller-icons' = @{ Seconds = 680 }
    'clang-cache' = @{ Seconds = 60 }
    'install' = @{ Seconds = 400; Resources = 'wsl' }
    'ultrawide' = @{ Seconds = 155 }
    'sos-b8sl6n' = @{ Seconds = 60 }
    'crossplay' = @{ Seconds = 330; Resources = 'wsl', 'net', 'device'; Alone = $true }
    'device-lost' = @{ Seconds = 145 }
    'pit-unlock' = @{ Seconds = 125 }
    'linkage' = @{ Seconds = 125; Resources = 'wsl' }
    'linux-toolchain' = @{ Seconds = 90; Resources = 'wsl' }
    'skip-intro' = @{ Seconds = 100 }
    'settings-dialog' = @{ Seconds = 90 }
    'stream' = @{ Seconds = 76; Resources = 'net'; Alone = $true }
    'supported-builds' = @{ Seconds = 67 }
    'image-glyphs' = @{ Seconds = 51 }
    'build-graph' = @{ Seconds = 47; Resources = 'gpu' }
    'pit-online-native' = @{ Seconds = 41; Resources = 'net' }
    'exit-game' = @{ Seconds = 39 }
    'skip-dialogue' = @{ Seconds = 35 }
    'leaderboards' = @{ Seconds = 34; Resources = 'net' }
    'cheats' = @{ Seconds = 33 }
    'native-hooks' = @{ Seconds = 30 }
    'android-fex' = @{ Seconds = 45; Resources = 'device' }
    'build-contract' = @{ Seconds = 32 }
    'controller-prompts' = @{ Seconds = 31 }
    'recomplauncher-prepare' = @{ Seconds = 30 }
    'build-evidence' = @{ Seconds = 29 }
    'online-overlay' = @{ Seconds = 25; Resources = 'net' }
    'controller-database' = @{ Seconds = 24 }
    'redzone' = @{ Seconds = 23 }
    'image-reuse' = @{ Seconds = 16 }
    'recomplauncher-updater' = @{ Seconds = 15 }
    'graphics-state' = @{ Seconds = 14 }
    'pad-input' = @{ Seconds = 13 }
    'gpu-production-link' = @{ Seconds = 13; Resources = 'gpu' }
    'online' = @{ Seconds = 12; Resources = 'net' }
    'lobby-worker' = @{ Seconds = 15; Resources = 'net' }
    'tiled-ownership' = @{ Seconds = 11; Resources = 'gpu' }
    'online-instance' = @{ Seconds = 7; Resources = 'net' }
    'updater' = @{ Seconds = 30; Resources = 'net' }
    'crash-report' = @{ Seconds = 20; Resources = 'net' }
    'android-bug-report' = @{ Seconds = 60; Resources = 'net' }
    'android-parity' = @{ Seconds = 20; Resources = 'net' }
    'intel-gen9-render' = @{ Seconds = 120; Resources = 'gpu' }
    'vulkan-compat-gpu' = @{ Seconds = 20; Resources = 'gpu' }
    'cpu-compat' = @{ Seconds = 30; Resources = 'wsl', 'gpu' }
    'interpolation-spirv' = @{ Seconds = 30; Resources = 'wsl', 'gpu' }
    'gpu-crash-trace' = @{ Seconds = 20; Resources = 'wsl' }
    'validation' = @{ Seconds = 60; Resources = 'wsl' }
    'runner-performance' = @{ Seconds = 70 }
    'posix-sigpipe' = @{ Resources = 'wsl' }
    'posix-fault-signal' = @{ Resources = 'wsl'; Alone = $true }
    'appimage-libs' = @{ Resources = 'wsl' }
    'remote-play-linux' = @{ Resources = 'wsl' }
    'trophies-linux' = @{ Resources = 'wsl' }
    'linux-main-stack' = @{ Resources = 'wsl' }
    'sos-plteys' = @{ Resources = 'wsl' }
    'sos-4eccug' = @{ Resources = 'wsl' }
    'intel-arc-linux' = @{ Resources = 'wsl' }
    'frame-stall' = @{ Resources = 'wsl'; Alone = $true }
    'android-tutorial-freeze' = @{ Seconds = 150; Resources = 'wsl'; Alone = $true }
    'map-screenshots' = @{ Resources = 'wsl'; Alone = $true }
    'thread-runtime' = @{ Alone = $true }
    'gc-suspend' = @{ Alone = $true }
    'equeue-lifetime' = @{ Alone = $true }
    'umtx' = @{ Alone = $true }
    'pthread-sched' = @{ Alone = $true }
    'runtime-hot-path' = @{ Alone = $true }
    'runtime-log' = @{ Alone = $true }
    'frame-pacing' = @{ Alone = $true }
}
$unknownSchedule = @($groupSchedule.Keys | Where-Object { $name = $_; -not @($steps | Where-Object { $_.Name -eq $name }).Count })
function Get-GroupSchedule([string]$Name) {
    $entry = $groupSchedule[$Name]
    $get = { param($key, $default) if ($entry -and $entry.ContainsKey($key)) { $entry[$key] } else { $default } }
    return [pscustomobject]@{ Resources = @(& $get 'Resources' @()); Alone = [bool](& $get 'Alone' $false); Seconds = [double](& $get 'Seconds' 20) }
}

if ($List) {
    foreach ($step in $steps) {
        $plan = Get-GroupSchedule $step.Name
        $lane = (@($plan.Resources) + @(if ($plan.Alone) { 'alone' })) -join ','
        Write-Host ('{0,-30} {1,-6} {2,-9} {3}' -f $step.Name, $step.Scope, $lane, $step.Title)
    }
    Write-Host "$($steps.Count) groups"
    if ($unknownSchedule.Count) { Write-Host "groupSchedule names groups that do not exist: $($unknownSchedule -join ', ')" -ForegroundColor Red; exit 1 }
    Write-Host "Without -Full: $($focus -join ', ')"
    exit 0
}
if ($GroupWorker) {
    $steps = @($steps | Where-Object { $_.Name -eq $GroupWorker })
    if ($steps.Count -ne 1) { Write-Host "No group named $GroupWorker" -ForegroundColor Red; exit 2 }
}
$allCount = $steps.Count
$patterns = @($Filter | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
if (-not $GroupWorker) { $env:SOS_FEX_ONLY = $null }
$androidNames = @($steps | Where-Object { $name = $_.Name; @($androidGroups | Where-Object { $name -like $_ }).Count } | ForEach-Object { $_.Name })
$resolved = $null
if ($AndroidTests -and $patterns.Count -and -not $GroupWorker) {
    $resolved = Resolve-AndroidFilter $patterns $androidNames $fexPrograms
    if ($resolved.Unmatched.Count) {
        Write-Host "No Android group or FEX test matches -Filter $($resolved.Unmatched -join ', ') (Android groups: see -List; FEX features: $($fexPrograms.Keys -join ', '))." -ForegroundColor Red
        exit 1
    }
    if ($resolved.Fex) { $env:SOS_FEX_ONLY = $resolved.Fex -join ',' }
}
$allSteps = @($steps)
$selection = @(if ($GroupWorker) { } elseif ($resolved) { $resolved.Groups } elseif ($patterns.Count) { $patterns } elseif ($AndroidTests) { $androidGroups } elseif (-not $Full) { $focus })
if ($selection.Count -gt 0) {
    $steps = @($steps | Where-Object { $name = $_.Name; @($selection | Where-Object { $name -like $_ }).Count -gt 0 })
    if ($steps.Count -eq 0) {
        Write-Host "No group matches -Filter $($patterns -join ', '); see -List." -ForegroundColor Red
        exit 1
    }
    if ($resolved -and $resolved.Fex) { Write-Host "Running android-fex on the device: programs $($resolved.Fex -join ', ')" -ForegroundColor Cyan }
    elseif ($patterns.Count) { Write-Host "Running $($steps.Count) group(s) matching -Filter $($patterns -join ', ')" -ForegroundColor Cyan }
    elseif ($AndroidTests) { Write-Host "Running the $($steps.Count) Android group(s)" -ForegroundColor Cyan }
    else { Write-Host "Running the $($steps.Count) group(s) of the development focus; -Full runs all $allCount" -ForegroundColor Cyan }
}

$environment = [ordered]@{ SDL_VIDEODRIVER = 'dummy'; SDL_AUDIODRIVER = 'dummy'; SOS_GPU_PRODUCTION_CURRENT = $null }
$savedEnvironment = @{}
foreach ($name in $environment.Keys) { $savedEnvironment[$name] = [Environment]::GetEnvironmentVariable($name) }

$jobPolicy = if ($GroupWorker) { Get-TestJobPolicy 1 '' $true } else { Get-TestJobPolicy $TestJobs $env:SOS_TEST_JOBS ([bool]$Sequential) }
if ($jobPolicy.Jobs -gt $steps.Count) { $jobPolicy = Get-TestJobPolicy ([Math]::Max(1, $steps.Count)) '' $false }
$script:Clock = New-ActiveClock
$interactive = -not $GroupWorker -and -not [Console]::IsOutputRedirected -and $Host.Name -eq 'ConsoleHost'
$script:Progress = New-ProgressReporter @($steps | ForEach-Object { $_.Name }) 0 $interactive $(if ($GroupWorker) { { param([string]$Text, [bool]$NoNewline) } } else { {
    param([string]$Text, [bool]$NoNewline)
    if ($NoNewline) { Write-Host $Text -NoNewline } else { Write-Host $Text }
} })
$script:Progress.Jobs = $jobPolicy.Jobs

$historyPath = if ($env:SOS_TEST_HISTORY) { $env:SOS_TEST_HISTORY } else { Join-Path $root 'build\test-history\timings.json' }
$history = if ($GroupWorker) { $null } else { New-TestHistory $historyPath }
if (-not $GroupWorker) {
    $script:Progress.Estimates = @{}
    foreach ($step in $steps) {
        $plan = Get-GroupSchedule $step.Name
        $script:Progress.Estimates[$step.Name] = [double](Get-DurationEstimate $history 'windows' 'groups' $step.Name $plan.Seconds).Seconds
        if ($plan.Alone) { $script:Progress.Alone[$step.Name] = $true }
    }
}

# Runs one group's block in its own isolated temp folder with fresh counters. Residue left behind stops the run.
function Invoke-StepBlock($Step) {
    $script:GroupChecks = [long]0
    $script:CurrentStep = $Step
    $script:GroupLines.Clear()
    $script:GroupCodes.Clear()
    $script:GroupTimedOut = $false
    $script:GroupCleanup = $null
    $residue = $null
    $script:GroupCancelled = $false
    if ($GroupWorker -and (Test-GroupCancelled)) {
        $script:GroupCancelled = $true
        return [pscustomobject]@{ Result = (Result 'SKIPPED' 'cancelled before it started'); Residue = $null }
    }
    $script:GroupVerdict = $null
    $script:GroupLog = if ($GroupWorker) { '' } else { $Step.Name }
    try { $result = Invoke-SosIsolatedTemp 'group' { $script:GroupVerdict = & $Step.Block | Select-Object -Last 1; $script:GroupVerdict } $script:WorkerGroupTemp { $script:GroupTimedOut } | Select-Object -Last 1 }
    catch {
        if ($_.Exception.Message -eq $script:CancelMarker) {
            $script:GroupCancelled = $true
            return [pscustomobject]@{ Result = (Result 'SKIPPED' 'cancelled by the run'); Residue = $null }
        }
        if ($_.Exception.Message -match '^(could not remove|test residue left in|refusing to remove|unsafe test director|unexpected contents in test directory|reparse point in test directory)') { $residue = $_.Exception.Message }
        $first = @(if ($script:GroupVerdict -and $script:GroupVerdict.State -eq 'FAIL') { $script:GroupVerdict.Reason; $script:GroupLines | Where-Object { $_ -match '^\s*(\[fail\s*\]|FAIL|TIMEOUT)' } | Select-Object -First 1 | ForEach-Object { $_.Trim() } })
        $result = Result 'FAIL' $(if ($first.Count) { "$($first -join ': '); then $($_.Exception.Message)" } else { "the group could not run: $($_.Exception.Message)" })
    } finally { $script:GroupLog = '' }
    if (-not $residue -and $script:GroupCleanup) { $residue = $script:GroupCleanup }
    return [pscustomobject]@{ Result = $result; Residue = $residue }
}

function Write-StateLine($Result) {
    switch ($Result.State) {
        'PASS' { Write-Host '    PASS' -ForegroundColor Green }
        'FAIL' { Write-Host "    FAIL: $($Result.Reason)" -ForegroundColor Red }
        default { Write-Host "    SKIPPED: $($Result.Reason)" -ForegroundColor Yellow }
    }
}

# The fingerprint the result cache holds for a group: what lets a later run tell whether this result still describes the same inputs.
function Get-CoverageKey([string]$Name) {
    $cache = Get-Variable groupCache -Scope Script -ErrorAction SilentlyContinue
    if ($cache -and $cache.Value.ContainsKey($Name) -and $cache.Value[$Name].Print.Key) { return "|key=$($cache.Value[$Name].Print.Key)" }
    return ''
}

# The lines scripts\feature_coverage.py reads: the group's result and the hook and FEXCore results it printed.
function Add-CoverageResult([string]$Name, [string]$Status, $Lines = @()) {
    $states = @{ passed = 'PASS'; failed = 'FAIL'; crashed = 'CRASH'; timeout = 'TIMEOUT'; skipped = 'SKIPPED'; blocked = 'BLOCKED'; interrupted = 'INTERRUPTED' }
    $script:CoverageLines.Add("GROUP|$Name|$($states[$Status])$(Get-CoverageKey $Name)")
    foreach ($line in $Lines) { if ("$line" -match '^\s*(HOOK|FEX|PATCHED)\|') { $script:CoverageLines.Add("$line".Trim()) } }
}

function Write-SuspensionNote([string]$Name, [double]$Before) {
    $asleep = $script:Clock.Suspended.TotalSeconds - $Before
    if ($asleep -le 0) { return }
    $note = "NOTE: the computer was suspended for $([int]$asleep) s while this group ran; that time counts against no limit"
    Write-Host "    $note" -ForegroundColor Yellow
    if ($script:SuiteLogDir) { Write-SuiteLog $Name @($note) }
}

function Add-GroupHistory([string]$Name, [string]$State, [double]$Seconds, $Checks) {
    if ($history) { $null = Add-TimingSample $history (Get-TimingKey 'windows' 'groups' $Name) $State $Seconds $Checks }
}

# What a group ended as: PASS, FAIL, CLEANUP (its checks reported no failure, removing its temporary files failed), BLOCKED (never
# started) or INTERRUPTED (stopped while running). Only FAIL is a failure of the checks.
function Add-GroupOutcome([string]$Name, [string]$Scope, [string]$State) {
    $script:Outcomes.Add([pscustomobject]@{ Name = $Name; Scope = $Scope; Passed = ($State -eq 'PASS'); State = $State })
}

# A group that did not finish: reported in the suite log and the validation markers, never as a pass or a failure.
# Status 'interrupted' keeps the time it ran and the output it had printed.
function Report-GroupNotRun([string]$Name, [string]$Status, [string]$Reason, [double]$Seconds = 0, [string[]]$Lines = @()) {
    Add-GroupOutcome $Name ($steps | Where-Object { $_.Name -eq $Name } | Select-Object -First 1).Scope $Status.ToUpperInvariant()
    Add-CoverageResult $Name $Status
    if ($script:SuiteLogDir) {
        Write-SuiteLog $Name (@($Lines) + @("$($Status.ToUpperInvariant()): $Reason"))
        Write-ResultMarker 'result' 'windows' $Status $Seconds $Name $Reason
    }
}

# What the preparation is doing, for the progress of the run that shows it: at most twice a second.
$script:PreparedAt = [Diagnostics.Stopwatch]::StartNew()
$script:PreparingStage = ''
$script:StageStarted = 0.0
$script:StageShown = 0.0
function Write-Preparation([string]$Stage, [int]$Done = 0, [int]$Total = 0) {
    $now = $script:PreparedAt.Elapsed.TotalSeconds
    if ($Stage -ne $script:PreparingStage) { $script:PreparingStage = $Stage; $script:StageStarted = $now } elseif ($now - $script:StageShown -lt 0.5) { return }
    $script:StageShown = $now
    $left = if ($Done -gt 0) { ' (~{0:0} s left)' -f [Math]::Ceiling(($now - $script:StageStarted) / $Done * ($Total - $Done)) } else { '' }
    Write-Marker "@@sos-running|preparing: $Stage$(if ($Total) { " $Done/$Total$left" })"
}

function Write-RunningGroups($Workers) { if ($Workers.Count) { Write-Marker "@@sos-running|$(@($Workers | ForEach-Object { $_.Step.Name }) -join ', ')" } }

# The static audit of the scripts the selected groups run: a stale mutation anchor, a missing file or an include that exists
# nowhere fails its group now, in seconds, instead of after its compiles.
$auditFailures = @{}
if (-not $GroupWorker) {
    $stepScripts = @{}
    foreach ($step in $steps) { $stepScripts[$step.Name] = @(Get-GroupScripts $root $step) }
    $linuxGroups = @($steps | Where-Object { Test-UsesLinuxToolchain $_.Block.ToString() $stepScripts[$_.Name] } | ForEach-Object { $_.Name })
    $checkLinux = $linuxGroups.Count -and (Find-LinuxDistro)
    if ($checkLinux) { Start-LinuxToolchainCheck }
    $scriptsToAudit = @($stepScripts.Values | ForEach-Object { $_ } | Select-Object -Unique)
    if ($scriptsToAudit.Count) {
        $auditClock = [System.Diagnostics.Stopwatch]::StartNew()
        $findings = @(Invoke-HarnessAudit $root $scriptsToAudit $null { param($done, $total) Write-Preparation 'static audit' $done $total })
        foreach ($step in $steps) {
            $leaves = @($stepScripts[$step.Name] | ForEach-Object { Split-Path $_ -Leaf })
            $own = @($findings | Where-Object { $leaves -contains $_.Script })
            if ($own.Count) { $auditFailures[$step.Name] = @($own | ForEach-Object { Format-AuditFinding $_ }) }
        }
        Write-Host ("Static audit of {0} script(s): {1} stale finding(s) in {2:0.0} s" -f $scriptsToAudit.Count, $findings.Count, $auditClock.Elapsed.TotalSeconds) -ForegroundColor $(if ($findings.Count) { 'Red' } else { 'DarkGray' })
    }
}

# The fingerprint of every selected group and what the store holds for it. Nothing is cached in a worker, with the cache off, or
# for a group whose inputs cannot all be read.
$groupCache = @{}
$runnerFunctions = @('Result', 'Get-GroupStatus', 'New-KeptLines', 'Add-NativeLines', 'Invoke-Native', 'Get-SupportedBuilds', 'Test-BuildCoverage', 'Add-GroupEvidence', 'Get-GroupResult', 'Invoke-Helper', 'Invoke-Helpers',
    'Invoke-PythonCheck', 'Invoke-CoverageCheck', 'Invoke-LifecycleArea', 'Invoke-GitWhitespace', 'Invoke-StepBlock')
$script:CacheStats = [ordered]@{ Cached = 0; Reused = 0; Ran = 0 }
$runnerDigest = ''
function Get-StepFingerprint($Step, $Policy) { return (Get-GroupFingerprint $root $Step.Name 'host' $Step.Block.ToString() @($stepScripts[$Step.Name]) $Policy $runnerDigest) }
if (-not $GroupWorker -and (Get-TestCacheMode) -ne 'off') {
    $cacheClock = [System.Diagnostics.Stopwatch]::StartNew()
    $runnerDigest = Get-RunnerDigest $PSCommandPath $runnerFunctions
    Write-Preparation 'working tree'
    $null = Get-TreeManifest $root
    $done = 0
    # The groups that wait for the answer of UbuntuBuild come last: it is asked while the others are read.
    foreach ($step in @($steps | Where-Object { $linuxGroups -notcontains $_.Name }) + @($steps | Where-Object { $linuxGroups -contains $_.Name })) {
        Write-Preparation 'fingerprints' $done $steps.Count
        $done++
        if ($auditFailures.ContainsKey($step.Name)) { continue }
        $plan = Get-GroupSchedule $step.Name
        $files = @($stepScripts[$step.Name])
        $texts = @($files | Where-Object { Test-Path -LiteralPath $_ } | ForEach-Object { [IO.File]::ReadAllText($_) })
        $policy = Get-GroupCachePolicy $step.Name $step.Scope $plan $step.Block.ToString() $texts
        $print = Get-StepFingerprint $step $policy
        $scope = [pscustomobject]@{ Key = $print.ScopeKey; Root = $root; Manifest = (Get-TreeManifest $root) }
        $found = if ($print.Key) { Find-GroupResult $step.Name $print.Key $policy $print.Parts $scope } else { [pscustomobject]@{ Kind = ''; Record = $null; Reason = $print.Why; Last = $null } }
        $groupCache[$step.Name] = [pscustomobject]@{ Policy = $policy; Print = $print; Found = $found }
    }
    $reuse = @($steps | Where-Object { $groupCache.ContainsKey($_.Name) -and $groupCache[$_.Name].Found.Kind })
    Write-Host ("Result cache ({0}): {1} of {2} group(s) reusable, {3} to run; fingerprints in {4:0.0} s" -f (Get-TestCacheMode), $reuse.Count, $steps.Count, ($steps.Count - $reuse.Count), $cacheClock.Elapsed.TotalSeconds) -ForegroundColor DarkGray
    $reasons = @{}
    foreach ($step in $steps) {
        if (-not $groupCache.ContainsKey($step.Name) -or $groupCache[$step.Name].Found.Kind) { continue }
        $why = "$($groupCache[$step.Name].Found.Reason)"
        if (-not $reasons.ContainsKey($why)) { $reasons[$why] = New-Object System.Collections.Generic.List[string] }
        $reasons[$why].Add($step.Name)
    }
    foreach ($why in @($reasons.Keys | Sort-Object)) { Write-Host ("  runs ({0}): {1}" -f $why, ($reasons[$why] -join ', ')) -ForegroundColor DarkGray }
}
# A Linux compiler that cannot build stops the run here, not after the groups that do not need it.
if (-not $GroupWorker -and $checkLinux) {
    Write-Preparation 'Linux toolchain'
    $toolchain = Get-LinuxToolchain
    $toolchain.Lines | ForEach-Object { Write-Host $_ -ForegroundColor $(if ($toolchain.Passed) { 'DarkGray' } else { 'Red' }) }
    if (-not $toolchain.Passed) {
        Write-Host "  [fail] FAIL: Linux toolchain: $($toolchain.Reason). No group was started; these need it: $($linuxGroups -join ', ')" -ForegroundColor Red
        exit 1
    }
}

$script:PhaseLines = New-Object System.Collections.Generic.List[string]
$script:PhaseIndex = @{}
function Add-PhaseLines($Lines) {
    foreach ($line in @($Lines)) {
        if ("$line" -notmatch '^(HOST|BUILD)-PHASES\|([^|]*)\|') { continue }
        $tag = "$($Matches[1])|$($Matches[2])"
        if ($script:PhaseIndex.ContainsKey($tag)) { $script:PhaseLines[$script:PhaseIndex[$tag]] = "$line".Trim() }
        else { $script:PhaseIndex[$tag] = $script:PhaseLines.Count; $script:PhaseLines.Add("$line".Trim()) }
    }
}
if ($PrepareOnly) {
    # What tests\runner_performance_tests.ps1 measures: everything before the first group, which is not started.
    Write-Host ('PREPARATION|seconds={0}|groups={1}|scripts={2}|git={3}|hashed={4}|hashed-bytes={5}|stamped={6}|texts={7}|records={8}' -f $script:PreparedAt.Elapsed.TotalSeconds.ToString('0.00', [Globalization.CultureInfo]::InvariantCulture),
        $steps.Count, $scriptsToAudit.Count, $script:CacheWork.Git, [SosContent]::Hashed, [SosContent]::HashedBytes, [SosContent]::Stamped, [SosContent]::Scanned, $script:CacheWork.Records)
    Write-Host 'Preparation only: no group was run'
    exit $(if ($auditFailures.Count) { 1 } else { 0 })
}
if (-not $GroupWorker -and (Get-TestCacheMode) -ne 'off') { $null = Invoke-DueCachePrune }
function Get-CachedHit([string]$Name) { return ($groupCache.ContainsKey($Name) -and $groupCache[$Name].Found.Kind) }

function Complete-AuditFailure($Step) {
    $lines = @($auditFailures[$Step.Name])
    Write-Step ('[{0}] {1}' -f $(if ($Step.Scope -eq 'build') { 'builds' } else { 'host' }), $Step.Title)
    $lines | ForEach-Object { Write-Host "    $_" }
    $reason = "the static audit found $($lines.Count) stale reference(s) in the group's scripts; it was not started"
    Write-Host "    FAIL: $reason" -ForegroundColor Red
    Add-GroupOutcome $Step.Name $Step.Scope 'FAIL'
    Add-CoverageResult $Step.Name 'failed'
    if ($script:SuiteLogDir) {
        Write-SuiteLog $Step.Name (@($lines) + @("FAIL: $reason"))
        Write-ResultMarker 'result' 'windows' 'failed' 0 $Step.Name $reason
    }
}

# The fingerprint of every group as of now, and whether the result cache would reuse a pass: what an earlier run's results must match to be shown again.
function Write-CoverageKeys($Groups, [string]$Path) {
    $digest = Get-RunnerDigest $PSCommandPath $runnerFunctions
    $lines = foreach ($step in $Groups) {
        try {
            $files = @(Get-GroupScripts $root $step)
            $texts = @($files | Where-Object { Test-Path -LiteralPath $_ } | ForEach-Object { [IO.File]::ReadAllText($_) })
            $policy = Get-GroupCachePolicy $step.Name $step.Scope (Get-GroupSchedule $step.Name) $step.Block.ToString() $texts
            $print = Get-GroupFingerprint $root $step.Name 'host' $step.Block.ToString() $files $policy $digest
            if (-not $print.Key) { continue }
            $found = Find-GroupResult $step.Name $print.Key $policy $print.Parts ([pscustomobject]@{ Key = $print.ScopeKey; Root = $root; Manifest = (Get-TreeManifest $root) })
            "KEY|$($step.Name)|$($print.Key)|$(if ($found.Kind) { 1 } else { 0 })"
        } catch { }
    }
    [IO.File]::WriteAllText($Path, ((@($lines) -join "`n") + "`n"), (New-Object Text.UTF8Encoding($false)))
}

function Get-RunName {
    $folder = if ($script:SuiteLogDir) { Split-Path (Split-Path $script:SuiteLogDir -Parent) -Leaf } else { '' }
    if ($folder -match '^run_\d+$') { return $folder }
    return 'a direct run'
}

# What a passing group stores so that a later run can show it again: the lines it printed, its evidence and coverage lines.
function Save-GroupResult($Step, [string[]]$Display, [string[]]$GroupLines, $Evidence, [double]$Seconds, $Checks, [string]$DepsFile = '') {
    $cache = $groupCache[$Step.Name]
    if (-not $cache -or -not $cache.Print.Key) { return }
    $deps = if ($DepsFile -and $cache.Policy.Scoped) { Read-ScopedDependencies $DepsFile $root (Get-TreeManifest $root) } else { $null }
    $same = Test-InputsKept (Get-TreeManifest $root) $cache.Print { Get-StepFingerprint $Step $cache.Policy } $DepsFile $deps
    if ($DepsFile) { Remove-CacheFile $DepsFile }
    if (-not $same) { Write-Host '    NOTE: its inputs changed while it ran; the result is not kept for later runs' -ForegroundColor Yellow; return }
    $stored = [ordered]@{
        key = $cache.Print.Key; parts = $cache.Print.Parts; group = $Step.Name; session = (Get-TestSession); run = (Get-RunName)
        created = (Get-CreatedStamp).created; createdText = (Get-CreatedStamp).createdText; seconds = [Math]::Round($Seconds, 1); checks = $Checks
        display = @($Display | Select-Object -First 400); lines = @($GroupLines | Select-Object -First 4000)
        evidence = @($Evidence | ForEach-Object { [ordered]@{ Group = $_.Group; Scope = $_.Scope; Passed = $_.Passed; Cleanup = [bool]$_.Cleanup; Kind = $_.Kind; Build = $_.Build; State = $_.State; Detail = $_.Detail } })
        coverage = @($GroupLines | Where-Object { "$_" -match '^\s*(HOOK|FEX|PATCHED)\|' } | ForEach-Object { "$_".Trim() })
    }
    if ($deps) { $stored['scopeKey'] = $cache.Print.ScopeKey; $stored['deps'] = $deps }
    $null = Save-GroupRecord $Step.Name $stored
}

# A group whose passing result is still valid: shown from the store, not run. A result made earlier in this validation run
# is a PASS (it did run now); one of an earlier run is a CACHED PASS and is marked everywhere it is reported.
function Complete-CachedGroup($Step) {
    $found = $groupCache[$Step.Name].Found
    $record = $found.Record
    $now = $found.Kind -eq 'session'
    $origin = if ($record.run) { "$($record.run)" } else { 'an earlier run' }
    Write-Step ('[{0}] {1}' -f $(if ($Step.Scope -eq 'build') { 'builds' } else { 'host' }), $Step.Title)
    foreach ($line in @($record.display)) { Write-Host "$line" -ForegroundColor DarkGray }
    $inputs = if ($found.Scoped) { "the inputs it reads ($(@($record.deps.files).Count) files) are unchanged although the tree is not" } else { 'same inputs' }
    $detail = if ($now) { "already run in this validation run ($origin)" } else { "evidence of $origin, $($record.createdText); $inputs, not run now" }
    Write-Host ("    {0}: {1}" -f $(if ($now) { 'PASS' } else { 'CACHED PASS' }), $detail) -ForegroundColor $(if ($now) { 'Green' } else { 'Cyan' })
    foreach ($item in @($record.evidence)) { if ($item) { $script:EvidenceRecords.Add($item) } }
    Add-GroupOutcome $Step.Name $Step.Scope 'PASS'
    $script:CoverageLines.Add("GROUP|$($Step.Name)|PASS$(Get-CoverageKey $Step.Name)$(if (-not $now) { "|cached=$origin|at=$($record.createdText)" })")
    foreach ($line in @($record.coverage)) { $script:CoverageLines.Add("$line") }
    if ($script:SuiteLogDir) {
        Write-SuiteLog $Step.Name (@($record.lines | ForEach-Object { "$_" }) + @("$(if ($now) { 'PASS' } else { 'CACHED PASS' }): $detail"))
        Write-ResultMarker 'result' 'windows' $(if ($now) { 'passed' } else { 'cached' }) 0 $Step.Name $detail
    }
    if ($now) { $script:CacheStats.Reused++ } else { $script:CacheStats.Cached++ }
    Add-ProgressReused $script:Progress $Step.Name $(if ($now) { 'REUSED' } else { 'CACHED' }) $script:Clock.Elapsed.TotalSeconds
}

# Starts a group as a worker process of this script: its output is read without blocking.
function Start-GroupWorker($Step) {
    $arguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $PSCommandPath, '-GroupWorker', $Step.Name, '-TimeoutSeconds', "$TimeoutSeconds") + @(if ($Detail) { '-Detail' })
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $shell
    $info.Arguments = ConvertTo-ArgumentString $arguments
    $info.StandardOutputEncoding = [Text.Encoding]::UTF8
    $info.StandardErrorEncoding = [Text.Encoding]::UTF8
    $info.WorkingDirectory = $root
    $info.EnvironmentVariables['SOS_TEST_PROGRESS'] = '1'
    $depsFile = ''
    if ($groupCache.ContainsKey($Step.Name) -and $groupCache[$Step.Name].Policy.Scoped) {
        $depsFile = Get-DepsFilePath $Step.Name
        Remove-CacheFile $depsFile
        $info.EnvironmentVariables['SOS_DEPS_FILE'] = $depsFile
    }
    $owner = Set-ChildEnvironment $info $shell
    $groupDir = New-SosTestDirectory 'group'
    $info.EnvironmentVariables['SOS_GROUP_TEMP'] = $groupDir
    $info.EnvironmentVariables['SOS_CANCEL_FILE'] = $script:CancelFile
    try { $child = Start-ChildProcess $info -Lines -KeepDescendants } catch { Remove-SosTestDirectory $groupDir; throw }
    $process = $child.Process
    $process | Add-Member -NotePropertyName SosOwner -NotePropertyValue $owner
    return [pscustomobject]@{ Step = $Step; GroupDir = $groupDir; Forced = $false; Finished = $false; ScratchError = ''; DepsFile = $depsFile; Child = $child; Process = $process; TimedOut = $false
                              Lines = (New-Object System.Collections.Generic.List[string]); Printed = (New-KeptLines); Started = $script:Clock.Elapsed.TotalSeconds; Suspended = $script:Clock.Suspended.TotalSeconds }
}

# Takes what the worker printed so far: the output of its programs goes to the log of the group, the rest into its lines. True once
# it ended and everything was read.
function Read-GroupWorker($Worker) {
    $batch = $Worker.Child.TakeLines()
    if ($batch.Count) {
        $own = [string[]]@($batch -cnotlike "$($script:PartialLinePrefix)*")
        $printed = [string[]]@(Get-WorkerPartialLines $batch)
        if ($own.Count) { $Worker.Lines.AddRange($own) }
        if ($printed.Count) { $Worker.Printed.AddRange($printed); Write-SuiteLog $Worker.Step.Name $printed }
    }
    return $Worker.Child.Finished($SosDrainMilliseconds)
}

# Reads a worker that was ended until its output is complete, for a bounded time.
function Read-EndedWorker($Worker) {
    $limit = $script:Clock.Elapsed.TotalSeconds + 2 * $SosDrainMilliseconds / 1000
    while (-not (Read-GroupWorker $Worker) -and $script:Clock.Elapsed.TotalSeconds -lt $limit) { $Worker.Child.WaitActivity(20) }
}

# The folder a worker was given is this run's: once its tree is gone, what is left in it is emptied by the same checked removal that
# refuses links, .git and .claude. Returns the failure text, or '' when the folder is gone.
function Remove-WorkerScratch($Worker, [bool]$Contents) {
    try {
        if ($Contents) { Remove-SosTestDirectory $Worker.GroupDir -AllowSubdirectories -ClearReadOnly } else { Remove-SosTestDirectory $Worker.GroupDir }
        return ''
    } catch { return "$($_.Exception.Message)" }
}

# Asks the workers to stop, waits a bounded time for them to end through their own cleanup, then ends the trees of the ones that did
# not. Finished marks the ones that had ended or still delivered their own result: the caller reports that result. $Reap empties the
# folders of the workers that were stopped; a safety stop, or residue one of them reported, deletes nothing.
$script:CancelGraceSeconds = 8
$graceSetting = 0
if ([int]::TryParse("$env:SOS_CANCEL_GRACE_SECONDS", [ref]$graceSetting) -and $graceSetting -ge 1 -and $graceSetting -le 60) { $script:CancelGraceSeconds = $graceSetting }
function Stop-GroupWorkers($Workers, [bool]$Reap) {
    $list = @($Workers)
    if (-not $list.Count) { return }
    foreach ($worker in $list) { $worker.Finished = $worker.Process.HasExited }
    if ($script:CancelFile) { try { [IO.File]::WriteAllText($script:CancelFile, 'stop') } catch { $null = $_ } }
    $deadline = $script:Clock.Elapsed.TotalSeconds + $script:CancelGraceSeconds
    while ($script:Clock.Elapsed.TotalSeconds -lt $deadline -and @($list | Where-Object { -not $_.Process.HasExited }).Count) {
        foreach ($worker in $list) { $null = Read-GroupWorker $worker }
        Start-Sleep -Milliseconds 50
    }
    foreach ($worker in $list) {
        $worker.Forced = -not $worker.Process.HasExited
        if ($worker.Forced) { Stop-NativeTree $worker.Process }
        Read-EndedWorker $worker
        $record = Read-WorkerRecord @($worker.Lines)
        if ($record) { $worker.Finished = -not $record.Cancelled }
        if ($record -and $record.Residue) { $Reap = $false }
    }
    foreach ($worker in $list) {
        if ($Reap) {
            $worker.ScratchError = Remove-WorkerScratch $worker $true
            if ($worker.ScratchError) { $script:SafetyStop = $worker.ScratchError }
        }
    }
}

# Takes an ended worker out of the running ones and reports its own result. Residue is a safety stop even when the run is already stopping.
function Complete-RunningWorker($Worker) {
    [void]$running.Remove($Worker)
    Clear-ProgressLine $script:Progress
    $done = Complete-GroupWorker $Worker
    if ($done.Result.State -eq 'FAIL') { $script:failed++ }
    $label = if ($done.Result.State -in 'PASS', 'FAIL') { $done.Result.State } else { 'SKIPPED' }
    Complete-ProgressBackground $script:Progress $Worker.Step.Name $label $script:Clock.Elapsed.TotalSeconds $done.Checks
    if ($done.Result.State -eq 'PASS' -and $Worker.Step.Name -eq 'gpu-production-link') { $env:SOS_GPU_PRODUCTION_CURRENT = '1' }
    if ($done.Residue) {
        Write-Host "Stopped: $($done.Residue). Nothing was deleted; inspect it before the next run." -ForegroundColor Red
        $script:SafetyStop = "$($done.Residue)"
        if (-not $script:stopReason) { $script:stopReason = 'not run: a group left test residue; the run stopped before it' }
    } elseif ($FailFast -and $done.Result.State -eq 'FAIL' -and -not $script:stopReason) { $script:stopReason = "not run: -FailFast stopped the run after '$($Worker.Step.Name)' failed" }
}

# The ending of a group worker: its record, or a failure when it ended without one.
function Complete-GroupWorker($Worker) {
    $step = $Worker.Step
    $seconds = $script:Clock.Elapsed.TotalSeconds - $Worker.Started
    $record = Read-WorkerRecord @($Worker.Lines)
    $lines = @(Get-WorkerDisplayLines @($Worker.Lines))
    $code = if ($Worker.TimedOut) { 124 } else { $Worker.Child.ExitCode }
    $left = @(Stop-LeftProcesses $Worker.Child)
    if ($left.Count) { $lines += "    NOTE: ended what the group left running: $($left -join ', ')" }
    $Worker.Child.Dispose()
    $script:CacheStats.Ran++
    if ($record) {
        $result = Result $record.State $(if ($record.Reason) { "$($record.Reason)" } else { '' })
        $status = "$($record.Status)"
        foreach ($item in @($record.Skipped)) { if ($item) { $script:Skipped.Add("$item") } }
        foreach ($item in @($record.Data)) { if ($item) { $script:DataUnavailable.Add("$item") } }
        foreach ($item in @($record.Evidence)) { if ($item) { $script:EvidenceRecords.Add($item) } }
        $checks = if ($record.Checks -gt 0) { [long]$record.Checks } else { $null }
        $residue = if ($record.Residue) { "$($record.Residue)" } else { $null }
        $groupLines = @($record.Lines | ForEach-Object { "$_" })
    } else {
        $reason = if ($Worker.TimedOut) { "the worker was stopped after $([int]$seconds) s (limit $(4 * $TimeoutSeconds) s)" } else { "the worker ended without a result (exit code $code)" }
        $result = Result 'FAIL' $reason
        $status = if ($Worker.TimedOut) { 'timeout' } else { 'crashed' }
        $checks = $null
        $residue = $null
        $groupLines = $Worker.Printed.ToArray()
        $lines = @($lines) + @($groupLines | Select-Object -Last 20)
        Add-GroupOutcome $step.Name $step.Scope 'FAIL'
    }
    if (-not $residue) {
        $scratch = Remove-WorkerScratch $Worker (-not $record)
        if ($scratch) { $residue = $scratch }
    }
    Write-Step ('[{0}] {1}' -f $(if ($step.Scope -eq 'build') { 'builds' } else { 'host' }), $step.Title)
    $lines | ForEach-Object { Write-Host $_ }
    Write-StateLine $result
    Write-SuspensionNote $step.Name $Worker.Suspended
    if ($record) { Add-GroupOutcome $step.Name $step.Scope $(if ($record.Cleanup) { 'CLEANUP' } elseif ($result.State -in 'PASS', 'FAIL') { $result.State } else { 'SKIPPED' }) }
    if ($script:SuiteLogDir) {
        Write-SuiteLog $step.Name (@(if (-not $record) { Get-WorkerDisplayLines @($Worker.Lines) }) + @("$($result.State)$(if ($result.Reason) { ": $($result.Reason)" })"))
        Write-ResultMarker 'result' 'windows' $status $seconds $step.Name $result.Reason
    }
    Add-GroupHistory $step.Name $result.State $seconds $checks
    Add-CoverageResult $step.Name $status $groupLines
    Add-PhaseLines $groupLines
    if ($record -and -not $Worker.TimedOut -and (Test-RecordableResult $record.State $status $record.Skipped $record.Data ([bool]$record.Cleanup) $residue)) {
        Save-GroupResult $step $lines $groupLines @($record.Evidence) $seconds $checks $Worker.DepsFile
    }
    return [pscustomobject]@{ Result = $result; Residue = $residue; Seconds = $seconds; Checks = $checks }
}

$failed = 0
$script:SafetyStop = ''
$finishedRun = $false
$stopReason = ''
$running = $null
$script:CancelFile = ''
$script:ControlDir = $null
if (-not $GroupWorker) { Write-Marker "@@sos-plan|$($steps.Count)" }
try {
    foreach ($name in $environment.Keys) { [Environment]::SetEnvironmentVariable($name, $environment[$name]) }
    if ($GroupWorker) {
        $step = $steps[0]
        $run = Invoke-StepBlock $step
        $result = $run.Result
        $record = [ordered]@{
            State = $result.State; Reason = $result.Reason; Status = $(if ($script:GroupCancelled) { 'interrupted' } else { Get-GroupStatus $result.State }); Cancelled = [bool]$script:GroupCancelled; Checks = $script:GroupChecks
            Residue = $run.Residue; Cleanup = [bool]$script:GroupCleanup; Lines = @($script:GroupLines)
            Skipped = @($script:Skipped); Data = @($script:DataUnavailable)
            Evidence = @($script:EvidenceRecords | ForEach-Object { [ordered]@{ Group = $_.Group; Scope = $_.Scope; Passed = $_.Passed; Cleanup = [bool]$_.Cleanup; Kind = $_.Kind; Build = $_.Build; State = $_.State; Detail = $_.Detail } })
        }
        Write-Host (Format-WorkerRecord $record)
        $failed = if ($result.State -eq 'FAIL') { 1 } else { 0 }
        $finishedRun = $true
    } elseif (-not $jobPolicy.Parallel) {
        foreach ($step in $steps) {
            if ($stopReason) { Report-GroupNotRun $step.Name 'blocked' $stopReason; continue }
            if (Get-CachedHit $step.Name) { Complete-CachedGroup $step; continue }
            $groupStarted = $script:Clock.Elapsed.TotalSeconds
            $suspendedBefore = $script:Clock.Suspended.TotalSeconds
            Write-Marker "@@sos-running|$($step.Name)"
            Start-ProgressGroup $script:Progress $step.Name $script:Clock.Elapsed.TotalSeconds
            if ($auditFailures.ContainsKey($step.Name)) {
                Clear-ProgressLine $script:Progress
                Complete-AuditFailure $step
                $failed++
                Complete-ProgressGroup $script:Progress 'FAIL' $script:Clock.Elapsed.TotalSeconds $null
                if ($FailFast) { $stopReason = "not run: -FailFast stopped the run after '$($step.Name)' failed" }
                continue
            }
            Write-Step ('[{0}] {1}' -f $(if ($step.Scope -eq 'build') { 'builds' } else { 'host' }), $step.Title)
            $skippedBefore = $script:Skipped.Count
            $dataBefore = $script:DataUnavailable.Count
            $depsFile = ''
            if ($groupCache.ContainsKey($step.Name) -and $groupCache[$step.Name].Policy.Scoped) { $depsFile = Get-DepsFilePath $step.Name; Remove-CacheFile $depsFile; $env:SOS_DEPS_FILE = $depsFile }
            try { $run = Invoke-StepBlock $step } finally { Remove-Item Env:\SOS_DEPS_FILE -ErrorAction SilentlyContinue }
            $result = $run.Result
            $script:CacheStats.Ran++
            Clear-ProgressLine $script:Progress
            Add-GroupOutcome $step.Name $step.Scope $(if ($script:GroupCleanup) { 'CLEANUP' } elseif ($result.State -in 'PASS', 'FAIL') { $result.State } else { 'SKIPPED' })
            if ($result.State -eq 'FAIL') { $failed++ }
            Write-StateLine $result
            Write-SuspensionNote $step.Name $suspendedBefore
            $final = if ($script:GroupChecks -gt 0) { $script:GroupChecks } else { $null }
            Complete-ProgressGroup $script:Progress $(if ($result.State -in 'PASS', 'FAIL') { $result.State } else { 'SKIPPED' }) $script:Clock.Elapsed.TotalSeconds $final
            Add-GroupHistory $step.Name $result.State ($script:Clock.Elapsed.TotalSeconds - $groupStarted) $final
            Add-CoverageResult $step.Name (Get-GroupStatus $result.State) $script:GroupLines
            Add-PhaseLines $script:GroupLines
            if (-not $run.Residue -and (Test-RecordableResult $result.State (Get-GroupStatus $result.State) @($script:Skipped | Select-Object -Skip $skippedBefore) @($script:DataUnavailable | Select-Object -Skip $dataBefore) ([bool]$script:GroupCleanup) $run.Residue)) {
                Save-GroupResult $step @($script:GroupLines | Where-Object { $_.Trim() } | Select-Object -Last 1 | ForEach-Object { "    $_" }) @($script:GroupLines) @($script:EvidenceRecords | Where-Object { $_.Group -eq $step.Name }) ($script:Clock.Elapsed.TotalSeconds - $groupStarted) $final $depsFile
            }
            if ($script:SuiteLogDir) {
                Write-SuiteLog $step.Name @("$($result.State)$(if ($result.Reason) { ": $($result.Reason)" })")
                Write-ResultMarker 'result' 'windows' (Get-GroupStatus $result.State) ($script:Clock.Elapsed.TotalSeconds - $groupStarted) $step.Name $result.Reason
            }
            if ($run.Residue) {
                Write-Host "Stopped: $($run.Residue). Nothing was deleted; inspect it before the next run." -ForegroundColor Red
                $script:SafetyStop = "$($run.Residue)"
                $stopReason = 'not run: a group left test residue; the run stopped before it'
            } elseif ($FailFast -and $result.State -eq 'FAIL') { $stopReason = "not run: -FailFast stopped the run after '$($step.Name)' failed" }
        }
        $finishedRun = $true
    } else {
        $queue = New-Object System.Collections.Generic.List[object]
        $index = 0
        foreach ($step in $steps) {
            if ((Get-CachedHit $step.Name) -and -not $auditFailures.ContainsKey($step.Name)) { Complete-CachedGroup $step; $index++; continue }
            $plan = Get-GroupSchedule $step.Name
            $estimate = Get-DurationEstimate $history 'windows' 'groups' $step.Name $plan.Seconds
            $entry = New-QueuedGroup $step.Name $index $plan.Resources $plan.Alone ([double]$estimate.Seconds)
            $entry | Add-Member -NotePropertyName Step -NotePropertyValue $step
            $queue.Add($entry)
            $index++
        }
        $running = New-Object System.Collections.Generic.List[object]
        $script:ControlDir = New-SosTestDirectory 'runctl'
        $script:CancelFile = Join-Path $script:ControlDir 'cancel'
        foreach ($entry in @($queue.ToArray())) {
            if (-not $auditFailures.ContainsKey($entry.Name)) { continue }
            [void]$queue.Remove($entry)
            Write-Marker "@@sos-running|$($entry.Name)"
            Complete-AuditFailure $entry.Step
            $failed++
            $script:Progress.Done++
            if ($FailFast -and -not $stopReason) { $stopReason = "not run: -FailFast stopped the run after '$($entry.Name)' failed" }
        }
        if ($queue.Count -gt 0) { Write-Host "Running up to $($jobPolicy.Jobs) groups at once ($($jobPolicy.From)); each group's output is printed when it ends" -ForegroundColor Cyan }
        while ($queue.Count -gt 0 -or $running.Count -gt 0) {
            while (-not $stopReason -and $queue.Count -gt 0 -and $running.Count -lt $jobPolicy.Jobs) {
                $next = Select-NextGroup $queue.ToArray() @($running | ForEach-Object { $_.Entry })
                if (-not $next -and $running.Count -eq 0) { $next = $queue[0] }
                if (-not $next) { break }
                [void]$queue.Remove($next)
                $worker = Start-GroupWorker $next.Step
                $worker | Add-Member -NotePropertyName Entry -NotePropertyValue $next
                $running.Add($worker)
                Write-RunningGroups $running
                Start-ProgressBackground $script:Progress $next.Name $script:Clock.Elapsed.TotalSeconds
            }
            foreach ($worker in @($running.ToArray())) {
                $ended = Read-GroupWorker $worker
                if (-not $ended -and ($script:Clock.Elapsed.TotalSeconds - $worker.Started) -gt (4 * $TimeoutSeconds)) {
                    $worker.TimedOut = $true
                    Stop-NativeTree $worker.Process
                    Read-EndedWorker $worker
                    $ended = $true
                }
                if ($ended) {
                    Complete-RunningWorker $worker
                    Write-RunningGroups $running
                }
            }
            if ($stopReason) {
                $stopped = @($running.ToArray())
                Stop-GroupWorkers $stopped (-not $script:SafetyStop)
                foreach ($worker in @($stopped | Where-Object { $_.Finished })) { Complete-RunningWorker $worker }
                foreach ($worker in @($stopped | Where-Object { -not $_.Finished })) {
                    [void]$running.Remove($worker)
                    $ran = $script:Clock.Elapsed.TotalSeconds - $worker.Started
                    Clear-ProgressLine $script:Progress
                    Complete-ProgressBackground $script:Progress $worker.Step.Name 'INTERRUPTED' $script:Clock.Elapsed.TotalSeconds $null
                    Write-Step ('[{0}] {1}' -f $(if ($worker.Step.Scope -eq 'build') { 'builds' } else { 'host' }), $worker.Step.Title)
                    $how = if ($worker.Forced) { "ended by force after $($script:CancelGraceSeconds) s of grace" } else { 'stopped through its own cleanup' }
                    Write-Host "    INTERRUPTED after $([int]$ran) s ($how): $stopReason" -ForegroundColor Yellow
                    $notes = @()
                    if ($worker.ScratchError) { $notes += "CLEANUP|FAILED|$($worker.GroupDir)|$($worker.ScratchError -replace '[\r\n|]+', ' ')" }
                    elseif ($script:SafetyStop -and (Test-Path -LiteralPath $worker.GroupDir)) { $notes += "left in place, nothing was deleted: $($worker.GroupDir)" }
                    foreach ($note in $notes) { Write-Host "    $note" -ForegroundColor Yellow }
                    Report-GroupNotRun $worker.Step.Name 'interrupted' "stopped after $([int]$ran) s while running ($how); $stopReason" $ran (@(Get-WorkerDisplayLines @($worker.Lines)) + $notes)
                    $worker.Child.Dispose()
                }
                foreach ($entry in @($queue.ToArray())) { Report-GroupNotRun $entry.Name 'blocked' $stopReason }
                $queue.Clear()
            }
            $null = Update-Progress $script:Progress $script:Clock.Elapsed.TotalSeconds
            if ($running.Count) { Start-Sleep -Milliseconds 100 }
        }
        $finishedRun = $true
    }
    if ($stopReason -and -not $GroupWorker) { Write-Host $stopReason -ForegroundColor Yellow }
} finally {
    foreach ($name in $environment.Keys) { [Environment]::SetEnvironmentVariable($name, $savedEnvironment[$name]) }
    if ($running -and $running.Count) { try { Stop-GroupWorkers @($running.ToArray()) (-not $script:SafetyStop) } catch { Write-Warning "Group workers could not be stopped cleanly: $($_.Exception.Message)" } }
    if ($script:ControlDir) {
        try { Remove-SosTestDirectory $script:ControlDir -AllowSubdirectories } catch { $script:SafetyStop = "$($_.Exception.Message)"; Write-Host "Stopped: $($_.Exception.Message)" -ForegroundColor Red }
    }
    if (-not $GroupWorker) {
        Clear-ProgressLine $script:Progress
        Write-Host ''
        Format-TimingSummary $script:Progress $script:Clock.Elapsed.TotalSeconds | ForEach-Object { Write-Host $_ }
        if ($history) {
            $null = Add-RunSample $history (Get-TimingKey 'windows' 'run' ($(if ($Full) { 'full' } elseif ($patterns.Count) { 'filter' } elseif ($AndroidTests) { 'android' } else { 'focus' }))) ($finishedRun -and -not $stopReason) $script:Clock.Elapsed.TotalSeconds $steps.Count
            $null = Save-TestHistory $history
        }
        if (-not $finishedRun) { Write-Host 'Run interrupted before the last group finished.' -ForegroundColor Yellow }
    }
}
if ($GroupWorker) { exit $failed }
Write-Host ''
if ($script:Skipped.Count -gt 0) {
    Write-Host "Skipped parts: $($script:Skipped.Count)" -ForegroundColor Yellow
    $script:Skipped | ForEach-Object { Write-Host "  $_" -ForegroundColor Yellow }
}
if ($script:DataUnavailable.Count -gt 0) {
    Write-Host "Data unavailable (not a failure): $($script:DataUnavailable.Count)" -ForegroundColor Yellow
    $script:DataUnavailable | ForEach-Object { Write-Host "  $_" -ForegroundColor Yellow }
}
# The results of every invocation, beside its logs, in a file of its own that no other platform or step replaces; a complete run also writes the matrix.
if ($script:SuiteLogDir) {
    $folder = Split-Path $script:SuiteLogDir -Parent
    $label = if ($AndroidTests -and -not $Full) { 'android' } else { 'windows' }
    $tree = try { $manifest = Get-TreeManifest $root; if ($manifest.FullDigest) { $manifest.FullDigest } else { 'unrecorded' } } catch { 'unrecorded' }
    $wsl = if ($Full -or $AndroidTests) { try { Get-TextDigest (Get-EnvironmentIdentity 'wsl') } catch { 'unrecorded' } } else { 'unrecorded' }
    $results = Join-Path $folder "feature-coverage-results-$label.txt"
    for ($copy = 2; Test-Path -LiteralPath $results; $copy++) { $results = Join-Path $folder "feature-coverage-results-$label-$copy.txt" }
    $data = if ($Full -or $AndroidTests) { try { Get-EvidenceIdentity $root } catch { 'unrecorded' } } else { 'unrecorded' }
    $origin = 'META|run={0}|platform={1}|tree={2}|wsl={3}|data={4}|at={5:yyyy-MM-dd HH:mm} UTC' -f (Split-Path $folder -Leaf), $label, $tree, $wsl, $data, [DateTime]::UtcNow
    [IO.File]::WriteAllText($results, ((@($origin) + @($script:CoverageLines)) -join "`n") + "`n", (New-Object Text.UTF8Encoding($false)))
}
if ($Full -and $script:SuiteLogDir -and (Get-Python)) {
    $python = Get-Python
    $report = Join-Path $folder 'feature-coverage.md'
    Write-Host ''
    Write-Host "Feature coverage of this run: $report" -ForegroundColor Cyan
    & $python.Exe @($python.Args) '-I' '-B' (Join-Path $root 'scripts\feature_coverage.py') '--results' $results '--suites' $script:SuiteLogDir '--out' $report | Where-Object { $_ } | ForEach-Object { Write-Host "  $_" }
    if ($LASTEXITCODE -eq 1) { $failed++; Write-Host 'Feature coverage: a group the run reports has no matching result.' -ForegroundColor Red }
}
if (-not $Full -and $AndroidTests -and @($Filter).Count -and $script:SuiteLogDir -and (Get-Python)) {
    $python = Get-Python
    $combined = Join-Path $folder 'feature-coverage-combined.md'
    Write-Host ''
    Write-Host "Feature coverage with the earlier results that still hold: $combined" -ForegroundColor Cyan
    $keys = Join-Path $folder 'feature-coverage-keys.txt'
    Write-CoverageKeys $allSteps $keys
    & $python.Exe @($python.Args) '-I' '-B' (Join-Path $root 'scripts\feature_coverage.py') '--results' $results '--suites' $script:SuiteLogDir '--history' (Split-Path $folder -Parent) '--keys' $keys '--out' $combined | Where-Object { $_ } | ForEach-Object { Write-Host "  $_" }
    if ($LASTEXITCODE -eq 1) { $failed++; Write-Host 'Feature coverage: a group the run reports has no matching result.' -ForegroundColor Red }
}
$supported = @(Get-SupportedBuilds)
if ($supported.Count -gt 0) {
    Write-Host ''
    $summary = @(Format-BuildEvidenceSummary $supported $script:EvidenceRecords.ToArray() $script:Outcomes.ToArray())
    foreach ($line in $summary) {
        $color = if ($line -eq $summary[0]) { 'Cyan' } elseif ($line -match 'FAIL') { 'Red' } elseif ($line -match 'DATA UNAVAILABLE|NOT INSTALLED|INCOMPLETE') { 'Yellow' } elseif ($line -match 'PASS|AVAILABLE') { 'Green' } else { 'Cyan' }
        Write-Host $line -ForegroundColor $color
    }
}
if (-not $GroupWorker -and $script:PhaseLines.Count) {
    Write-Host ''
    Write-Host 'Harness phases (compiles reused or built; the last line of each harness is its total; seconds)'
    $script:PhaseLines | ForEach-Object { Write-Host "  $($_ -replace '^(HOST|BUILD)-PHASES\|', '')" }
}
if (-not $GroupWorker -and ($script:CacheStats.Cached + $script:CacheStats.Reused + $script:CacheStats.Ran) -gt 0) {
    Write-Host ("Groups: {0} run now, {1} CACHED PASS (earlier evidence), {2} reused from this validation run" -f $script:CacheStats.Ran, $script:CacheStats.Cached, $script:CacheStats.Reused)
}
Write-Host "Failed: $failed"
if ($script:SafetyStop) {
    Write-Host "SAFETY-STOP: a filesystem safety failure ends every platform of a consolidated run (exit code $(Get-SafetyExitCode))" -ForegroundColor Red
    exit (Get-SafetyExitCode)
}
if ($failed) { exit 1 }
exit 0
