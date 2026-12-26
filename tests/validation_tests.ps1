# tools\_validation.ps1, tools\_validation_project.ps1 and the result lines of tools\_test_runner.ps1 with synthetic
# processes in an isolated temporary folder: no build, no device, no game.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$tools = Join-Path $PSScriptRoot '..\tools'
foreach ($file in '_common', '_progress', '_test_runner', '_validation', '_validation_project') {
    . (Join-Path $tools "$file.ps1")
}

$script:failures = 0
$script:checks = 0
function Check([bool]$Condition, [string]$What) {
    $script:checks++
    if (-not $Condition) { $script:failures++; Write-Output "FAIL $What" }
}

$temp = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\', '/')
function Remove-OwnFolder([string]$Path, [string]$Prefix) {
    $full = [IO.Path]::GetFullPath($Path)
    if ((Split-Path $full -Parent) -ne $temp -or (Split-Path $full -Leaf) -notmatch ('^' + [regex]::Escape($Prefix) + '[0-9a-f]{32}$')) {
        Check $false "refused to remove $full"
        return
    }
    $problem = ''
    for ($attempt = 0; $attempt -lt 20 -and (Test-Path -LiteralPath $full); $attempt++) {
        if ($attempt) { Start-Sleep -Milliseconds 100 }
        try { Remove-Item -LiteralPath $full -Recurse -Force -ErrorAction Stop } catch { $problem = $_.Exception.Message }
    }
    Check (-not (Test-Path -LiteralPath $full)) "the test removes its own folder $full ($problem)"
}
$work = Join-Path $temp ('sos_validation_test_' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null
$shell = (Get-Process -Id $PID).Path
$previous = @{}
foreach ($name in 'SOS_PROGRESS', 'GRADLE_USER_HOME', 'SOS_FAKE_PASSWORD', 'SOS_VALIDATION_CHILD', 'SOS_VALIDATION_SUITES', 'SOS_FAKE_BREAK', 'SOS_FAKE_NO_DEVICE', 'SOS_TEST_HISTORY', 'SOS_TEST_CACHE') {
    $previous[$name] = [Environment]::GetEnvironmentVariable($name)
}
# The run that started this suite must not steer the simulated ones.
$env:SOS_VALIDATION_SUITES = ''
$env:SOS_FAKE_BREAK = ''
$env:SOS_FAKE_NO_DEVICE = ''
$env:SOS_TEST_HISTORY = ''
$env:SOS_TEST_CACHE = ''
$realApkDir = Join-Path $PSScriptRoot '..\build\android\apk'
function Get-RealApkState {
    if (Test-Path -LiteralPath $realApkDir) { @(Get-ChildItem -LiteralPath $realApkDir -File | ForEach-Object { "$($_.Name)|$($_.Length)|$($_.LastWriteTimeUtc.Ticks)" }) -join "`n" }
}
$realApks = "$(Get-RealApkState)"
$env:SOS_PROGRESS = '0'
$env:GRADLE_USER_HOME = Join-Path $work 'gradle-home'
New-Item -ItemType Directory -Path $env:GRADLE_USER_HOME | Out-Null
[IO.File]::WriteAllText((Join-Path $env:GRADLE_USER_HOME 'gradle.properties'), "sosReleaseStorePassword=gradle-secret-9x`n")
$env:SOS_FAKE_PASSWORD = 'env-secret-7q'
$console = [Console]::Out

function New-Script([string]$Name, [string]$Code) {
    $path = Join-Path $work "$Name.ps1"
    [IO.File]::WriteAllText($path, $Code, (New-Object Text.UTF8Encoding($true)))
    return $path
}
function Get-ShellArguments([string]$Script, [string[]]$More = @()) {
    return @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $Script) + $More
}
function Invoke-Synthetic([string]$Name, [string]$Code, [int]$Seconds = 120, [string]$Group = 'WINDOWS') {
    $file = New-Script ($Name -replace '[^A-Za-z0-9]+', '_') $Code
    return Invoke-ValidationStep $Name $Group $shell (Get-ShellArguments $file) $Seconds
}
# What the run prints on the terminal is collected instead.
function Start-Capture { $script:terminal = New-Object IO.StringWriter; [Console]::SetOut($script:terminal) }
function Stop-Capture { [Console]::SetOut($console); return $script:terminal.ToString() }
function Read-Text([string]$Path) { return Read-ValidationText $Path }

try {
    $logs = Join-Path $work 'logs'

    # A full success.
    Start-Capture
    Start-Validation 'Synthetic run' 'test.ps1 -Synthetic' @('one', 'two') $false $logs
    $null = Invoke-Synthetic 'one' "'hello from one'"
    Check ((Get-ValidationPercent) -eq 50) 'progress counts completed steps'
    $null = Invoke-Synthetic 'two' "[Console]::Error.WriteLine('only on stderr')"
    Check ((Get-ValidationPercent) -eq 99) 'progress is never 100 before the run is closed'
    $code = Complete-Validation
    $text = Stop-Capture
    $run = $script:Validation.Directory
    $summary = Read-Text (Join-Path $logs 'latest\summary.txt')
    Check ($code -eq 0 -and $summary.StartsWith('SONS OF SPARTA PC VALIDATION PASSED')) 'success exits 0 and says PASSED'
    Check (@($text.TrimEnd() -split "`r?`n")[-1] -ceq "Log: $(Join-Path $run 'validation.log')") 'the last line of a run is the full path of its log'
    Check ($run.StartsWith($logs) -and (Split-Path $run -Leaf) -eq 'run_001') 'the run has its own numbered folder'
    Check ((Read-Text (Join-Path $run 'validation.log')).Contains('[one] hello from one')) 'standard output is logged with its step'
    Check ((Read-Text (Join-Path $run 'suites\two.log')).Contains('only on stderr')) 'standard error is logged'
    Check (-not $text.Contains('hello from one') -and -not $text.Contains([string][char]27)) 'the terminal gets no step output and no ANSI codes when redirected'
    $json = (Read-Text (Join-Path $logs 'latest\summary.json')) | ConvertFrom-Json
    Check ($json.result -eq 'PASSED' -and @($json.steps).Count -eq 2) 'summary.json lists the steps'

    # One compile error in several builds: one cause, named once with every result it stopped.
    $leaf = Split-Path -Leaf $script:ValidationRepo
    Start-Capture
    Start-Validation 'Synthetic cause' 'test.ps1 -Synthetic' @('win', 'lin', 'apk', 'other') $false $logs
    $null = Invoke-Synthetic 'win' "'S:/code/$leaf/launcher/a.cpp:18:31: error: no viable conversion from ''A'' (aka ''x'')'; exit 1"
    $null = Invoke-Synthetic 'lin' "'/mnt/s/code/$leaf/launcher/a.cpp:18:31: error: no viable conversion from ''A'' (aka ''y'')'; exit 1" 120 'LINUX'
    $null = Invoke-Synthetic 'apk' "'C/C++: S:/code/$leaf/launcher/a.cpp:18:31: error: no viable conversion'; 'S:/code/$leaf/native/b.c:5:9: error: undeclared'; exit 1" 120 'ANDROID'
    Add-ValidationSkip 'other' 'WINDOWS' 'blocked' 'blocked: other did not build'
    $null = Complete-Validation
    $null = Stop-Capture
    $summary = Read-Text (Join-Path $logs 'latest\summary.txt')
    Check ($summary.Contains('Distinct compile errors: 2; 1 blocked results only wait for a build without them')) 'the same place in the source is one cause'
    Check ($summary.Contains("  launcher/a.cpp:18: no viable conversion from 'A'") -and $summary.Contains('      in win, lin, apk') -and $summary.Contains('  native/b.c:5: undeclared')) 'a cause names the results it stopped'
    Check ($summary.Contains('Passed: 0 | Failed: 3 | Crashed: 0 | Timed out: 0 | Interrupted: 0 | Skipped: 0 | Blocked: 1')) 'and every result still counts as it ended'
    $json = (Read-Text (Join-Path $logs 'latest\summary.json')) | ConvertFrom-Json
    Check (@($json.compileErrors).Count -eq 2 -and @($json.compileErrors[0].results).Count -eq 3) 'summary.json has the causes'

    # Independent failures, a crash, a timeout, a blocked step and large output.
    Start-Capture
    Start-Validation 'Synthetic failures' 'test.ps1 -Synthetic' @('flood', 'compile', 'link', 'assert', 'crash', 'slow', 'blocked', 'after') $false $logs
    $flood = Invoke-Synthetic 'flood' @'
[Console]::OutputEncoding = New-Object Text.UTF8Encoding($false)
foreach ($i in 1..1500) { "making all in crypto/openssl $i"; "> Task :app:merge$i"; "Verifying alignment of entry $i (OK)" }
'UTF-8 ' + [char]0xE7 + [char]0xE3 + 'o'
"password=$env:SOS_FAKE_PASSWORD"
"leaked $env:SOS_FAKE_PASSWORD and gradle-secret-9x"
'@
    $null = Invoke-Synthetic 'compile' "'[1/3] one'; 'src/a.c:12:5: error: unknown type name ''x'''; '   12 |     x y;'; 'src/a.c:12:5: error: unknown type name ''x'''; exit 1"
    $null = Invoke-Synthetic 'link' "'ld.lld: error: undefined symbol: sos_missing'; '>>> referenced by b.c'; exit 1"
    $null = Invoke-Synthetic 'assert' "'FAIL: seats stay assigned'; 'expected: 2'; 'observed: 1'; exit 1"
    $crash = Invoke-Synthetic 'crash' 'exit -1073741819'
    $slow = Invoke-Synthetic 'slow' "'started'; Start-Sleep 60" 3
    Add-ValidationSkip 'blocked' 'ANDROID' 'blocked' 'its prerequisite failed'
    $after = Invoke-Synthetic 'after' "'still runs'"
    $code = Complete-Validation
    $text = Stop-Capture
    Check (@($text.TrimEnd() -split "`r?`n")[-1] -ceq "Log: $(Join-Path $script:Validation.Directory 'validation.log')") 'a failed run ends with the full path of its log too'
    $summary = Read-Text (Join-Path $logs 'latest\summary.txt')
    $everything = -join @(Get-ChildItem -LiteralPath $script:Validation.Directory -Recurse -File | ForEach-Object { Read-Text $_.FullName })
    Check ($code -eq 1 -and $summary.StartsWith('SONS OF SPARTA PC VALIDATION FAILED')) 'failures exit 1'
    Check ($after.Status -eq 'passed') 'a step after failures, a crash and a timeout still runs'
    Check ($crash.Status -eq 'crashed' -and $slow.Status -eq 'timeout') 'a crash and a timeout are told apart'
    Check ($summary.Contains('[blocked] blocked: its prerequisite failed')) 'a blocked step says why and is not passed'
    Check ($summary -match 'error: unknown type name ''x''\s+\(x2\)') 'repeated compiler errors are grouped'
    Check ($summary.Contains('undefined symbol: sos_missing') -and $summary.Contains('>>> referenced by b.c')) 'a linker error keeps its context'
    Check ($summary.Contains('FAIL: seats stay assigned') -and $summary.Contains('observed: 1')) 'an assertion keeps expected and observed'
    Check ($summary.Contains('Passed: 2 | Failed: 3 | Crashed: 1 | Timed out: 1 | Interrupted: 0 | Skipped: 0 | Blocked: 1')) 'the totals count every state'
    Check ($everything.Contains('leaked *** and ***') -and -not $everything.Contains('env-secret-7q') -and -not $everything.Contains('gradle-secret-9x')) 'no credential reaches a log or report'
    Check ($everything.Contains('UTF-8 ' + [char]0xE7 + [char]0xE3 + 'o')) 'UTF-8 is kept'
    Check ((Read-Text $flood.Log).Contains('Verifying alignment of entry 1500')) 'large output is logged whole'
    Check ($text.Length -lt 20000 -and -not $text.Contains('Verifying alignment') -and -not $text.Contains('> Task :app')) 'OpenSSL, Gradle and zipalign floods stay off the terminal'
    Check (Test-Path -LiteralPath (Join-Path $logs 'run_001\summary.txt')) 'earlier runs are kept'
    Check (@(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Id -eq $PID }).Count -eq 1) 'the run stops no process but its own'

    # Results reused from earlier evidence: CACHED PASS is counted apart and never as a pass that ran now.
    Start-Capture
    Start-Validation 'Synthetic cached run' 'test.ps1 -Synthetic' @('Tests') $false $logs
    $reuse = Invoke-Synthetic 'Tests' "'@@sos-plan|3'; '@@sos-result|windows|passed|2|ran-now|x|'; '@@sos-result|windows|cached|0|from-cache|x|evidence of run_009; same inputs'; '@@sos-result|windows|failed|1|broken|x|FAIL: value'; exit 1"
    $cachedCode = Complete-Validation
    $null = Stop-Capture
    $cachedSummary = Read-Text (Join-Path $logs 'latest\summary.txt')
    $cachedTotals = Get-ValidationTotals
    $cachedJson = Read-Text (Join-Path $logs 'latest\summary.json')
    Check ($cachedSummary.Contains('from-cache: CACHED PASS') -and $cachedSummary.Contains('ran-now: PASS')) 'the report tells a CACHED PASS from a PASS'
    Check ($cachedSummary.Contains('evidence of run_009') -and $cachedSummary -match 'Test groups: 2 passed of 3 \(1 CACHED PASS from earlier evidence, 1 run now\)') 'the report says where cached evidence comes from and counts what ran now'
    Check ($cachedSummary -match 'Passed: 1 \| Failed: 1 .*\| Cached: 1' -and $cachedTotals.passed -eq 1 -and $cachedTotals.cached -eq 1) 'the totals count cached results apart from executed ones'
    Check ($cachedJson -match '"cached":\s*1' -and $cachedCode -eq 1) 'summary.json carries the cached count and a failure still fails the run'
    Start-Capture
    Start-Validation 'Synthetic cached only' 'test.ps1 -Synthetic' @('Tests') $false $logs
    $null = Invoke-Synthetic 'Tests' "'@@sos-plan|1'; '@@sos-result|windows|cached|0|only-cached|x|evidence of run_009'; exit 0"
    $onlyCode = Complete-Validation
    $null = Stop-Capture
    Check ($onlyCode -eq 0 -and (Read-Text (Join-Path $logs 'latest\summary.txt')).StartsWith('SONS OF SPARTA PC VALIDATION PASSED')) 'a run whose groups were all reused passes'

    # Ctrl+C: the running step is stopped and a partial report remains.
    Start-Capture
    Start-Validation 'Synthetic interruption' 'test.ps1 -Synthetic' @('long', 'never') $false $logs
    $file = New-Script 'long' "'work in progress'; Start-Sleep 60"
    $step = New-ValidationStep 'long' 'WINDOWS'
    $script:Validation.Current = $step
    $script:Validation.Job = Start-ValidationProcess $shell (Get-ShellArguments $file) 120
    $processId = $script:Validation.Job.Process.Id
    $deadline = [DateTime]::UtcNow.AddSeconds(30)
    while (-not (Read-Text $step.Log).Contains('work in progress') -and [DateTime]::UtcNow -lt $deadline) {
        Read-ValidationOutput $script:Validation.Job $step
        Start-Sleep -Milliseconds 100
    }
    Check ((Read-Text $step.Log).Contains('work in progress')) 'a step log is written while the step runs'
    $code = Complete-Validation -Interrupted
    $null = Stop-Capture
    $summary = Read-Text (Join-Path $logs 'latest\summary.txt')
    Check ($code -eq 1 -and $summary.StartsWith('SONS OF SPARTA PC VALIDATION INTERRUPTED') -and $summary.Contains('long: INTERRUPTED')) 'an interruption is recorded, never PASS'
    Check ($summary.Contains('Never started: never')) 'pending steps are listed'
    Check (-not (Get-Process -Id $processId -ErrorAction SilentlyContinue)) 'the interrupted process is stopped'

    # An interactive terminal redraws one area.
    $env:SOS_PROGRESS = '1'
    Start-Capture
    Start-Validation 'Synthetic progress' 'test.ps1 -Synthetic' @('ninja') $false $logs
    $step = New-ValidationStep 'ninja' 'WINDOWS'
    $step.UseNinja = $true
    $script:Validation.Current = $step
    Check ((Get-ValidationPercent) -eq 0) 'no percentage is invented without task counts'
    Add-ValidationLine $step '[134/200] compiling'
    Check ((Get-ValidationPercent) -eq 67) 'ninja task counts give a real percentage'
    Write-ValidationProgress -Force
    Write-ValidationProgress -Force
    $lines = @(Get-ValidationProgressLines)
    Check ($lines[0].EndsWith('67%') -and $lines[2].Contains('ninja 134/200') -and $lines[3] -eq 'Completed: 0/1') 'the area names the stage, step, progress and counts'
    Complete-ValidationStep $step 'passed'
    $script:Validation.Current = $null
    $null = Complete-Validation
    $text = Stop-Capture
    Check ($text.Contains("$([char]27)[6A") -and -not $text.Contains("$([char]27)[2J")) 'the area is redrawn in place without clearing the screen'
    $env:SOS_PROGRESS = '0'

    # Verbose echoes every line and keeps the logs.
    Start-Capture
    Start-Validation 'Synthetic verbose' 'test.ps1 -Verbose' @('loud') $true $logs
    $null = Invoke-Synthetic 'loud' "'a detailed line'"
    $null = Complete-Validation
    $text = Stop-Capture
    Check ($text.Contains('a detailed line') -and (Read-Text (Join-Path $logs 'latest\validation.log')).Contains('a detailed line')) '-Verbose prints and logs every line'

    # One script of the repository run by hand: its arguments, without -Verbose, and its exit code.
    $script = New-Script 'compact' "'compact output'; exit 3"
    Start-Capture
    $code = Invoke-CompactScript $script @{ Verbose = $true; Fex = [switch]$true } 'Compact' 'compact step' 'ANDROID' 'compact.log' $false $false $null $logs
    $text = Stop-Capture
    $summary = Read-Text (Join-Path $logs 'latest\summary.txt')
    Check ($code -eq 1 -and $summary.Contains('Command:  compact.ps1 -Fex') -and $summary.Contains('exit code 3')) 'a wrapped script reports its own failure'
    Check (-not $text.Contains('-Verbose') -and -not $text.Contains('compact output  ')) 'the wrapped script gets its own arguments'

    # Parameters reach the wrapped child as it declared them: the child has the real parameter block of tools\test.ps1 and reports
    # what it bound, so a list or a number that landed on the wrong parameter shows.
    $legacy = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $testAst = [System.Management.Automation.Language.Parser]::ParseFile((Join-Path $tools 'test.ps1'), [ref]$null, [ref]$null)
    $probeSource = $testAst.ParamBlock.Extent.Text + @'

$bound = [ordered]@{}
foreach ($key in $PSBoundParameters.Keys) { $bound[$key] = $PSBoundParameters[$key] }
$patterns = @($Filter | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
"BOUND " + (ConvertTo-Json -Compress -Depth 4 ([ordered]@{ keys = @($bound.Keys); timeout = $TimeoutSeconds; jobs = $TestJobs; patterns = $patterns; sequential = [bool]$Sequential; failfast = [bool]$FailFast; full = [bool]$Full; detail = [bool]$Detail; group = $GroupWorker }))
exit 0
'@
    $probe = New-Script 'argument_probe' $probeSource
    function Read-ProbeResult([string]$Text) {
        $line = @($Text -split '\r?\n' | Where-Object { $_.TrimStart().StartsWith('BOUND ') } | Select-Object -Last 1)
        if (-not $line) { return $null }
        return (ConvertFrom-Json $line[0].Trim().Substring(6))
    }
    $cases = @(
        @{ Name = 'a list of groups with numbers and switches'; Bound = [ordered]@{ Filter = [string[]]@('build-run-rebuild', 'install', 'cheats', 'posix-*'); TimeoutSeconds = 120; TestJobs = 3; Detail = [switch]$true }
           Patterns = @('build-run-rebuild', 'install', 'cheats', 'posix-*'); Timeout = 120; Jobs = 3 },
        @{ Name = 'a list given as one comma-separated string'; Bound = [ordered]@{ Filter = [string[]]@('a,b,c'); Sequential = [switch]$true; FailFast = [switch]$true }
           Patterns = @('a', 'b', 'c'); Timeout = 900; Jobs = 0 },
        @{ Name = 'a single group'; Bound = [ordered]@{ Filter = [string[]]@('install'); TimeoutSeconds = 30 }
           Patterns = @('install'); Timeout = 30; Jobs = 0 },
        @{ Name = 'no list at all'; Bound = [ordered]@{ Full = [switch]$true; TestJobs = 2 }
           Patterns = @(); Timeout = 900; Jobs = 2 }
    )
    foreach ($case in $cases) {
        Start-Capture
        $null = Invoke-CompactScript $probe $case.Bound 'Probe' 'probe step' 'WINDOWS' 'probe.log' $false $false $null $logs
        $null = Stop-Capture
        $received = Read-ProbeResult (Read-Text $script:Validation.Results[-1].Log)
        $ok = $received -and ((@($received.patterns) -join '|') -eq ($case.Patterns -join '|')) -and $received.timeout -eq $case.Timeout -and $received.jobs -eq $case.Jobs -and
            ((@($received.keys) | Sort-Object) -join ',') -eq ((@($case.Bound.Keys) | Sort-Object) -join ',')
        Check $ok "wrapper (PowerShell $($PSVersionTable.PSVersion.Major)) passes $($case.Name) to the child as declared"
        if ($legacy -and (Test-Path -LiteralPath $legacy)) {
            $legacyArguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $probe) + @(ConvertTo-ScriptArguments $case.Bound)
            $info = New-Object System.Diagnostics.ProcessStartInfo($legacy)
            $info.Arguments = ConvertTo-ArgumentString $legacyArguments
            $info.UseShellExecute = $false
            $info.CreateNoWindow = $true
            $info.RedirectStandardOutput = $true
            $info.RedirectStandardError = $true
            $child = [System.Diagnostics.Process]::Start($info)
            $childOut = $child.StandardOutput.ReadToEndAsync()
            $null = $child.StandardError.ReadToEndAsync()
            $finished = $child.WaitForExit(60000)
            if (-not $finished) { $child.Kill(); $null = $child.WaitForExit(10000) }
            $received = Read-ProbeResult $childOut.Result
            $ok = $finished -and $received -and ((@($received.patterns) -join '|') -eq ($case.Patterns -join '|')) -and $received.timeout -eq $case.Timeout -and $received.jobs -eq $case.Jobs
            Check $ok "Windows PowerShell 5.1 receives $($case.Name) as declared"
        }
    }

    # tools\build-android.ps1 run by hand: the APK it leaves is checked against its record.
    $fakeRoot = Join-Path $work 'fakeroot'
    New-Item -ItemType Directory -Path (Join-Path $fakeRoot 'tools'), (Join-Path $fakeRoot 'build\android\apk') | Out-Null
    $fakeBuild = Join-Path $fakeRoot 'tools\build-android.ps1'
    [IO.File]::WriteAllText($fakeBuild, @'
param([string]$Configuration = 'Debug', [switch]$Fex, [switch]$Gpu)
if ($env:SOS_FAKE_BREAK) { exit 0 }
$apk = Join-Path (Split-Path $PSScriptRoot -Parent) "build\android\apk\sons-of-sparta-pc-android-arm64-v8a-$($Configuration.ToLowerInvariant()).apk"
[IO.File]::WriteAllText($apk, "$Fex $Gpu")
$sha = (Get-FileHash -LiteralPath $apk -Algorithm SHA256).Hash.ToLowerInvariant()
[IO.File]::WriteAllText(($apk -replace '\.apk$', '.build.txt'), "fingerprint=$([DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss'))-test`nsha256=$sha`n")
'@)
    Start-Capture
    $code = Invoke-CompactAndroidBuild $fakeBuild @{ Fex = [switch]$true; Gpu = [switch]$true } $logs
    $null = Stop-Capture
    $summary = Read-Text (Join-Path $logs 'latest\summary.txt')
    Check ($code -eq 0 -and $summary.Contains('Android arm64-v8a Debug + FEX + GPU: PASS') -and $summary.Contains('FEX on | GPU on') -and $summary.Contains('SHA-256 ')) 'one Android build reports its configuration and APK'
    $env:SOS_FAKE_BREAK = '1'
    Start-Sleep -Milliseconds 1100
    Start-Capture
    $code = Invoke-CompactAndroidBuild $fakeBuild @{ Fex = [switch]$true } $logs
    $null = Stop-Capture
    Check ($code -eq 1 -and (Read-Text (Join-Path $logs 'latest\summary.txt')).Contains('from an earlier build')) 'a build that leaves the old APK is not a success'
    Remove-Item Env:\SOS_FAKE_BREAK

    # tools\build-android-device.ps1 with a stand-in for the device steps: its plan, logs and exit code.
    $deviceRoot = Join-Path $work 'deviceroot'
    $deviceTools = Join-Path $deviceRoot 'tools'
    New-Item -ItemType Directory -Path $deviceTools, (Join-Path $deviceRoot 'android') | Out-Null
    foreach ($name in 'build-android-device.ps1', '_common.ps1', '_evidence.ps1', '_validation.ps1', '_test_runner.ps1', '_process.ps1', 'TestProcess.cs', 'TestContent.cs', 'TestScripts.cs') {
        Copy-Item -LiteralPath (Join-Path $tools $name) -Destination (Join-Path $deviceTools $name)
    }
    foreach ($name in '_android_package.ps1', '_android_signing.ps1', '_android_logs.ps1', '_android_adb.ps1') {
        [IO.File]::WriteAllText((Join-Path $deviceTools $name), '')
    }
    [IO.File]::WriteAllText((Join-Path $deviceRoot 'CMakeLists.txt'), "project(sons_of_sparta_pc VERSION 2.0.0)`n")
    [IO.File]::WriteAllText((Join-Path $deviceTools 'build-android.ps1'), "'fake release build'; if (`$env:SOS_FAKE_BREAK) { 'x.c:1:1: error: fake'; exit 9 }`n")
    [IO.File]::WriteAllText((Join-Path $deviceTools '_android_device.ps1'), @'
function Get-Adb { 'adb-stand-in' }
function Get-Java { 'java-stand-in' }
function Get-AndroidSdk { '' }
function Get-GradleProperty($name) { '1' }
function Read-ReleaseCertificatePin($path) { 'pin' }
function New-ApkVerifiers { @{ Signer = {}; Badging = {} } }
function Get-BuildShell { (Get-Process -Id $PID).Path }
function Get-DeviceBuildArguments($script) { @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $script) }
function Write-DeviceDeployResult($result) { Write-Host "deploy ok=$($result.Ok)" }
function Invoke-AndroidDeviceDeploy($options) {
    $stage = '[3/5] Building Android APK'
    if (-not $options.CopyOnly) {
        $code = & $options.Build
        if ($code -ne 0) { return [pscustomobject]@{ Ok = $false; Stage = $stage; Error = "the build failed with exit code $code"; Report = $null } }
    }
    if ($env:SOS_FAKE_NO_DEVICE) { return [pscustomobject]@{ Ok = $false; Stage = '[1/5] Detecting Android device'; Error = 'no authorized USB device'; Report = $null } }
    $report = [ordered]@{ 'Version' = '2.0.0'; 'Build fingerprint' = 'f'; 'SHA-256' = 's'; 'Destination' = '/sdcard/Download/x.apk'; 'Media index' = 'listed' }
    [pscustomobject]@{ Ok = $true; Stage = '[5/5] Copying APK to device'; Error = ''; Report = $report }
}
'@)
    function Invoke-DeviceScript([string[]]$More = @()) {
        $savedPreference = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        try {
            $output = & $shell (Get-ShellArguments (Join-Path $deviceTools 'build-android-device.ps1') $More) 2>&1
            $code = $LASTEXITCODE
        } finally { $ErrorActionPreference = $savedPreference }
        return @{ Code = $code; Output = ($output -join "`n"); Summary = (Read-Text (Join-Path $deviceRoot 'build\logs\validation\latest\summary.txt')) }
    }
    $sent = Invoke-DeviceScript
    Check ($sent.Code -eq 0 -and $sent.Summary.Contains('ARM64 Release + FEX + GPU signed: PASS') -and $sent.Summary.Contains('Validation and transfer: PASS') -and
        $sent.Summary.Contains('SHA-256: s')) "build and transfer are reported ($($sent.Output))"
    Check (-not $sent.Output.Contains('fake release build') -and $sent.Output.Contains('deploy ok=True')) 'the build output is captured, the deploy result stays'
    $copy = Invoke-DeviceScript @('-CopyOnly')
    Check ($copy.Code -eq 0 -and $copy.Summary.Contains('Command:  build-android-device.ps1 -CopyOnly') -and -not $copy.Summary.Contains('ARM64 Release')) '-CopyOnly never builds'
    $env:SOS_FAKE_BREAK = '1'
    $bad = Invoke-DeviceScript
    Remove-Item Env:\SOS_FAKE_BREAK
    Check ($bad.Code -eq 1 -and $bad.Summary.Contains('error: fake') -and $bad.Summary.Contains('[blocked] Validation and transfer: the release build failed')) 'a failed build blocks the transfer'
    $env:SOS_FAKE_NO_DEVICE = '1'
    $none = Invoke-DeviceScript @('-CopyOnly')
    Remove-Item Env:\SOS_FAKE_NO_DEVICE
    Check ($none.Code -eq 1 -and $none.Summary.Contains('no authorized USB device')) 'a missing device fails with its reason'

    # tools\test.ps1 inside a validation run, on a copy whose groups are synthetic: one log and one result line per group.
    $runnerTools = Join-Path $work 'runnerroot\tools'
    New-Item -ItemType Directory -Path $runnerTools | Out-Null
    foreach ($name in '_common.ps1', '_evidence.ps1', '_progress.ps1', '_test_runner.ps1', '_validation.ps1', '_test_scheduler.ps1', '_test_history.ps1', '_test_cache.ps1', '_harness_audit.ps1', '_test_scope.ps1', '_wsl_deps.ps1', '_process.ps1', 'TestProcess.cs', 'TestContent.cs', 'TestScripts.cs') {
        Copy-Item -LiteralPath (Join-Path $tools $name) -Destination (Join-Path $runnerTools $name)
    }
    $legacy = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $groupCode = [ordered]@{
        'group-passes'  = "'  PATCHED|CUSA00000-1.00|Synthetic|3|PASS'; '12 checks, 0 failed'"
        'group-fails'   = "'FAIL: value'; '@@sos-result|windows|passed|0|forged|x|'; exit 1"
        'group-crashes' = 'exit -1073741819'
        'group-hangs'   = "'begins'; Start-Sleep 60"
        'group-absent'  = "'  SKIPPED|no compiler'"
        'legacy-hash'   = "if (-not (Get-Command Get-FileHash -ErrorAction SilentlyContinue)) { 'FAIL: no Get-FileHash'; exit 1 }; 'Get-FileHash found'"
    }
    $synthetic = @(foreach ($key in $groupCode.Keys) {
            $file = New-Script ($key -replace '-', '_') $groupCode[$key]
            $program = if ($key -eq 'legacy-hash') { $legacy } else { $shell }
            "    @{ Name = '$key'; Scope = 'host'; Title = 'synthetic $key'; Block = { Get-GroupResult (Invoke-Native '$program' @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', '$file')) 'host' '$key' } },"
        }) + "    @{ Name = 'group-skips'; Scope = 'host'; Title = 'synthetic skip'; Block = { Result 'SKIPPED' 'no such tool' } }"
    $runner = [IO.File]::ReadAllText((Join-Path $tools 'test.ps1'))
    $listStart = $runner.IndexOf('$steps = @(')
    $listEnd = if ($listStart -ge 0) { $runner.IndexOf("`n)", $listStart) } else { -1 }
    Check ($listStart -gt 0 -and $listEnd -gt $listStart) 'the group list of test.ps1 is found'
    $runner = $runner.Substring(0, $listStart) + "`$steps = @(`n" + ($synthetic -join "`n") + $runner.Substring($listEnd)
    [IO.File]::WriteAllText((Join-Path $runnerTools 'test.ps1'), $runner, (New-Object Text.UTF8Encoding($true)))
    # The copy lies inside the system temp folder, which its own sandbox refuses as a temp base: it gets a folder beside it.
    $runnerTemp = Join-Path $work 'runnertemp'
    New-Item -ItemType Directory -Path $runnerTemp | Out-Null
    $savedTemp = @($env:TEMP, $env:TMP)
    $env:TEMP = $runnerTemp
    $env:TMP = $runnerTemp
    Start-Capture
    try {
        Start-Validation 'Synthetic test run' 'test.ps1 -Full' @('Tests') $false $logs
        $tests = Invoke-ValidationStep 'Tests' 'WINDOWS' $shell (Get-ShellArguments (Join-Path $runnerTools 'test.ps1') @('-Full', '-TimeoutSeconds', '5')) 120 'tests.log'
        $code = Complete-Validation
    } finally {
        $env:TEMP, $env:TMP = $savedTemp
        $null = Stop-Capture
    }
    $groups = @{}
    foreach ($result in @($script:Validation.Results | Where-Object { $_.Parent -eq 'Tests' })) { $groups[$result.Name] = $result.Status }
    $summary = Read-Text (Join-Path $logs 'latest\summary.txt')
    $seen = (@($groups.Keys | Sort-Object | ForEach-Object { "$_=$($groups[$_])" }) -join ', ')
    Check ($tests.SubPlan -eq 7 -and $tests.SubDone -eq 7) "the runner announces its groups and each one completes ($seen)"
    Check ($groups['group-passes'] -eq 'passed' -and $groups['group-fails'] -eq 'failed' -and $groups['group-crashes'] -eq 'crashed' -and
        $groups['group-hangs'] -eq 'timeout' -and $groups['group-skips'] -eq 'skipped') "each group is reported with its own status ($seen)"
    Check ($groups['group-absent'] -eq 'skipped' -and $summary.Contains('group-absent: SKIPPED')) 'a harness that exits 0 without running its tests is SKIPPED, not PASS'
    $coverage = Read-Text (Join-Path $script:Validation.Directory 'feature-coverage-results-windows.txt')
    Check ($coverage -match '(?m)^META\|run=[^|]+\|platform=windows\|tree=[^|]+\|wsl=[^|]+\|data=[^|]+\|at=' -and $coverage.Contains('GROUP|group-absent|SKIPPED') -and $coverage.Contains('GROUP|group-crashes|CRASH') -and
        $coverage.Contains('PATCHED|CUSA00000-1.00|Synthetic|3|PASS')) 'the run writes its own results for the coverage matrix'
    $inputsDir = Join-Path $work 'coverage-inputs'
    New-Item -ItemType Directory -Path $inputsDir | Out-Null
    $stamp = [DateTime]::UtcNow.AddMinutes(-10)
    foreach ($name in 'feature-coverage-results-windows.txt', 'feature-coverage-results-android.txt', 'feature-coverage-results.txt', 'linux-tests.log', 'other.txt') {
        $file = Join-Path $inputsDir $name
        [IO.File]::WriteAllText($file, 'x')
        [IO.File]::SetLastWriteTimeUtc($file, $stamp)
        $stamp = $stamp.AddMinutes(1)
    }
    Check ((@(Get-CoverageInputs $inputsDir | ForEach-Object { Split-Path $_ -Leaf }) -join '|') -eq 'feature-coverage-results-windows.txt|feature-coverage-results-android.txt|linux-tests.log') 'the coverage reads the results file of every step in the order they ran, then the Linux log, and nothing else'
    [IO.File]::SetLastWriteTimeUtc((Join-Path $inputsDir 'feature-coverage-results-android.txt'), [DateTime]::UtcNow.AddMinutes(-30))
    Check (((@(Get-CoverageInputs $inputsDir | ForEach-Object { Split-Path $_ -Leaf }) | Select-Object -First 2) -join '|') -eq 'feature-coverage-results-android.txt|feature-coverage-results-windows.txt') 'a later step replaces an earlier one, whatever the platform is called'
    Check ($groups['legacy-hash'] -eq 'passed') 'a group in Windows PowerShell 5.1 started by test.ps1 has Get-FileHash'
    Check (-not $groups.ContainsKey('forged')) 'a group cannot forge a result line'
    Check ($tests.Status -eq 'failed' -and $code -eq 1) 'failing groups fail the run'
    $groupLog = Join-Path $script:Validation.Directory 'suites\group-fails.log'
    Check ((Test-Path -LiteralPath $groupLog) -and (Read-Text $groupLog).Contains('FAIL: value')) 'each group has its own log'
    Check ($summary.Contains('group-crashes: CRASH') -and $summary.Contains('group-hangs: TIMEOUT') -and $summary.Contains('FAIL: value')) 'the summary lists every group and the failing assertion'

    # -FailFast in order: nothing starts after the first failed group, the rest is reported BLOCKED with the reason, the run fails.
    foreach ($mode in '-Sequential') {
        $env:TEMP = $runnerTemp
        $env:TMP = $runnerTemp
        Start-Capture
        try {
            Start-Validation 'Synthetic fail-fast run' 'test.ps1 -Full -FailFast' @('Tests') $false $logs
            $fastArguments = @('-Full', '-FailFast', '-TimeoutSeconds', '5') + @($mode -split ' ')
            $fastTests = Invoke-ValidationStep 'Tests' 'WINDOWS' $shell (Get-ShellArguments (Join-Path $runnerTools 'test.ps1') $fastArguments) 120 'tests.log'
            $fastCode = Complete-Validation
        } finally {
            $env:TEMP, $env:TMP = $savedTemp
            $null = Stop-Capture
        }
        $fastGroups = @{}
        foreach ($result in @($script:Validation.Results | Where-Object { $_.Parent -eq 'Tests' })) { $fastGroups[$result.Name] = $result.Status }
        $fastSeen = (@($fastGroups.Keys | Sort-Object | ForEach-Object { "$_=$($fastGroups[$_])" }) -join ', ')
        Check ($fastGroups['group-fails'] -eq 'failed' -and $fastGroups['group-hangs'] -ne 'timeout' -and $fastGroups['group-skips'] -eq 'blocked' -and $fastCode -eq 1) "-FailFast $mode stops after the first failure and blocks the groups it did not run ($fastSeen)"
        Check ((Read-Text (Join-Path $script:Validation.Directory 'summary.txt')).Contains('FailFast')) "-FailFast $mode names the reason in the report"
    }

    # -FailFast and stops with several workers. Every wait is on a marker file the other worker writes, never on a sleep, so which group
    # is still running when the stop comes does not depend on how fast a process starts.
    $parallelRuns = 0
    function Invoke-ParallelRun([Collections.Specialized.OrderedDictionary]$Groups, [string[]]$RunnerArguments, [int]$Grace = 0) {
        $script:parallelRuns++
        $id = "par$($script:parallelRuns)"
        $root = Join-Path $work "$id\root"
        $sync = Join-Path $work "$id\sync"
        $temp = Join-Path $work "$id\temp"
        foreach ($folder in "$root\tools", $sync, $temp) { New-Item -ItemType Directory -Path $folder -Force | Out-Null }
        foreach ($name in '_common.ps1', '_evidence.ps1', '_progress.ps1', '_test_runner.ps1', '_validation.ps1', '_test_scheduler.ps1', '_test_history.ps1', '_test_cache.ps1', '_harness_audit.ps1', '_test_scope.ps1', '_wsl_deps.ps1', '_process.ps1', 'TestProcess.cs', 'TestContent.cs', 'TestScripts.cs') {
            Copy-Item -LiteralPath (Join-Path $tools $name) -Destination (Join-Path $root "tools\$name")
        }
        $wait = "function Wait-Marker([string]`$Name) { `$clock = [Diagnostics.Stopwatch]::StartNew(); while (-not (Test-Path -LiteralPath (Join-Path '$sync' `$Name))) { if (`$clock.Elapsed.TotalSeconds -gt 60) { 'FAIL: marker ' + `$Name + ' never appeared'; exit 3 }; Start-Sleep -Milliseconds 20 } }; function Set-Marker([string]`$Name) { Set-Content -LiteralPath (Join-Path '$sync' `$Name) -Value 'x' }; "
        $entries = @(foreach ($key in $Groups.Keys) {
                $spec = $Groups[$key]
                $code = ($spec.Code -replace '\{SYNC\}', $sync)
                if ($spec.Kind -eq 'block') {
                    "    @{ Name = '$key'; Scope = 'host'; Title = 'synthetic $key'; Block = { $wait$code } },"
                } else {
                    $file = New-Script "${id}_$($key -replace '-', '_')" ($wait + $code)
                    "    @{ Name = '$key'; Scope = 'host'; Title = 'synthetic $key'; Block = { Get-GroupResult (Invoke-Native '$shell' @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', '$file')) 'host' '$key' } },"
                }
            })
        $entries[-1] = $entries[-1].TrimEnd(',')
        $runner = [IO.File]::ReadAllText((Join-Path $tools 'test.ps1'))
        $listStart = $runner.IndexOf('$steps = @(')
        $listEnd = $runner.IndexOf("`n)", $listStart)
        $runner = $runner.Substring(0, $listStart) + "`$steps = @(`n" + ($entries -join "`n") + $runner.Substring($listEnd)
        [IO.File]::WriteAllText((Join-Path $root 'tools\test.ps1'), $runner, (New-Object Text.UTF8Encoding($true)))
        $savedTempNow = @($env:TEMP, $env:TMP, $env:SOS_CANCEL_GRACE_SECONDS)
        $env:TEMP = $temp
        $env:TMP = $temp
        if ($Grace) { $env:SOS_CANCEL_GRACE_SECONDS = "$Grace" }
        Start-Capture
        try {
            Start-Validation "Synthetic parallel run $id" 'test.ps1 -Full' @('Tests') $false $logs
            $null = Invoke-ValidationStep 'Tests' 'WINDOWS' $shell (Get-ShellArguments (Join-Path $root 'tools\test.ps1') (@('-Full', '-TimeoutSeconds', '30') + $RunnerArguments)) 120 'tests.log'
            $code = Complete-Validation
        } finally {
            $env:TEMP, $env:TMP = $savedTempNow[0], $savedTempNow[1]
            if ($null -eq $savedTempNow[2]) { Remove-Item Env:\SOS_CANCEL_GRACE_SECONDS -ErrorAction SilentlyContinue } else { $env:SOS_CANCEL_GRACE_SECONDS = $savedTempNow[2] }
            $null = Stop-Capture
        }
        $results = @{}
        foreach ($result in @($script:Validation.Results | Where-Object { $_.Parent -eq 'Tests' })) { $results[$result.Name] = $result }
        $pids = @{}
        foreach ($file in Get-ChildItem -LiteralPath $sync -Filter 'pid-*' -File) { $pids[$file.Name.Substring(4)] = (Get-Content -LiteralPath $file.FullName -Raw).Trim() }
        return [pscustomobject]@{
            Results = $results; Code = $code; Temp = $temp; Sync = $sync
            Seen = (@($results.Keys | Sort-Object | ForEach-Object { "$_=$($results[$_].Status)" }) -join ', ')
            Summary = (Read-Text (Join-Path $script:Validation.Directory 'summary.txt'))
            Left = @(Get-ChildItem -LiteralPath $temp -Force | ForEach-Object Name)
            Pids = $pids
            Log = { param($name) Read-Text (Join-Path $script:Validation.Directory "suites\$name.log") }
        }
    }
    function Test-ParallelRun([string]$Name, $Run, [string]$Statuses, [hashtable]$Totals) {
        Check ($Run.Seen -eq $Statuses -and $Run.Code -eq 1) "${Name}: expected [$Statuses] and exit code 1, received [$($Run.Seen)] and $($Run.Code)"
        $ran = @($Run.Results.Values | Where-Object { $_.Status -eq 'blocked' -and ($_.Seconds -ne 0 -or (Test-Path -LiteralPath (Join-Path $Run.Sync "ran-$($_.Name)"))) } | ForEach-Object { $_.Name })
        Check ($ran.Count -eq 0) "${Name}: a blocked group never ran, received [$($ran -join ', ')]"
        $line = [regex]::Match($Run.Summary, '(?m)^Passed: .*$').Value.Trim()
        foreach ($key in $Totals.Keys) { Check ($line -match "\b${key}: $($Totals[$key])( |$)") "${Name}: expected '${key}: $($Totals[$key])' in the totals, received '$line'" }
    }
    # Each way a stopped run can leave something behind is its own check.
    function Test-NothingLeft([string]$Name, $Run, [int]$Processes) {
        Check ($Run.Pids.Count -eq $Processes) "${Name}: $Processes program(s) recorded their process, received [$($Run.Pids.Keys -join ', ')]"
        $inside = @($Run.Left | ForEach-Object { Get-ChildItem -LiteralPath (Join-Path $Run.Temp $_) -Recurse -Force -ErrorAction SilentlyContinue | Select-Object -First 10 | ForEach-Object FullName })
        Check ($Run.Left.Count -eq 0) "${Name}: no temporary folder is left, received [$($Run.Left -join ', ')] holding [$($inside -join ', ')]"
        $alive = @(Get-SurvivingProcesses @($Run.Pids.Values))
        Check ($alive.Count -eq 0) "${Name}: every recorded process ended, still running [$($alive -join ', ')]"
    }
    # The synthetic programs record who they are: a PID alone may name another process by the time it is looked up.
    $who = '"$PID|$((Get-Process -Id $PID).StartTime.ToFileTimeUtc())"'

    $hang = "$who | Set-Content -LiteralPath (Join-Path '{SYNC}' 'pid-hang'); Set-Marker 'hang-started'; Start-Sleep 90"
    $failAfterHang = "Wait-Marker 'hang-started'; 'FAIL: real failure'; exit 1"

    # A started worker and queued groups: the failure is the only FAIL, the running group is INTERRUPTED through its own cleanup, the queue is BLOCKED.
    foreach ($round in 1, 2) {
        $two = Invoke-ParallelRun ([ordered]@{
                'p-fail' = @{ Kind = 'native'; Code = $failAfterHang }; 'p-hang' = @{ Kind = 'native'; Code = $hang }
                'p-q1' = @{ Kind = 'native'; Code = "Set-Marker 'ran-p-q1'" }; 'p-q2' = @{ Kind = 'native'; Code = "Set-Marker 'ran-p-q2'" }
            }) @('-FailFast', '-TestJobs', '2')
        Test-ParallelRun "two workers, round ${round}" $two 'p-fail=failed, p-hang=interrupted, p-q1=blocked, p-q2=blocked' @{ Passed = 0; Failed = 1; Interrupted = 1; Blocked = 2 }
        Check ($two.Results['p-hang'].Seconds -ge 1) "two workers, round ${round}: the interrupted group keeps its time, received $($two.Results['p-hang'].Seconds) s"
        $hangLog = & $two.Log 'p-hang'
        Check ($hangLog.Contains('stopped through its own cleanup')) "two workers, round ${round}: the stop was cooperative, received '$hangLog'"
        Test-NothingLeft "two workers, round ${round}" $two 1
    }

    # A group that finishes with its own result while the run is stopping keeps that result.
    $finishing = Invoke-ParallelRun ([ordered]@{
            'd-fail' = @{ Kind = 'native'; Code = "Wait-Marker 'done-started'; 'FAIL: real failure'; exit 1" }
            'd-done' = @{ Kind = 'block'; Code = "Set-Marker 'done-started'; while (-not (Test-GroupCancelled)) { Start-Sleep -Milliseconds 20 }; if (`$env:SOS_GROUP_TEMP -or `$env:SOS_CANCEL_FILE) { Result 'FAIL' 'a child of the worker would inherit its folder or its stop' } else { Result 'PASS' }" }
            'd-next' = @{ Kind = 'native'; Code = "Set-Marker 'ran-d-next'" }
        }) @('-FailFast', '-TestJobs', '2')
    Test-ParallelRun 'finished during the stop' $finishing 'd-done=passed, d-fail=failed, d-next=blocked' @{ Passed = 1; Failed = 1; Interrupted = 0; Blocked = 1 }
    Check ($finishing.Left.Count -eq 0) "finished during the stop: nothing is left behind ($($finishing.Left -join ', '))"

    # Residue left while the run is already stopping is still a safety stop and is not deleted.
    $late = Invoke-ParallelRun ([ordered]@{
            'l-fail' = @{ Kind = 'native'; Code = "Wait-Marker 'late-started'; 'FAIL: real failure'; exit 1" }
            'l-leak' = @{ Kind = 'block'; Code = "Set-Marker 'late-started'; while (-not (Test-GroupCancelled)) { Start-Sleep -Milliseconds 20 }; [IO.File]::WriteAllText((Join-Path `$env:TEMP 'leak.txt'), 'x'); Result 'PASS'" }
        }) @('-FailFast', '-TestJobs', '2')
    Test-ParallelRun 'residue during the stop' $late 'l-fail=failed, l-leak=failed' @{ Passed = 0; Failed = 2; Interrupted = 0; Blocked = 0 }
    Check ($late.Left.Count -eq 1 -and (Test-Path -LiteralPath (Join-Path $late.Temp "$($late.Left[0])\leak.txt"))) "residue during the stop: the folder stays untouched, received [$($late.Left -join ', ')]"

    # Two workers running when the third group fails, one worker queued behind them.
    $three = Invoke-ParallelRun ([ordered]@{
            'q-fail' = @{ Kind = 'native'; Code = "Wait-Marker 'hang-a-started'; Wait-Marker 'hang-b-started'; 'FAIL: real failure'; exit 1" }
            'q-hang-a' = @{ Kind = 'native'; Code = "$who | Set-Content -LiteralPath (Join-Path '{SYNC}' 'pid-a'); Set-Marker 'hang-a-started'; Start-Sleep 90" }
            'q-hang-b' = @{ Kind = 'native'; Code = "$who | Set-Content -LiteralPath (Join-Path '{SYNC}' 'pid-b'); Set-Marker 'hang-b-started'; Start-Sleep 90" }
            'q-queue-1' = @{ Kind = 'native'; Code = "Set-Marker 'ran-q-queue-1'" }; 'q-queue-2' = @{ Kind = 'native'; Code = "Set-Marker 'ran-q-queue-2'" }
        }) @('-FailFast', '-TestJobs', '3')
    Test-ParallelRun 'three workers' $three 'q-fail=failed, q-hang-a=interrupted, q-hang-b=interrupted, q-queue-1=blocked, q-queue-2=blocked' @{ Passed = 0; Failed = 1; Interrupted = 2; Blocked = 2 }
    Check ($three.Results['q-hang-a'].Seconds -ge 1 -and $three.Results['q-hang-b'].Seconds -ge 1) "three workers: an interrupted group keeps the time it ran, received $($three.Results['q-hang-a'].Seconds) s and $($three.Results['q-hang-b'].Seconds) s"
    Check ($three.Summary.Contains('q-hang-a: INTERRUPTED')) 'three workers: the report names the interrupted group'
    $failedStages = if ($three.Summary.Contains('FAILED STAGES')) { $three.Summary.Substring($three.Summary.IndexOf('FAILED STAGES')) } else { '' }
    $failedStages = $failedStages.Split(@('NOT EXECUTED'), [StringSplitOptions]::None)[0]
    Check ($failedStages.Contains('q-fail') -and -not $failedStages.Contains('q-hang') -and -not $failedStages.Contains('q-queue')) 'three workers: only the real failure is listed as a failed stage'
    Check ($three.Summary.Contains('[interrupted] q-hang-a') -and $three.Summary.Contains('[blocked] q-queue-1')) 'three workers: interrupted and blocked groups are listed as not executed'
    $interruptedLog = & $three.Log 'q-hang-a'
    Check ($interruptedLog.Contains('INTERRUPTED: stopped after')) "three workers: the interrupted group's own log says how long it ran, received '$interruptedLog'"
    Check (-not $interruptedLog.Contains('is not recognized')) "three workers: the synthetic runner has every helper test.ps1 loads, received '$interruptedLog'"
    Test-NothingLeft 'three workers' $three 2

    # The first group fails before the second is started: both need the Linux distribution, so the second never starts.
    $blocked = Invoke-ParallelRun ([ordered]@{
            'posix-sigpipe' = @{ Kind = 'native'; Code = "'FAIL: first'; exit 1" }
            'appimage-libs' = @{ Kind = 'native'; Code = "Set-Marker 'second-started'; Start-Sleep 90" }
        }) @('-FailFast', '-TestJobs', '2')
    Check ($blocked.Results['posix-sigpipe'].Status -eq 'failed' -and $blocked.Results['appimage-libs'].Status -eq 'blocked' -and $blocked.Results['appimage-libs'].Seconds -eq 0 -and -not (Test-Path -LiteralPath (Join-Path $blocked.Sync 'second-started'))) "a failure before the second worker exists blocks it, and it never ran ($($blocked.Seen))"
    Check ($blocked.Left.Count -eq 0) 'nothing is left after a run whose second group never started'

    # A worker that does not look at the stop (an in-process block): ended by force after the grace, its folder emptied by this run.
    $forced = Invoke-ParallelRun ([ordered]@{
            'f-fail' = @{ Kind = 'native'; Code = "Wait-Marker 'hang-started'; 'FAIL: real failure'; exit 1" }
            'f-hang' = @{ Kind = 'block'; Code = "[IO.File]::WriteAllText((Join-Path `$env:TEMP 'scratch.txt'), 'x'); $who | Set-Content -LiteralPath (Join-Path '{SYNC}' 'pid-hang'); Set-Marker 'hang-started'; Start-Sleep 90; Result 'PASS'" }
        }) @('-FailFast', '-TestJobs', '2') 1
    Check ($forced.Results['f-fail'].Status -eq 'failed' -and $forced.Results['f-hang'].Status -eq 'interrupted') "a worker that ignores the stop is INTERRUPTED ($($forced.Seen))"
    Check ((& $forced.Log 'f-hang').Contains('ended by force after 1 s of grace')) 'the report says the worker was ended by force after the grace'
    Test-NothingLeft 'worker ended by force' $forced 1

    # A safety stop (a group left residue): the running group stops through its own cleanup, nothing is deleted by the run, the exit code is the safety code.
    $safety = Invoke-ParallelRun ([ordered]@{
            's-leak' = @{ Kind = 'block'; Code = "Wait-Marker 'hang-started'; [IO.File]::WriteAllText((Join-Path `$env:TEMP 'leak.txt'), 'x'); Result 'PASS'" }
            's-hang' = @{ Kind = 'native'; Code = $hang }
            's-next' = @{ Kind = 'native'; Code = "Set-Marker 'ran-s-next'" }
        }) @('-TestJobs', '2')
    $leftFolders = @($safety.Left | Where-Object { $_ -like 'sos_group_test_*' })
    Test-ParallelRun 'residue stop' $safety 's-hang=interrupted, s-leak=failed, s-next=blocked' @{ Passed = 0; Failed = 1; Interrupted = 1; Blocked = 1 }
    Check ($safety.Code -ne 0 -and $safety.Summary -match 'residue') 'the residue stop fails the run and names the residue'
    Check ($leftFolders.Count -eq 1 -and (Test-Path -LiteralPath (Join-Path $safety.Temp "$($leftFolders[0])\leak.txt"))) "after a residue stop only the folder of the group that left residue remains, untouched ($($safety.Left -join ', '))"
    $alive = @(Get-SurvivingProcesses @($safety.Pids.Values))
    Check ($safety.Pids.Count -eq 1 -and $alive.Count -eq 0) "a residue stop ends the running program too, recorded $($safety.Pids.Count), still running [$($alive -join ', ')]"

    # A group whose checks reported no failure but whose temporary files could not be removed: FAIL with the path, never a failed check.
    $cleanTools = Join-Path $work 'cleanroot\tools'
    New-Item -ItemType Directory -Path $cleanTools | Out-Null
    foreach ($name in '_common.ps1', '_evidence.ps1', '_progress.ps1', '_test_runner.ps1', '_validation.ps1', '_test_scheduler.ps1', '_test_history.ps1', '_test_cache.ps1', '_harness_audit.ps1', '_test_scope.ps1', '_wsl_deps.ps1', '_process.ps1', 'TestProcess.cs', 'TestContent.cs', 'TestScripts.cs') {
        Copy-Item -LiteralPath (Join-Path $tools $name) -Destination (Join-Path $cleanTools $name)
    }
    $cleanCode = [ordered]@{
        'c-mixed' = "'954 checks'; 'FAIL: value'; 'CLEANUP|FAILED|X:\held\a.exe|Access denied'; exit 1"
        'c-clean' = "'954 checks, 47 of 47 mutations detected'; 'CLEANUP|FAILED|X:\held\a.exe|Access to the path is denied.'; exit 1"
        'c-next'  = "'12 checks, 0 failed'"
    }
    $cleanSynthetic = @(foreach ($key in $cleanCode.Keys) {
            $file = New-Script ($key -replace '-', '_') $cleanCode[$key]
            "    @{ Name = '$key'; Scope = 'host'; Title = 'synthetic $key'; Block = { Get-GroupResult (Invoke-Native '$shell' @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', '$file')) 'host' '$key' } },"
        })
    $cleanSynthetic[-1] = $cleanSynthetic[-1].TrimEnd(',')
    $cleanRunner = [IO.File]::ReadAllText((Join-Path $tools 'test.ps1'))
    $cleanStart = $cleanRunner.IndexOf('$steps = @(')
    $cleanEnd = $cleanRunner.IndexOf("`n)", $cleanStart)
    $cleanRunner = $cleanRunner.Substring(0, $cleanStart) + "`$steps = @(`n" + ($cleanSynthetic -join "`n") + $cleanRunner.Substring($cleanEnd)
    [IO.File]::WriteAllText((Join-Path $cleanTools 'test.ps1'), $cleanRunner, (New-Object Text.UTF8Encoding($true)))
    $env:TEMP = $runnerTemp
    $env:TMP = $runnerTemp
    Start-Capture
    try {
        Start-Validation 'Synthetic cleanup failure run' 'test.ps1 -Full' @('Tests') $false $logs
        $null = Invoke-ValidationStep 'Tests' 'WINDOWS' $shell (Get-ShellArguments (Join-Path $cleanTools 'test.ps1') @('-Full', '-Sequential', '-TimeoutSeconds', '30')) 120 'tests.log'
        $cleanExit = Complete-Validation
    } finally {
        $env:TEMP, $env:TMP = $savedTemp
        $null = Stop-Capture
    }
    $clean = @{}
    foreach ($result in @($script:Validation.Results | Where-Object { $_.Parent -eq 'Tests' })) { $clean[$result.Name] = $result }
    $cleanSeen = (@($clean.Keys | Sort-Object | ForEach-Object { "$_=$($clean[$_].Status)" }) -join ', ')
    Check ($clean['c-mixed'].Status -eq 'failed' -and $clean['c-mixed'].Detail -match 'exited with 1' -and $clean['c-mixed'].Detail -notmatch 'cleanup failed') "a cleanup error beside a failed check stays a failed check ($cleanSeen)"
    Check ($clean['c-clean'].Status -eq 'failed' -and $clean['c-clean'].Detail -match 'cleanup failed: X:\\held\\a\.exe: Access to the path is denied' -and $cleanExit -eq 1) 'a cleanup-only failure is a failed group that names the path and the error'
    Check ($clean['c-next'].Status -eq 'blocked' -and $clean['c-next'].Detail -match 'residue') 'a group that left residue stops the run before the next one'

    # A 5.1 child of PowerShell 7 keeps its own modules as a validation step too.
    $hashProbe = New-Script 'hash_probe' "if (-not (Get-Command Get-FileHash -ErrorAction SilentlyContinue)) { exit 1 }"
    Start-Capture
    Start-Validation 'Synthetic legacy child' 'test.ps1' @('hash') $false $logs
    $hashStep = Invoke-ValidationStep 'hash' 'WINDOWS' $legacy (Get-ShellArguments $hashProbe) 60
    $null = Complete-Validation
    $null = Stop-Capture
    Check ($hashStep.Status -eq 'passed') 'a validation step in Windows PowerShell has Get-FileHash'

    # One build log reference, and an APK that a later build wrote over is not offered as available.
    $sharedApk = Join-Path $work 'shared.apk'
    Start-Capture
    Start-Validation 'Synthetic artifacts' 'test.ps1' @('first', 'second') $false $logs
    foreach ($name in 'first', 'second') {
        $write = New-Script "write_$name" "'Build log: x.log'; 'Build log: x.log'; [IO.File]::WriteAllText('$sharedApk', '$name')"
        $judge = { param($step, $status) return @{ Info = @("APK $sharedApk", "SHA-256 $((Get-FileHash -LiteralPath $sharedApk -Algorithm SHA256).Hash.ToLowerInvariant())") } }
        $null = Invoke-ValidationStep $name 'ANDROID' $shell (Get-ShellArguments $write) 60 '' $judge
    }
    $null = Complete-Validation
    $null = Stop-Capture
    $summary = Read-Text (Join-Path $logs 'latest\summary.txt')
    $json = (Read-Text (Join-Path $logs 'latest\summary.json')) | ConvertFrom-Json
    $first = @($json.steps)[0].info -join "`n"
    $second = @($json.steps)[1].info -join "`n"
    Check (([regex]::Matches($summary, 'Build log: x\.log')).Count -eq 2) 'each step names its build log once'
    Check ($first.Contains('APK replaced after this step') -and $first.Contains('SHA-256 ') -and $second.Contains("APK $sharedApk")) 'an overwritten APK is recorded as history'
    Check ($summary.Contains('a later build of the same variant') -and $summary.Contains('Steps: 2 passed of 2 completed, 2 planned') -and
        $summary.Contains("Passed: $($json.totals.passed) | Failed: $($json.totals.failed)")) 'summary.txt and summary.json agree'

    # Interrupting a step ends what it started in WSL, and nothing else.
    $distro = $null
    if (Get-Command wsl.exe -ErrorAction SilentlyContinue) {
        $listed = Invoke-Wsl @('--list', '--quiet')
        $distro = $listed.Lines | ForEach-Object { $_.Trim() } | Where-Object { $_ -eq 'UbuntuBuild' } |
            Where-Object { (Invoke-Wsl @('-d', $_, '--exec', 'bash', '-c', 'true')).Code -eq 0 } | Select-Object -First 1
    }
    if (-not $distro) { Write-Output 'WSL interruption: SKIPPED (UbuntuBuild is not registered)' }
    else {
        function Test-LinuxAlive([string]$Id) { return (Invoke-Wsl @('-d', $distro, '--exec', 'bash', '-c', "kill -0 $Id")).Code -eq 0 }
        $outside = New-Object System.Diagnostics.ProcessStartInfo('wsl.exe')
        $outside.Arguments = ConvertTo-ArgumentString @('-d', $distro, '--exec', 'bash', '-c', 'echo $$; exec sleep 45')
        $outside.UseShellExecute = $false
        $outside.CreateNoWindow = $true
        $outside.RedirectStandardInput = $true
        $outside.RedirectStandardOutput = $true
        $null = Set-ChildEnvironment $outside 'wsl.exe'
        $unrelated = [Diagnostics.Process]::Start($outside)
        $unrelated.StandardInput.Close()
        $unrelatedId = "$($unrelated.StandardOutput.ReadLine())".Trim()
        $linux = 'setsid sleep 40 & echo PID $!; echo PID $$; sleep 40'
        $nested = New-Script 'nested_wsl' "& wsl.exe -d '$distro' --exec bash -c '$linux'"
        foreach ($case in @(@{ Name = 'direct'; File = 'wsl.exe'; Arguments = @('-d', $distro, '--exec', 'bash', '-c', $linux) },
                            @{ Name = 'nested'; File = $shell; Arguments = (Get-ShellArguments $nested) })) {
            Start-Capture
            Start-Validation 'Synthetic WSL interruption' 'test.ps1' @('wsl') $false $logs
            $step = New-ValidationStep 'wsl' 'LINUX'
            $script:Validation.Current = $step
            $script:Validation.Job = Start-ValidationProcess $case.File $case.Arguments 60
            $deadline = [DateTime]::UtcNow.AddSeconds(30)
            do {
                Read-ValidationOutput $script:Validation.Job $step
                $ids = @([regex]::Matches((Read-Text $step.Log), '(?m)^PID (\d+)') | ForEach-Object { $_.Groups[1].Value })
                Start-Sleep -Milliseconds 100
            } while ($ids.Count -lt 2 -and [DateTime]::UtcNow -lt $deadline)
            $alive = @($ids | Where-Object { Test-LinuxAlive $_ }).Count
            $code = Complete-Validation -Interrupted
            $null = Stop-Capture
            Check ($alive -eq 2) "the $($case.Name) WSL step is running before the interruption"
            Check (@($ids | Where-Object { Test-LinuxAlive $_ }).Count -eq 0) "interrupting a $($case.Name) WSL step leaves no Linux process"
            Check ($code -eq 1 -and (Read-Text (Join-Path $logs 'latest\summary.txt')).StartsWith('SONS OF SPARTA PC VALIDATION INTERRUPTED')) "a $($case.Name) WSL interruption is recorded"
        }
        Check ((Test-LinuxAlive $unrelatedId)) 'another run''s Linux process keeps running'
        $null = Invoke-Wsl @('-d', $distro, '--exec', 'bash', '-c', "kill $unrelatedId")
        $null = $unrelated.WaitForExit(10000)
        $unrelated.Dispose()
    }

    # test.ps1 -AndroidAll and -All with synthetic build and test scripts.
    $apkDir = Join-Path $work 'apk'
    New-Item -ItemType Directory -Path $apkDir | Out-Null
    $callLog = Join-Path $work 'calls.log'
    $fake = New-Script 'fake' @"
`$id = `$args[0]
`$rest = @(`$args | Select-Object -Skip 1)
Add-Content -LiteralPath '$callLog' -Value "`$id `$(`$rest -join ' ')"
if (`$id -eq 'linux' -and `$env:SOS_FAKE_LINUX_FAIL) { 'suite lifecycle-x failed'; exit 3 }
if (`$id -eq 'tests' -and `$rest -contains '-Full' -and `$env:SOS_FAKE_SAFETY) { 'Stopped: test residue left in the synthetic folder'; exit 86 }
if (`$id -eq 'tests' -and `$rest -contains '-Full' -and `$env:SOS_FAKE_WINDOWS_FAIL) { 'a group failed'; exit 1 }
if (`$id -eq 'tests') { '@@sos-plan|1'; '@@sos-result|windows|passed|1|Android synthetic tests|x|'; exit 0 }
if (`$id -ne 'android-build' -or `$rest -contains '-Check') { "ran `$id"; exit 0 }
`$abi = if (`$rest -contains 'x86_64') { 'x86_64' } else { 'arm64-v8a' }
`$configuration = if (`$rest -contains 'Release') { 'release' } else { 'debug' }
if (`$env:SOS_FAKE_BREAK -and `$rest -contains '-Gpu' -and `$rest -notcontains '-Fex') { 'gpu.cpp:3:1: error: broken on purpose'; Start-Sleep -Milliseconds 1100; exit 1 }
if (`$env:SOS_FAKE_BREAK -and `$rest -contains '-Fex' -and `$configuration -eq 'debug') { exit 0 }
`$apk = Join-Path '$apkDir' "sons-of-sparta-pc-android-`$abi-`$configuration.apk"
[IO.File]::WriteAllText(`$apk, "`$rest")
`$stamp = [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss')
[IO.File]::WriteAllText((`$apk -replace '\.apk`$', '.build.txt'), "fingerprint=`$stamp-test`nsha256=`$((Get-FileHash -LiteralPath `$apk -Algorithm SHA256).Hash.ToLowerInvariant())`n")
exit 0
"@

    function Invoke-Orchestration([bool]$All, [string]$SigningError, [bool]$SkipLinux = $true, [scriptblock]$Preflight = $null, [bool]$FailFast = $false) {
        Remove-Item -LiteralPath $callLog -Force -ErrorAction SilentlyContinue
        $context = New-ProjectValidationContext $work $SkipLinux
        $context.ApkDir = $apkDir
        $context.ValidationRoot = $logs
        $context.Command = { param($id, $arguments) @{ File = $shell; Arguments = (Get-ShellArguments $fake (@($id) + @($arguments | Where-Object { $_ }))) } }
        $context.Signing = { [pscustomobject]@{ Error = $SigningError; Sources = 'synthetic' } }
        $context.FinalCheck = { param($apk, $notBefore) @{ Error = ''; Info = @('synthetic check') } }
        $context.LinuxDistro = { $null }
        $context.Preflight = if ($Preflight) { $Preflight } else { { param($includeLinux) [pscustomobject]@{ Lines = @('[ok] synthetic preflight'); Errors = @(); LinuxBlocked = '' } } }
        $context.FailFast = $FailFast
        Start-Capture
        $code = Invoke-ProjectValidation $context $All $false
        $null = Stop-Capture
        $results = @{}
        foreach ($result in $script:Validation.Results) { $results[$result.Name] = $result.Status }
        return @{ Code = $code; Results = $results; Calls = @(if (Test-Path -LiteralPath $callLog) { Get-Content -LiteralPath $callLog }); Summary = (Read-Text (Join-Path $logs 'latest\summary.txt'))
                  Order = @($script:Validation.Results | Where-Object { -not $_.Parent } | ForEach-Object { $_.Name }) }
    }

    # An APK an earlier build left behind, which the next debug build does not replace.
    $staleApk = Join-Path $apkDir 'sons-of-sparta-pc-android-arm64-v8a-debug.apk'
    [IO.File]::WriteAllText($staleApk, 'stale')
    [IO.File]::WriteAllText(($staleApk -replace '\.apk$', '.build.txt'), "fingerprint=20200101-000000-test`nsha256=$((Get-FileHash -LiteralPath $staleApk -Algorithm SHA256).Hash.ToLowerInvariant())`n")
    $env:SOS_FAKE_BREAK = '1'
    $broken = Invoke-Orchestration $false ''
    Check (($broken.Order -join '|') -eq ((Get-ProjectValidationPlan $false) -join '|')) 'the steps run one by one in the planned order'
    Check ($broken.Results['ARM64 Debug'] -eq 'skipped' -and $broken.Results['ARM64 Debug + FEX'] -eq 'skipped' -and $broken.Results['x86_64 Debug'] -eq 'skipped' -and
        $broken.Summary.Contains('ARM64 Debug: SKIPPED') -and $broken.Summary.Contains('needs the video core') -and $broken.Summary.Contains('applies to arm64-v8a only')) 'the configurations this port cannot build are skipped with their reason'
    Check (@($broken.Calls | Where-Object { $_ -match '^android-build' -and ($_ -notmatch '-Gpu' -or $_ -match 'x86_64') }).Count -eq 0) 'no build is started for them'
    Check ($broken.Results['ARM64 Debug + GPU'] -eq 'failed' -and $broken.Summary.Contains('error: broken on purpose')) 'a broken configuration fails with its compile error'
    Check ($broken.Results['ARM64 Debug + FEX + GPU'] -eq 'failed' -and $broken.Summary.Contains('from an earlier build')) 'the next configuration still runs, and an APK left by an earlier build is rejected'
    Check ($broken.Results['ARM64 Release + FEX + GPU signed'] -eq 'passed' -and $broken.Results['Final APK validation'] -eq 'passed' -and $broken.Code -eq 1) 'the release is still validated and the run fails'
    Check ($broken.Summary.Contains('Android synthetic tests: PASS')) 'the Android test results are in the summary'
    Check (@($broken.Calls | Where-Object { $_ -match 'Release' -and $_ -match '-RequireSigned' -and $_ -match '-NoDist' }).Count -eq 1) 'the release is always signed and leaves dist alone'
    Check (@($broken.Calls | Where-Object { $_ -notmatch '^(android-build|tests)( |$)' -or $_ -match 'adb|install|device' }).Count -eq 0) 'nothing is copied to a device'

    $env:SOS_FAKE_BREAK = ''
    $unsigned = Invoke-Orchestration $false 'release signing is not configured'
    Check ($unsigned.Results['Release signing'] -eq 'failed' -and $unsigned.Results['ARM64 Release + FEX + GPU signed'] -eq 'blocked' -and
        $unsigned.Results['Final APK validation'] -eq 'blocked' -and $unsigned.Code -eq 1) 'without signing the release is blocked and nothing falls back'
    Check (@($unsigned.Calls | Where-Object { $_ -match 'Release' }).Count -eq 0 -and $unsigned.Results['ARM64 Debug + FEX + GPU'] -eq 'passed') 'the Debug builds still run'
    $clean = Invoke-Orchestration $false ''
    Check ($clean.Code -eq 0 -and $clean.Summary.StartsWith('SONS OF SPARTA PC VALIDATION PASSED') -and $clean.Summary.Contains('Skipped: 3 | Blocked: 0')) 'every buildable step passing exits 0, the unbuildable ones counted as skipped'
    $all = Invoke-Orchestration $true ''
    Check ($all.Results['Windows build'] -eq 'passed' -and $all.Results['Linux build (WSL)'] -eq 'skipped' -and $all.Results['Linux tests (WSL)'] -eq 'skipped' -and
        $all.Results['ARM64 Debug + GPU'] -eq 'passed' -and @($all.Calls | Where-Object { $_ -match '^tests -Full' }).Count -eq 1 -and
        -not $all.Results.ContainsKey('Android tests')) '-All runs Windows, the full tests and the Android builds once'
    $real = Get-ProjectStepCommand (New-ProjectValidationContext $work $true) 'tests' @('-Full')
    Check ((($real.Arguments | Select-Object -Skip 4) -join ' ') -match 'tools.test\.ps1 -Full$') 'the official test script gets -Full and nothing else'
    $noLinux = Invoke-Orchestration $true '' $false
    Check ($noLinux.Results['Linux build (WSL)'] -eq 'blocked' -and $noLinux.Results['Linux tests (WSL)'] -eq 'blocked' -and $noLinux.Code -eq 1) 'a required Linux build without WSL is blocked, not passed'
    Check ($clean.Results['Preflight'] -eq 'passed' -and $clean.Order[0] -eq 'Preflight') 'the preflight is the first step of a run and passes on a ready host'
    $badPreflight = Invoke-Orchestration $false '' $true { param($includeLinux) [pscustomobject]@{ Lines = @(); Errors = @('[fail] audit mutation anchor: test_x.ps1:3 the anchor is no longer in src/a.c: x'); LinuxBlocked = '' } }
    Check ($badPreflight.Results['Preflight'] -eq 'failed' -and $badPreflight.Summary.Contains('audit mutation anchor') -and $badPreflight.Results['ARM64 Debug + FEX + GPU'] -eq 'passed' -and $badPreflight.Code -eq 1) 'a failed preflight is reported with its findings and the independent steps still run'
    $linuxNotReady = Invoke-Orchestration $true '' $false { param($includeLinux) [pscustomobject]@{ Lines = @(); Errors = @('[fail] Linux build host: libva-dev'); LinuxBlocked = 'missing libva-dev' } }
    $linuxContext = $linuxNotReady
    Check ($linuxNotReady.Results['Linux build (WSL)'] -eq 'blocked' -and $linuxNotReady.Summary.Contains('missing libva-dev')) 'a Linux host the preflight found unready blocks the Linux build before it starts'
    $fast = Invoke-Orchestration $false '' $true { param($includeLinux) [pscustomobject]@{ Lines = @(); Errors = @('[fail] Android release signing: not configured'); LinuxBlocked = '' } } $true
    Check ($fast.Results['Preflight'] -eq 'failed' -and $fast.Results['Android prerequisites'] -eq 'blocked' -and $fast.Results['ARM64 Debug + FEX + GPU'] -eq 'blocked' -and
        $fast.Results['Final APK validation'] -eq 'blocked' -and $fast.Code -eq 1 -and $fast.Summary.Contains('FailFast')) '-FailFast stops after the failed preflight: the rest is BLOCKED with the reason, none started'
    Check (@($fast.Calls).Count -eq 0) '-FailFast starts no build or test process after the first failure'
    $fastAll = Invoke-Orchestration $true '' $true { param($includeLinux) [pscustomobject]@{ Lines = @(); Errors = @('[fail] x'); LinuxBlocked = '' } } $true
    Check ($fastAll.Results['Windows build'] -eq 'blocked' -and $fastAll.Results['Windows tests (-Full)'] -eq 'blocked' -and @($fastAll.Calls).Count -eq 0) '-FailFast with -All blocks the Windows build and tests too'
    $argsContext = New-ProjectValidationContext $work $true
    Check ($argsContext.FailFast -eq $false -and $argsContext.TestArguments.Count -eq 0) 'the validation context has no fail-fast and no test arguments by default'

    # build.ps1 and test.ps1 platform switches (Invoke-PlatformRun) on the same synthetic steps.
    $distroFake = { @{ Name = 'fake-distro'; Root = '/fake/root' } }
    function Invoke-PlatformOrchestration($Spec, [scriptblock]$Distro = $distroFake, [string]$SigningError = '', [bool]$FailFast = $false, [bool]$SkipLinux = $false, [scriptblock]$Preflight = $null) {
        Remove-Item -LiteralPath $callLog -Force -ErrorAction SilentlyContinue
        $global:PlatformPreflight = ''
        $context = New-ProjectValidationContext $work $SkipLinux
        $context.ApkDir = $apkDir
        $context.ValidationRoot = $logs
        $context.Command = { param($id, $arguments) @{ File = $shell; Arguments = (Get-ShellArguments $fake (@($id) + @($arguments | Where-Object { $_ }))) } }
        $context.Signing = { [pscustomobject]@{ Error = $SigningError; Sources = 'synthetic' } }
        $context.FinalCheck = { param($apk, $notBefore) @{ Error = ''; Info = @('synthetic check') } }
        $context.LinuxDistro = $Distro
        $context.LinuxCommand = { param($distro, $script, $arguments) @{ File = $shell; Arguments = (Get-ShellArguments $fake (@('linux', $script, $distro.Name) + @($arguments))) } }
        $context.Coverage = { param($results, $out) @{ File = $shell; Arguments = (Get-ShellArguments $fake (@('coverage') + @($results | ForEach-Object { Split-Path $_ -Leaf }))) } }
        $context.Preflight = if ($Preflight) { $Preflight } else { { param($includeLinux, $includeAndroid, $includeAudit) $global:PlatformPreflight = "linux=$includeLinux android=$includeAndroid audit=$includeAudit"; [pscustomobject]@{ Lines = @('[ok] synthetic preflight'); Errors = @(); LinuxBlocked = '' } } }
        $context.FailFast = $FailFast
        Start-Capture
        $code = Invoke-PlatformRun $context $Spec $false
        $null = Stop-Capture
        $results = @{}
        foreach ($result in $script:Validation.Results) { $results[$result.Name] = $result.Status }
        return @{ Code = $code; Results = $results; Calls = @(if (Test-Path -LiteralPath $callLog) { Get-Content -LiteralPath $callLog }); Summary = (Read-Text (Join-Path $logs 'latest\summary.txt'))
                  Order = @($script:Validation.Results | Where-Object { -not $_.Parent } | ForEach-Object { $_.Name }); Preflight = $global:PlatformPreflight }
    }
    function New-PlatformSpec([string]$Mode, [string[]]$Platforms, [string[]]$Filter = @(), [bool]$Clean = $false, [bool]$Full = $false) {
        return @{ Mode = $Mode; Windows = ($Platforms -contains 'Windows'); Linux = ($Platforms -contains 'Linux'); Android = ($Platforms -contains 'Android')
                  Clean = $Clean; Full = $Full; Filter = $Filter; Command = "synthetic $Mode $($Platforms -join ',')" }
    }
    $env:SOS_FAKE_BREAK = ''
    $env:SOS_FAKE_LINUX_FAIL = ''

    $linuxBuild = Invoke-PlatformOrchestration (New-PlatformSpec 'build' @('Linux'))
    Check (($linuxBuild.Order -join '|') -eq 'Preflight|Linux build (WSL)' -and $linuxBuild.Code -eq 0 -and $linuxBuild.Results['Linux build (WSL)'] -eq 'passed') '-Linux builds only Linux, after its preflight'
    Check (@($linuxBuild.Calls).Count -eq 1 -and $linuxBuild.Calls[0] -eq 'linux build.sh fake-distro') 'the Linux build is build.sh in the resolved distribution with no extra argument'
    Check ($linuxBuild.Preflight -eq 'linux=True android=False audit=False') 'the build preflight checks only the Linux host, not Android signing or the test audit'
    $windowsClean = Invoke-PlatformOrchestration (New-PlatformSpec 'build' @('Windows', 'Linux') @() $true)
    Check ($windowsClean.Calls -contains 'windows-build -Clean' -and $windowsClean.Calls -contains 'linux build.sh fake-distro --clean' -and $windowsClean.Code -eq 0) '-Clean reaches the Windows and the Linux build'
    Check ($windowsClean.Preflight -eq 'linux=True android=False audit=False' -and -not ($windowsClean.Calls -match 'android')) 'a Windows and Linux build never touches Android'
    $androidBuild = Invoke-PlatformOrchestration (New-PlatformSpec 'build' @('Android'))
    Check (($androidBuild.Order -join '|') -eq 'Preflight|Android prerequisites|Release signing|ARM64 Release + FEX + GPU signed|Final APK validation' -and $androidBuild.Code -eq 0) '-Android runs the prerequisites, the signing check, the signed release and the APK validation'
    Check (@($androidBuild.Calls | Where-Object { $_ -match 'Release' -and $_ -match '-Fex' -and $_ -match '-Gpu' -and $_ -match '-RequireSigned' -and $_ -match '-NoDist' }).Count -eq 1 -and @($androidBuild.Calls | Where-Object { $_ -match 'Debug|x86_64' }).Count -eq 0) '-Android builds the Release with FEX and GPU only, signed, leaving dist alone'
    Check ($androidBuild.Preflight -eq 'linux=False android=True audit=False') 'the Android build preflight checks the signing key only'
    $androidUnsigned = Invoke-PlatformOrchestration (New-PlatformSpec 'build' @('Android')) $distroFake 'release signing is not configured'
    Check ($androidUnsigned.Results['ARM64 Release + FEX + GPU signed'] -eq 'blocked' -and $androidUnsigned.Results['Final APK validation'] -eq 'blocked' -and $androidUnsigned.Code -eq 1 -and @($androidUnsigned.Calls | Where-Object { $_ -match 'Release' }).Count -eq 0) '-Android without signing is blocked with no unsigned fallback and fails the run'
    $everything = Invoke-PlatformOrchestration (New-PlatformSpec 'build' @('Windows', 'Linux', 'Android'))
    Check ($everything.Code -eq 0 -and $everything.Order[0] -eq 'Preflight' -and $everything.Order[1] -eq 'Windows build' -and $everything.Order[2] -eq 'Linux build (WSL)' -and $everything.Order[-1] -eq 'Final APK validation') '-All builds the three platforms in one report'
    Check ($everything.Preflight -eq 'linux=True android=True audit=False') 'every host dependency is checked before the first build'
    $noWsl = Invoke-PlatformOrchestration (New-PlatformSpec 'build' @('Linux')) { $null }
    Check ($noWsl.Results['Linux build (WSL)'] -eq 'blocked' -and $noWsl.Code -eq 1 -and $noWsl.Summary.Contains('UbuntuBuild is not registered')) 'a missing UbuntuBuild blocks the Linux build with the reason and fails the run'
    $linuxNotReady = Invoke-PlatformOrchestration (New-PlatformSpec 'build' @('Linux')) $distroFake '' $false $false { param($l, $a, $u) [pscustomobject]@{ Lines = @(); Errors = @('[fail] Linux build host: libva-dev'); LinuxBlocked = 'missing libva-dev' } }
    Check ($linuxNotReady.Results['Preflight'] -eq 'failed' -and $linuxNotReady.Results['Linux build (WSL)'] -eq 'blocked' -and $linuxNotReady.Summary.Contains('missing libva-dev') -and @($linuxNotReady.Calls).Count -eq 0) 'a missing dependency found by the preflight blocks the build before it starts'

    $linuxAll = Invoke-PlatformOrchestration (New-PlatformSpec 'test' @('Linux'))
    Check (($linuxAll.Order -join '|') -eq 'Linux tests (WSL)' -and $linuxAll.Calls[0] -eq 'linux build.sh fake-distro --test') '-Linux without a filter runs the whole Linux gate through build.sh --test'
    $linuxFilter = Invoke-PlatformOrchestration (New-PlatformSpec 'test' @('Linux') @('lifecycle-*', 'avplayer'))
    Check (@($linuxFilter.Calls).Count -eq 1 -and $linuxFilter.Calls[0] -ceq 'linux build.sh fake-distro --only lifecycle-*,avplayer' -and $linuxFilter.Code -eq 0) '-Linux -Filter runs only the named suites, wildcards intact, and never the whole gate'
    $linuxFailed = $null
    $env:SOS_FAKE_LINUX_FAIL = '1'
    try { $linuxFailed = Invoke-PlatformOrchestration (New-PlatformSpec 'test' @('Linux', 'Android')) } finally { $env:SOS_FAKE_LINUX_FAIL = '' }
    Check ($linuxFailed.Results['Linux tests (WSL)'] -eq 'failed' -and $linuxFailed.Code -eq 1 -and $linuxFailed.Summary.Contains('lifecycle-x failed') -and $linuxFailed.Results['Android tests'] -eq 'passed') 'a failed Linux suite fails the run with its output and does not hide the Android result'
    $env:SOS_FAKE_LINUX_FAIL = '1'
    try { $linuxFast = Invoke-PlatformOrchestration (New-PlatformSpec 'test' @('Linux', 'Android')) $distroFake '' $true } finally { $env:SOS_FAKE_LINUX_FAIL = '' }
    Check ($linuxFast.Results['Android tests'] -eq 'blocked' -and $linuxFast.Summary.Contains('FailFast') -and @($linuxFast.Calls | Where-Object { $_ -like 'tests*' }).Count -eq 0) '-FailFast stops the platforms after a failed Linux step'
    $allPlatforms = New-PlatformSpec 'test' @('Windows', 'Linux', 'Android') @() $false $true
    foreach ($case in @(@{ Name = 'a filesystem safety failure'; Variable = 'SOS_FAKE_SAFETY'; FailFast = $false; Stops = $true },
                        @{ Name = 'a filesystem safety failure with -FailFast'; Variable = 'SOS_FAKE_SAFETY'; FailFast = $true; Stops = $true },
                        @{ Name = 'an ordinary failure'; Variable = 'SOS_FAKE_WINDOWS_FAIL'; FailFast = $false; Stops = $false },
                        @{ Name = 'an ordinary failure with -FailFast'; Variable = 'SOS_FAKE_WINDOWS_FAIL'; FailFast = $true; Stops = $true })) {
        [Environment]::SetEnvironmentVariable($case.Variable, '1')
        try { $stopped = Invoke-PlatformOrchestration $allPlatforms $distroFake '' $case.FailFast } finally { [Environment]::SetEnvironmentVariable($case.Variable, $null) }
        $laterCalls = @($stopped.Calls | Where-Object { $_ -like 'linux*' -or $_ -eq 'tests -AndroidTests' -or $_ -like 'coverage*' })
        if ($case.Stops) {
            Check ($stopped.Results['Windows tests (-Full)'] -eq 'failed' -and $stopped.Results['Linux tests (WSL)'] -eq 'blocked' -and $stopped.Results['Android tests'] -eq 'blocked' -and
                $stopped.Results['Feature coverage'] -eq 'blocked' -and $laterCalls.Count -eq 0 -and $stopped.Code -eq 1) "$($case.Name) blocks Linux, Android and the coverage and starts none of them"
        } else {
            Check ($stopped.Results['Windows tests (-Full)'] -eq 'failed' -and $stopped.Results['Linux tests (WSL)'] -eq 'passed' -and $stopped.Results['Android tests'] -eq 'passed' -and $stopped.Code -eq 1) "$($case.Name) keeps the other platforms running"
        }
        if ($case.Variable -eq 'SOS_FAKE_SAFETY') { Check ($stopped.Summary.Contains('filesystem safety failure')) "$($case.Name) is named in the report" }
    }
    $androidFilter = Invoke-PlatformOrchestration (New-PlatformSpec 'test' @('Android') @('native-hooks'))
    Check (@($androidFilter.Calls).Count -eq 1 -and $androidFilter.Calls[0] -eq 'tests -AndroidTests -Filter native-hooks' -and $androidFilter.Results['Android tests'] -eq 'passed') 'the Android filter reaches test.ps1 -AndroidTests unchanged'
    $fullRun = Invoke-PlatformOrchestration (New-PlatformSpec 'test' @('Windows', 'Linux', 'Android') @() $false $true)
    Check (($fullRun.Order[0..2] -join '|') -eq 'Windows tests (-Full)|Linux tests (WSL)|Android tests' -and @($fullRun.Calls | Where-Object { $_ -eq 'tests -Full' }).Count -eq 1 -and @($fullRun.Calls | Where-Object { $_ -eq 'tests -AndroidTests' }).Count -eq 1) 'a run of every platform starts each group once'
    Check ($fullRun.Order -contains 'Feature coverage' -and $fullRun.Order[-1] -eq 'Feature coverage') 'a complete run ends with the feature coverage of its own results'
    $skipped = Invoke-PlatformOrchestration (New-PlatformSpec 'test' @('Linux')) $distroFake '' $false $true
    Check ($skipped.Results['Linux tests (WSL)'] -eq 'skipped' -and @($skipped.Calls).Count -eq 0) 'a skipped Linux step is reported as skipped, never as a pass'
    Check (@($noWsl.Calls).Count -eq 0 -and $noWsl.Code -eq 1) 'a blocked step starts nothing'

    Check ("$(Get-RealApkState)" -ceq $realApks) 'the real APKs and their records are untouched'
} finally {
    [Console]::SetOut($console)
    foreach ($name in $previous.Keys) { [Environment]::SetEnvironmentVariable($name, $previous[$name]) }
    Remove-OwnFolder $work 'sos_validation_test_'
}

# The failures a step's log holds: real ones first, grouped by cause with a count, self-reported passes never.
$esc = [char]27
$failureDir = Join-Path $temp ('sos-validation-failures-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $failureDir | Out-Null
$failureLog = Join-Path $failureDir 'failure-classification.log'
$failureLines = New-Object System.Collections.Generic.List[string]
$failureLines.Add("  [ok] a failed file keeps the short detail and the whole error: text of the message")
$failureLines.Add("  [ok] error: this is only a passing line that quotes an error:")
$failureLines.Add("  mutation detected: 'x' (error: expected compile failure text)")
$failureLines.Add("  ${esc}[31m[fail]${esc}[0m mutation 'a' did not compile")
$failureLines.Add("tests\a.cpp:3:10: fatal error: 'missing.h' file not found")
for ($i = 0; $i -lt 36; $i++) {
    $failureLines.Add("  [fail] mutation 'tree $i' compiles")
    $failureLines.Add("E:\Temp\run$i\src\sos_cheat_patch.c:14:10: fatal error: 'sos_guest_call.h' file not found")
}
$failureLines.Add("  [fail] check 'value' expected 1 got 2")
$failureLines.Add("ld.lld: error: undefined symbol: runtime_x")
$failureLines.Add("mutation text not found in E:\Temp\w\file.c: foo")
$failureLines.Add("TIMEOUT: stopped after 30 s")
$failureLines.Add("FAIL: test_x.ps1 exited with 1")
try {
    [IO.File]::WriteAllLines($failureLog, $failureLines)
    $found = @(Get-ValidationFailures $failureLog)
} finally { Remove-OwnFolder $failureDir 'sos-validation-failures-' }
$texts = @($found | ForEach-Object { $_.Text })
Check (@($texts | Where-Object { $_ -match 'a failed file keeps|only a passing line|expected compile failure' }).Count -eq 0) 'lines that report a pass are not listed as errors'
Check (@($found | Where-Object { $_.Text -match 'sos_guest_call.h' }).Count -eq 1) 'one cause repeated in 36 folders is one entry'
Check ((@($found | Where-Object { $_.Text -match 'sos_guest_call.h' })[0]).Count -eq 36) 'with its count'
$grouped = @($found | Where-Object { $_.Text -match "mutation 'tree \d+' compiles" })
Check ($grouped.Count -eq 1 -and $grouped[0].Count -eq 36) 'mutation failures are grouped whatever the mutation name'
Check ($grouped[0].Text -match "mutation 'tree 0' compiles" -and "$($grouped[0].Context)" -match "also: 'tree 1', 'tree 2'.* and 30 more") 'and the group names its mutations'
Check (@($found | Where-Object { $_.Text -match 'did not compile' }).Count -eq 1) '[fail] lines with terminal colours are recognised'
Check (@($found | Where-Object { $_.Text -match 'mutation text not found' }).Count -eq 1) 'a broken mutation anchor is an error'
$rank = @{}
foreach ($entry in $found) { $rank[$entry.Text] = $entry.Rank }
$order = @($found | ForEach-Object { $_.Rank })
Check (($order | Sort-Object) -join ',' -eq ($order -join ',')) 'errors are ordered by kind: assertions, compiler, linker, mutations, timeouts, the wrapper last'
Check ($found[-1].Text -match '^FAIL: test_x\.ps1 exited with 1') 'the wrapper line that only repeats the exit code comes last'
Check ($found.Count -le 12) 'the report stays short'

Write-Output "validation tests: $script:checks checks, $script:failures failed"
if ($script:failures) { exit 1 }
exit 0
