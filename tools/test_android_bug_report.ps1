# The Bug Report of the Android app: the Worker's rules on Node, the launcher's production code from the app's log folder
# through a local WebSocket service to My Reports and the admin, the app's record of how a session ended (Java), and mutated
# copies that must fail with the text named here. Loopback only: no deployed service, device, APK, game or window.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')

$workerMutations = @(
    @{ Name = 'only desktop log names are accepted (v0.3.0)'; File = 'src/incidents.js'; Expect = 'the current one stores that report'
        Old = 'const LOG_FILE = /^(?:sons_of_sparta|sos_android)_[0-9]{3,10}\.log$/;'; New = 'const LOG_FILE = DESKTOP_LOG;' }
    @{ Name = 'text after a log name is accepted'; File = 'src/incidents.js'; Expect = 'and nothing else'
        Old = 'const LOG_FILE = /^(?:sons_of_sparta|sos_android)_[0-9]{3,10}\.log$/;'; New = 'const LOG_FILE = /^(?:sons_of_sparta|sos_android)_[0-9]{3,10}\.log/;' }
    @{ Name = 'a folder before a log name is accepted'; File = 'src/incidents.js'; Expect = 'and nothing else'
        Old = 'const LOG_FILE = /^(?:sons_of_sparta|sos_android)_[0-9]{3,10}\.log$/;'; New = 'const LOG_FILE = /(?:sons_of_sparta|sos_android)_[0-9]{3,10}\.log$/;' }
    @{ Name = 'an Android log announces a minidump'; File = 'src/incidents.js'; Expect = 'an Android log never has one'
        Old = 'export const dumpNameOf = (logFile) => (DESKTOP_LOG.test(logFile)'; New = 'export const dumpNameOf = (logFile) => (LOG_FILE.test(logFile)' }
    @{ Name = 'a download is named by the client'; File = 'src/incidents.js'; Expect = 'download names come from the two validated names only'
        Old = 'return LOG_FILE.test(incident.log_file) ? '; New = 'return incident.log_file ? ' }
    @{ Name = 'a freeze left with Exit Game counts as recovered'; File = 'src/session_outcome.js'; Expect = 'as the admin sees it'
        Old = "const stopped = flips >= 0 && countAfter(line, 'flip prepared=') === flips;"; New = 'const stopped = false;' }
    @{ Name = 'the admin page has no name for a freeze'; File = 'src/admin_page.js'; Expect = 'as the admin sees it'
        Old = "frozen: 'Not responding', "; New = '' }
)
$launcherMutations = @(
    @{ Name = 'the freeze report behind the end is lost (v0.3.0)'; File = 'launcher/bug_report.cpp'; Expect = 'is kept in a section of its own'
        Old = 'prefix += "== latest freeze ==\n" + freeze;'; New = '' }
    @{ Name = 'the first freeze report is kept too'; File = 'launcher/bug_report.cpp'; Expect = 'the newest freeze report is kept'
        Old = '            kept.clear();'; New = '' }
    @{ Name = 'the freeze report is not filtered'; File = 'launcher/bug_report.cpp'; Expect = 'the request leaves out: kratosfan77'
        Old = 'ScrubText(LatestFreezeLines(log.path), private_facts)'; New = 'LatestFreezeLines(log.path)' }
    @{ Name = 'the prefix of a line hides the lost device (v0.3.0)'; File = 'launcher/bug_report.cpp'; Expect = "a lost device is read behind the log's prefix"
        Old = 'if (AndroidLine stamped; SplitAndroidLine(line, stamped)) line = stamped.text;'; New = '' }
    @{ Name = 'the heartbeat replaces the last stage (v0.3.0)'; File = 'launcher/bug_report.cpp'; Expect = 'the heartbeat does not replace the stage'
        Old = 'if (line.starts_with("game boot heartbeat: ")) continue;'; New = '' }
    @{ Name = 'the stage of a long session is unknown'; File = 'launcher/bug_report.cpp'; Expect = 'the stage is known although its line is far behind the end'
        Old = 'if (offset > 0 && diag.last_startup_stage.empty()) {'; New = 'if (false) {' }
    @{ Name = 'a character is cut at the limit'; File = 'launcher/bug_report.cpp'; Expect = 'a character is never cut'
        Old = 'else while (!tail.empty() && (static_cast<unsigned char>(tail.front()) & 0xC0) == 0x80) tail.remove_prefix(1);'; New = '' }
    @{ Name = 'an Android log is paired with a minidump'; File = 'launcher/bug_report.cpp'; Expect = 'only a desktop log is paired with a minidump'
        Old = 'if (!IsDesktopLogName(log_name)) return {};'; New = 'if (!IsGameLogName(log_name)) return {};' }
    @{ Name = 'a freeze left with Exit Game counts as recovered (v0.3.0)'; File = 'launcher/session_outcome.h'; Expect = 'the clipped log is a freeze'
        Old = 'stalled = stall_flips >= 0 && CountAfter(line, "flip prepared=") == stall_flips;'; New = 'stalled = false;' }
    @{ Name = "the app's own SIGKILL is taken for one from outside"; File = 'launcher/session_outcome.h'; Expect = 'Android: Exit Game, but the shutdown did not finish: detail'
        Old = 'if (!own || !result.starts_with("ended by SIGKILL")) return result;'; New = 'if (!own || exit_game || !result.starts_with("ended by SIGKILL")) return result;' }
)

$failures = 0
$detected = 0
function Report([string]$Name, [bool]$Ok) {
    if ($Ok) { Write-Host "  [ok]   $Name" } else { Write-Host "  [fail] $Name"; $script:failures++ }
}
function Write-Lines([string]$Text) { $Text -split "`r?`n" | Where-Object { $_.Trim() } | ForEach-Object { Write-Host $_ } }
function Report-Mutation($Mutation, $Run) {
    $problem = if ($Run.TimedOut) { 'timed out' }
    elseif ($Run.Code -eq 0) { 'was not detected' }
    elseif (Test-CrashOnly $Run.Code $Run.Text) { "crashed (exit $($Run.Code))" }
    elseif (-not (Test-MutationReason $Run.Text $Mutation.Expect)) { "failed for another reason (exit $($Run.Code))" }
    if ($problem) { Write-MutationFailure $Mutation.Name $problem $Mutation.File $Mutation.Expect $Run.Text; $script:failures++ }
    else { Write-Host "  mutation detected: $($Mutation.Name)"; $script:detected++ }
}

$temp = New-SosTestDirectory 'android_report'
$server = $null
try {
    # 1. How the app records the end of a session, and every app source that uses it.
    $shell = (Get-Process -Id $PID).Path
    foreach ($part in 'java', 'javac') {
        $run = Invoke-TimedProgram $shell 240 "-NoProfile -NonInteractive -ExecutionPolicy Bypass -File `"$(Join-Path $PSScriptRoot 'test_android.ps1')`" -Part $part"
        Write-Lines $run.Text
        if ($run.Text -notmatch '(?m)^\s*SKIPPED\|') { Report "Android $part" ($run.Code -eq 0) }
        elseif ($run.Code -ne 0) { Report "Android $part" $false }
    }

    # 2. The Worker's rules.
    $lobby = Join-Path $root 'server\lobby'
    $node = Get-Command node -ErrorAction SilentlyContinue
    if ($node) {
        $files = @('test\android_report.test.js', 'test\incidents.test.js', 'test\session_outcome.test.js', 'test\admin.test.js' |
                ForEach-Object { "`"$(Join-Path $lobby $_)`"" }) -join ' '
        $run = Invoke-SosScratchTemp $temp { Invoke-TimedProgram $node.Source 90 "--test --test-reporter=spec $files" }
        Write-Lines $run.Text
        Report 'Worker rules' ($run.Code -eq 0 -and $run.Text -match '(?m)^\D{0,4}tests (\d+)\s*$' -and [int]$Matches[1] -gt 40)
    } else { Write-GroupSkipped 'Node.js is not installed: the Worker, the report service and their mutations did not run' }

    # 3. The launcher from the log folder to the package.
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $clangxx = Join-Path $tc.Bin 'clang++.exe'
    $version = [regex]::Match((Get-Content -LiteralPath (Join-Path $root 'CMakeLists.txt') -Raw),
        'project\(sons_of_sparta_pc VERSION (\d+\.\d+\.\d+)').Groups[1].Value
    $flags = @('--target=x86_64-w64-mingw32', '-std=c++20', '-Wall', '-Wextra', '-O1', (Get-StringDefine 'SOS_PORT_VERSION' $version))
    $includes = @('-I', (Join-Path $root 'launcher'), '-I', (Join-Path $root 'src'), '-I', (Join-Path $root 'tests'), '-I', (Join-Path (Split-Path $tc.Bin -Parent) 'include'))
    $test = Join-Path $root 'tests\android_bug_report_tests.cpp'
    $report = Join-Path $root 'launcher\bug_report.cpp'
    $sources = @($test, $report) + @('launcher\bug_report_link.cpp', 'launcher\report_history.cpp', 'launcher\log_scrubber.cpp', 'launcher\game_profile.cpp',
        'launcher\localization\ui_text.cpp', 'src\net\json.cpp', 'src\net\websocket.cpp', 'src\net\websocket_win.cpp', 'src\net\report_link.cpp' |
            ForEach-Object { Join-Path $root $_ })
    function Get-Compile([string]$Source, [string]$Object, [string[]]$First = @()) {
        return @{ Exe = $clangxx; Arguments = $flags + $First + $includes + @('-c', $Source, '-o', $Object); What = Split-Path $Source -Leaf }
    }
    function Get-Object([string]$Source, [string]$Folder = $temp) { return Join-Path $Folder ([IO.Path]::GetFileNameWithoutExtension($Source) + '.o') }
    $problems = @(Invoke-CompilerJobs @($sources | ForEach-Object { Get-Compile $_ (Get-Object $_) @('-Werror') }))
    if ($problems.Count) { $problems | ForEach-Object { Write-Host "  [fail] $_" }; throw 'the launcher report test did not compile' }
    function Join-Test([string]$Exe, [string[]]$Objects) {
        & $clangxx '--target=x86_64-w64-mingw32' '-o' $Exe @Objects '-lwinhttp'
        if ($LASTEXITCODE -ne 0) { throw "could not link $Exe" }
    }
    $exe = Join-Path $temp 't.exe'
    Join-Test $exe @($sources | ForEach-Object { Get-Object $_ })
    $fixtures = Join-Path $root 'tests\fixtures'
    function Invoke-ReportTest([string]$Exe, [string]$Folder, [string]$Step = '') {
        $dir = Join-Path $temp $Folder
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
        return Invoke-TimedProgram $Exe 60 "`"$fixtures`" `"$dir`" $Step" -ReturnTimeout
    }
    $run = Invoke-ReportTest $exe 'w'
    Write-Lines $run.Text
    $packaged = $run.Code -eq 0 -and $run.Text -match '(?m)^\d+ checks, 0 failures'
    Report 'the report of an Android session' $packaged

    # 4. The report's way through the service, My Reports and the admin; the launcher is started twice.
    if ($node) {
        $token = 'local-test-dashboard-token-01234567'
        $start = New-Object System.Diagnostics.ProcessStartInfo
        $start.FileName = $node.Source
        $start.Arguments = '"' + (Join-Path $lobby 'local\server.js') + '"'
        $start.UseShellExecute = $false
        $start.RedirectStandardOutput = $true
        $start.CreateNoWindow = $true
        $start.EnvironmentVariables['PORT'] = '0'
        $start.EnvironmentVariables['SOS_DASHBOARD_TOKEN'] = $token
        $server = [System.Diagnostics.Process]::Start($start)
        $address = ''
        $clock = New-ActiveClock
        while (-not $address -and $clock.Elapsed.TotalSeconds -lt 10) {
            $line = $server.StandardOutput.ReadLineAsync()
            if (-not $line.Wait(10000) -or $null -eq $line.Result) { break }
            if ($line.Result -match '^LISTENING ws://(127\.0\.0\.1:\d+)$') { $address = $Matches[1] }
        }
        if (-not $address) { throw 'the local report service did not start' }
        $admin = "http://$address/admin/api/incidents"
        $headers = @{ Authorization = "Bearer $token" }

        $run = Invoke-ReportTest $exe 's' "file ws://$address/ws"
        Write-Lines $run.Text
        Report 'the report is filed, read back and kept in My Reports' ($run.Code -eq 0)
        $listed = @((Invoke-RestMethod -Uri $admin -Headers $headers -TimeoutSec 10).incidents)
        Report 'the admin lists one Android freeze' ($listed.Count -eq 1 -and $listed[0].log_file -eq 'sos_android_014.log' -and
            $listed[0].operating_system -eq 'Android 13 (API 33)' -and $listed[0].session_outcome -eq 'frozen' -and
            $listed[0].last_startup_stage -eq 'game running' -and $listed[0].crash_detected -eq 'no' -and $listed[0].dump_status -eq 'none')
        if ($listed.Count -eq 1) {
            $one = "$admin/$($listed[0].ticket)"
            $detail = Invoke-RestMethod -Uri $one -Headers $headers -TimeoutSec 10
            $log = Invoke-WebRequest -Uri "$one/log" -Headers $headers -TimeoutSec 10 -UseBasicParsing
            Report 'the admin opens it and downloads its log by name' ($detail.session_outcome_detail -match 'no new frame for 37\.3 s' -and
                "$($log.Headers['Content-Disposition'])" -eq "attachment; filename=`"$($listed[0].ticket)-sos_android_014.log`"" -and
                [Text.Encoding]::UTF8.GetString($log.RawContentStream.ToArray()) -ceq $detail.log_text)
            $change = @{ status = 'awaiting_player_test'; player_message = 'Please test the next version.'; fixed_version = '' } | ConvertTo-Json
            $null = Invoke-RestMethod -Method Post -Uri "$one/status" -Headers $headers -Body $change -ContentType 'application/json' -TimeoutSec 10
            $run = Invoke-ReportTest $exe 's' "answer ws://$address/ws"
            Write-Lines $run.Text
            Report 'My Reports shows the request after a restart and sends the answer' ($run.Code -eq 0)
            Report 'the admin sees the answer' ((Invoke-RestMethod -Uri $one -Headers $headers -TimeoutSec 10).player_feedback -eq 'not_fixed')
        }
    }

    # 5. Mutated copies.
    if ($env:SOS_TEST_NO_MUTATIONS -eq '1') { $workerMutations = @(); $launcherMutations = @() }
    if (-not $node) { $workerMutations = @() }
    if ($failures) {
        Write-Host '  [fail] mutations not run: the unchanged sources do not pass'
        exit $failures
    }
    $env:SOS_SOURCE_ROOT = $root.Replace('\', '/')
    for ($i = 0; $i -lt $workerMutations.Count; $i++) {
        $m = $workerMutations[$i]
        $work = Join-Path $temp "n$i"
        New-Item -ItemType Directory -Path $work | Out-Null
        foreach ($name in 'src', 'local', 'test', 'package.json') { Copy-Item -LiteralPath (Join-Path $lobby $name) -Destination $work -Recurse }
        Edit-WorkspaceText (Join-Path $work $m.File) $m.Old $m.New
        $run = Invoke-TimedProgram $node.Source 30 "--test --test-reporter=tap --test-name-pattern=`"$($m.Expect)`" `"$(Join-Path $work 'test\android_report.test.js')`"" -ReturnTimeout
        Report-Mutation $m $run
    }
    $commands = @()
    for ($i = 0; $i -lt $launcherMutations.Count; $i++) {
        $work = Join-Path $temp "c$i"
        foreach ($name in 'launcher/bug_report.cpp', 'launcher/session_outcome.h') { $null = Copy-ToWorkspace $work (Join-Path $root $name) $name }
        Edit-WorkspaceText (Join-Path $work $launcherMutations[$i].File) $launcherMutations[$i].Old $launcherMutations[$i].New
        $first = @('-I', (Join-Path $work 'launcher'))
        $commands += Get-Compile (Join-Path $work 'launcher\bug_report.cpp') (Get-Object $report $work) $first
        if ($launcherMutations[$i].File -like '*.h') { $commands += Get-Compile $test (Get-Object $test $work) $first }
    }
    if ($commands.Count) { $problems = @(Invoke-CompilerJobs $commands -ExitCodeOnly) }
    if ($problems.Count) { $problems | ForEach-Object { Write-Host "  [fail] $_" }; throw 'a mutated copy did not compile' }
    for ($i = 0; $i -lt $launcherMutations.Count; $i++) {
        $work = Join-Path $temp "c$i"
        $mutant = Join-Path $work 't.exe'
        Join-Test $mutant @($sources | ForEach-Object { $own = Get-Object $_ $work; if (Test-Path -LiteralPath $own) { $own } else { Get-Object $_ } })
        Report-Mutation $launcherMutations[$i] (Invoke-ReportTest $mutant "w$i")
    }
    $all = $workerMutations.Count + $launcherMutations.Count
    if ($all) { Write-Host "Android report mutations: $detected of $all detected" }
} finally {
    $env:SOS_SOURCE_ROOT = $null
    if ($server) {
        if (-not $server.HasExited) { try { $server.Kill() } catch { $null = $_ } }
        $null = $server.WaitForExit(10000)
        $server.Dispose()
    }
    Remove-SosTestDirectory $temp -AllowSubdirectories -ClearReadOnly
}
if (-not $failures) { Write-Host 'android-bug-report: log names, dumps, clipping, privacy, service, My Reports, admin, session ends and mutations passed' }
exit $(if ($failures) { 1 } else { 0 })
