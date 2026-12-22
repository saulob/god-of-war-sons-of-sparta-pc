# Scheduling of tools\test.ps1 groups (tools\_test_scheduler.ps1): the job policy, which queued group may start next, the
# worker record, and the runner itself on cheap groups run as workers, in parallel, fail-fast and sequentially. The groups
# started are the ones that only read files; no compile, game, launcher or window.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $root 'tools\_test_scheduler.ps1')
. (Join-Path $root 'tools\_common.ps1')
. (Join-Path $root 'tools\_test_runner.ps1')
$failures = 0
$checks = 0
function Check([bool]$Ok, [string]$What) {
    $script:checks++
    if (-not $Ok) { $script:failures++; Write-Output "FAIL $What" }
}

Write-Output 'job policy'
Check ((Get-TestJobPolicy 0 '' $false 32).Jobs -eq 3) 'default is 3 jobs on a big CPU'
Check ((Get-TestJobPolicy 0 '' $false 8).Jobs -eq 2) 'a small CPU gets fewer'
Check ((Get-TestJobPolicy 0 '' $false 2).Jobs -eq 1 -and -not (Get-TestJobPolicy 0 '' $false 2).Parallel) 'one job is not parallel'
Check ((Get-TestJobPolicy 4 '' $false 32).Jobs -eq 4) '-TestJobs 4 gives 4'
Check ((Get-TestJobPolicy 9 '' $false 32).Jobs -eq 4) 'never more than 4 groups at once'
Check ((Get-TestJobPolicy 0 '2' $false 32).Jobs -eq 2 -and (Get-TestJobPolicy 0 '2' $false 32).From -eq 'SOS_TEST_JOBS') 'SOS_TEST_JOBS applies'
Check ((Get-TestJobPolicy 0 '99' $false 32).Jobs -eq 3 -and (Get-TestJobPolicy 0 'x' $false 32).Jobs -eq 3) 'an invalid SOS_TEST_JOBS is ignored'
Check ((Get-TestJobPolicy 3 '2' $false 32).Jobs -eq 3) '-TestJobs wins over SOS_TEST_JOBS'
Check ((Get-TestJobPolicy 4 '4' $true 32).Jobs -eq 1 -and (Get-TestJobPolicy 4 '4' $true 32).From -eq '-Sequential') '-Sequential wins over everything'

Write-Output 'next group'
function Entry([string]$Name, [int]$Index, [string[]]$Resources = @(), [bool]$Alone = $false, [double]$Estimate = 30) { New-QueuedGroup $Name $Index $Resources $Alone $Estimate }
$queue = @((Entry 'a' 0 @() $false 10), (Entry 'b' 1 @() $false 90), (Entry 'c' 2 @() $false 50))
Check ((Select-NextGroup $queue @()).Name -eq 'b') 'the longest expected group starts first'
$queue = @((Entry 'a' 0 @() $false 30), (Entry 'b' 1 @() $false 30))
Check ((Select-NextGroup $queue @()).Name -eq 'a') 'ties keep the order of the list'
$queue = @((Entry 'l1' 0 @('wsl') $false 10), (Entry 'l2' 1 @('wsl') $false 500), (Entry 'x' 2 @() $false 5))
Check ((Select-NextGroup $queue @()).Name -eq 'l1') 'a resource keeps the order of the list even when a later group is longer'
$running = @((Entry 'l1' 0 @('wsl') $false 10))
Check ((Select-NextGroup @((Entry 'l2' 1 @('wsl') $false 500), (Entry 'x' 2 @() $false 5)) $running).Name -eq 'x') 'a group needing a held resource waits; another starts'
Check ($null -eq (Select-NextGroup @((Entry 'l2' 1 @('wsl') $false 500)) $running)) 'nothing starts when the only queued group needs a held resource'
$two = @((Entry 'cpu' 0 @('wsl', 'gpu') $false 1), (Entry 'g' 1 @('gpu') $false 99))
Check ((Select-NextGroup $two @()).Name -eq 'cpu') 'a group with two resources goes before a later user of one of them'
$alone = @((Entry 'solo' 0 @() $true 999), (Entry 'x' 1 @() $false 1))
Check ((Select-NextGroup $alone @()).Name -eq 'x') 'an alone group waits for the ordinary ones'
Check ((Select-NextGroup @((Entry 'solo' 0 @() $true 999)) @()).Name -eq 'solo') 'and starts when it is the last'
$runnerSource = [IO.File]::ReadAllText((Join-Path $root 'tools\test.ps1'))
Check ($runnerSource -match "'posix-sigpipe' = @\{ Resources = 'wsl' \}" -and $runnerSource -match "'appimage-libs' = @\{ Resources = 'wsl' \}") 'two groups of the validation scenario that never starts its second worker both hold the wsl resource'
$serial = @((Entry 'first' 0 @('wsl') $false 5), (Entry 'second' 1 @('wsl') $false 500))
Check ((Select-NextGroup $serial @()).Name -eq 'first' -and $null -eq (Select-NextGroup @($serial[1]) @($serial[0]))) 'while the first of two groups of one resource runs, the second cannot start, so a stop at that moment finds it still queued'
Check ($null -eq (Select-NextGroup @((Entry 'solo' 0 @() $true 999)) @((Entry 'x' 1 @() $false 1)))) 'it does not start beside a running group'
Check ($null -eq (Select-NextGroup @((Entry 'x' 1 @() $false 1)) @((Entry 'solo' 0 @() $true 999)))) 'nothing starts beside a running alone group'
Check ($null -eq (Select-NextGroup @() @())) 'an empty queue starts nothing'

Write-Output 'worker record'
$record = [ordered]@{ State = 'FAIL'; Reason = 'x exited with 1'; Status = 'failed'; Checks = 12; Lines = @('one', 'two "quoted"'); Skipped = @(); Data = @('g: no data') }
$line = Format-WorkerRecord $record
Check ($line.StartsWith('@@sos-worker ') -and $line -notmatch "`n") 'the record is one line'
$back = Read-WorkerRecord @('output', $line, 'tail')
Check ($back.State -eq 'FAIL' -and $back.Checks -eq 12 -and @($back.Lines).Count -eq 2 -and $back.Lines[1] -eq 'two "quoted"' -and @($back.Data).Count -eq 1) 'the record round-trips'
Check ($null -eq (Read-WorkerRecord @('output only'))) 'no record when the worker ended without one'
Check ($null -eq (Read-WorkerRecord @('@@sos-worker {broken'))) 'a damaged record is no record'
Check ((@(Get-WorkerDisplayLines @('a', $line, 'b')) -join ',') -eq 'a,b') 'the record is not displayed'

Write-Output 'build contract with groups that did not finish'
function Outcome([string]$Name, [string]$State) { [pscustomobject]@{ Name = $Name; Scope = 'build'; Passed = ($State -eq 'PASS'); State = $State } }
$builds = @('CUSA57767-1.00', 'CUSA57767-1.01')
function Contract([object[]]$Groups) { @(Format-BuildEvidenceSummary $builds @() $Groups | Where-Object { $_ -match '^\s+contract:' }) }
$interrupted = Contract @((Outcome 'a' 'PASS'), (Outcome 'cheats' 'INTERRUPTED'), (Outcome 'q' 'BLOCKED'))
Check ($interrupted.Count -eq 2 -and $interrupted[0] -match 'INCOMPLETE \(not finished: cheats, q\)' -and $interrupted[0] -notmatch 'FAIL') 'an interrupted or blocked build group is not a contract failure'
$mixed = Contract @((Outcome 'a' 'FAIL'), (Outcome 'cheats' 'INTERRUPTED'))
Check ($mixed[1] -match 'FAIL \(a\); not finished: cheats') 'a real failure stays a failure and the unfinished group is named apart'
Check ((Contract @((Outcome 'a' 'PASS'), (Outcome 'b' 'PASS')))[0] -match 'PASS \(2 build groups\)') 'passing groups keep the PASS contract'
$cleanupOnly = Contract @((Outcome 'a' 'PASS'), (Outcome 'cheats' 'CLEANUP'))
Check ($cleanupOnly[0] -match 'INCOMPLETE \(checks passed but cleanup failed: cheats\)' -and $cleanupOnly[0] -cnotmatch 'FAIL') 'a group whose checks passed and whose cleanup failed is not a contract failure'
$cleanupAndFail = Contract @((Outcome 'a' 'FAIL'), (Outcome 'cheats' 'CLEANUP'))
Check ($cleanupAndFail[0] -match 'FAIL \(a\); checks passed but cleanup failed: cheats') 'a real failure and a cleanup failure are told apart'
function Image([object[]]$Records) { ,@(Format-BuildEvidenceSummary @('CUSA57767-1.00') $Records @() | Where-Object { $_ -match '^\s+real image:' }) }
function Record([string]$Group, [bool]$Passed, [bool]$Cleanup) { [pscustomobject]@{ Group = $Group; Scope = 'build'; Passed = $Passed; Cleanup = $Cleanup; Kind = 'image'; Build = 'CUSA57767-1.00'; State = 'REAL IMAGE'; Detail = 'x' } }
$cleanupImage = Image @((Record 'cheats' $true $true), (Record 'other' $true $false))
Check ($cleanupImage[0] -match 'PASS \(2 groups, REAL IMAGE\); cleanup failed in cheats' -and $cleanupImage[0] -cnotmatch 'FAIL') 'the real image evidence of a group whose cleanup failed stays PASS and names the cleanup'
Check ((Image @((Record 'cheats' $false $false)))[0] -match 'FAIL \(cheats\)') 'a real image failure is still a failure'
Check ((Contract @(@{ Name = 'legacy'; Scope = 'build'; Passed = $false }))[0] -match 'FAIL \(legacy\)') 'a group without a state that did not pass is still a failure'

Write-Output 'runner'
$shell = (Get-Process -Id $PID).Path
$temp = New-SosTestDirectory 'scheduler'
try {
    $history = Join-Path $temp 'hist\timings.json'
    function Invoke-Runner([string[]]$Arguments, [hashtable]$Environment = @{}, [string]$Exe = $shell) {
        $info = New-Object System.Diagnostics.ProcessStartInfo($Exe)
        $info.Arguments = ConvertTo-ArgumentString (@('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $root 'tools\test.ps1')) + $Arguments)
        $info.UseShellExecute = $false
        $info.CreateNoWindow = $true
        $info.RedirectStandardOutput = $true
        $info.RedirectStandardError = $true
        $info.EnvironmentVariables['SOS_VALIDATION_CHILD'] = '1'
        $info.EnvironmentVariables['SOS_TEST_HISTORY'] = $history
        $info.EnvironmentVariables['SOS_TEST_CACHE_MODE'] = 'off'
        foreach ($key in $Environment.Keys) { $info.EnvironmentVariables[$key] = $Environment[$key] }
        $process = [Diagnostics.Process]::Start($info)
        $out = $process.StandardOutput.ReadToEndAsync()
        $err = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit(240000)) { $process.Kill(); return @{ Code = -1; Text = 'timed out' } }
        return @{ Code = $process.ExitCode; Text = ($out.Result + $err.Result) }
    }
    $list = Invoke-Runner @('-List')
    Check ($list.Code -eq 0 -and $list.Text -match '(?m)^install\s+host\s+wsl\s' -and $list.Text -match '(?m)^stream\s+host\s+net,alone\s') '-List shows the resource and alone lanes of the schedule'
    $worker = Invoke-Runner @('-GroupWorker', 'temp-dirs')
    $workerRecord = Read-WorkerRecord @($worker.Text -split "`r?`n")
    Check ($worker.Code -eq 0 -and $workerRecord -and $workerRecord.State -eq 'PASS' -and $workerRecord.Status -eq 'passed' -and $workerRecord.Checks -gt 0) 'a group worker runs one group and ends with its record'
    Check ((Invoke-Runner @('-GroupWorker', 'no-such-group')).Code -eq 2) 'a worker for an unknown group fails'
    $parallel = Invoke-Runner @('-Filter', 'temp-dirs,build-run-rebuild,git-whitespace', '-TestJobs', '3')
    Check ($parallel.Code -eq 0 -and $parallel.Text -match 'Running up to 3 groups' -and $parallel.Text -match 'temp-dirs\s+PASS' -and $parallel.Text -match 'build-run-rebuild\s+PASS' -and $parallel.Text -match 'Failed: 0') 'three groups run beside each other and pass'
    Check ((Test-Path -LiteralPath $history) -and (Get-Content -Raw -LiteralPath $history) -match 'windows\|groups\|temp-dirs') 'the duration of a passing group is recorded in the history'
    $sequential = Invoke-Runner @('-Filter', 'temp-dirs,git-whitespace', '-Sequential')
    Check ($sequential.Code -eq 0 -and $sequential.Text -notmatch 'Running up to' -and $sequential.Text -match 'Failed: 0') '-Sequential runs in this process'
    $single = Invoke-Runner @('-Filter', 'temp-dirs', '-TestJobs', '4')
    Check ($single.Code -eq 0 -and $single.Text -notmatch 'Running up to') 'one selected group needs no workers'
    Check ((Invoke-Runner @('-Sequential', '-TestJobs', '2', '-Filter', 'temp-dirs')).Code -ne 0) '-Sequential and -TestJobs do not combine'
    Check ((Invoke-Runner @('-TestJobs', '9', '-Filter', 'temp-dirs')).Code -ne 0) '-TestJobs above 4 is refused'

    # The result cache on real, cheap groups: every nested run is its own validation run, with its own cache folder.
    $cacheEnvironment = { param([string]$Name) @{ SOS_TEST_CACHE = (Join-Path $temp "cache-$Name"); SOS_TEST_CACHE_MODE = 'use'; SOS_TEST_SESSION = [guid]::NewGuid().ToString('N').Substring(0, 12) } }
    $env1 = & $cacheEnvironment 'main'
    $coldRun = Invoke-Runner @('-Filter', 'progress-reporter') $env1
    Check ($coldRun.Code -eq 0 -and $coldRun.Text -match 'Result cache \(use\): 0 of 1' -and $coldRun.Text -match 'Groups: 1 run now, 0 CACHED PASS' -and $coldRun.Text -notmatch 'CACHED PASS:') 'the first run runs the group and stores its result'
    $env2 = & $cacheEnvironment 'main'
    $warmRun = Invoke-Runner @('-Filter', 'progress-reporter') $env2
    Check ($warmRun.Code -eq 0 -and $warmRun.Text -match 'CACHED PASS: evidence of' -and $warmRun.Text -match 'Groups: 0 run now, 1 CACHED PASS' -and $warmRun.Text -match 'progress-reporter\s+CACHED') 'the second run shows a CACHED PASS, with its origin, and runs nothing'
    Check ($warmRun.Text -notmatch 'progress reporter tests passed: \d+ checks\s*\r?\n\s*PASS') 'a cached group is not reported as a PASS'
    $env3 = & $cacheEnvironment 'main'
    $freshRun = Invoke-Runner @('-Filter', 'progress-reporter', '-Fresh') $env3
    Check ($freshRun.Code -eq 0 -and $freshRun.Text -match 'Groups: 1 run now, 0 CACHED PASS' -and $freshRun.Text -match 'runs \(-Fresh runs every selected check\)') '-Fresh runs the group again and says why'
    $offRun = Invoke-Runner @('-Filter', 'progress-reporter') (& { $off = & $cacheEnvironment 'main'; $off['SOS_TEST_CACHE_MODE'] = 'off'; $off })
    Check ($offRun.Code -eq 0 -and $offRun.Text -notmatch 'CACHED PASS:' -and $offRun.Text -notmatch 'Result cache' -and $offRun.Text -match 'Groups: 1 run now') 'with the cache off every group runs'
    foreach ($entry in @(Get-ChildItem -LiteralPath (Join-Path $temp 'cache-main\groups') -Recurse -File)) { [IO.File]::WriteAllText($entry.FullName, 'damaged') }
    $damagedRun = Invoke-Runner @('-Filter', 'progress-reporter') (& $cacheEnvironment 'main')
    Check ($damagedRun.Code -eq 0 -and $damagedRun.Text -match 'Groups: 1 run now, 0 CACHED PASS') 'a damaged cache is a miss: the group runs and the run passes'
    $repairedRun = Invoke-Runner @('-Filter', 'progress-reporter') (& $cacheEnvironment 'main')
    Check ($repairedRun.Code -eq 0 -and $repairedRun.Text -match 'Groups: 0 run now, 1 CACHED PASS') 'the damaged entry was replaced by a good one'
    $resumeEnvironment = & $cacheEnvironment 'resume'
    $null = Invoke-Runner @('-Filter', 'progress-reporter') $resumeEnvironment
    $resumed = Invoke-Runner @('-Filter', 'progress-reporter,feature-coverage', '-TestJobs', '2') (& $cacheEnvironment 'resume')
    Check ($resumed.Code -eq 0 -and $resumed.Text -match 'Groups: 1 run now, 1 CACHED PASS' -and $resumed.Text -match 'progress-reporter\s+CACHED' -and $resumed.Text -match 'feature-coverage\s+PASS') 'a run that stopped early resumes: finished groups are reused, the rest runs (two workers)'
    $allCached = Invoke-Runner @('-Filter', 'progress-reporter,feature-coverage', '-TestJobs', '2') (& $cacheEnvironment 'resume')
    Check ($allCached.Code -eq 0 -and $allCached.Text -match 'Groups: 0 run now, 2 CACHED PASS' -and $allCached.Text -notmatch 'Running up to') 'with every group reused no worker starts'
    $sameSession = & $cacheEnvironment 'session'
    $null = Invoke-Runner @('-Filter', 'progress-reporter') $sameSession
    $again = Invoke-Runner @('-Filter', 'progress-reporter') $sameSession
    Check ($again.Code -eq 0 -and $again.Text -match 'PASS: already run in this validation run' -and $again.Text -match '0 CACHED PASS \(earlier evidence\), 1 reused from this validation run') 'a group another step of this validation run already ran is a PASS, not a CACHED PASS'
    $legacyShell = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    if (Test-Path -LiteralPath $legacyShell) {
        $legacyEnvironment = & $cacheEnvironment 'legacy'
        $null = Invoke-Runner @('-Filter', 'progress-reporter') $legacyEnvironment $legacyShell
        $legacyWarm = Invoke-Runner @('-Filter', 'progress-reporter') (& $cacheEnvironment 'legacy') $legacyShell
        Check ($legacyWarm.Code -eq 0 -and $legacyWarm.Text -match 'CACHED PASS: evidence of' -and $legacyWarm.Text -match 'Groups: 0 run now, 1 CACHED PASS') 'the cache works in Windows PowerShell 5.1'
    }
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}
Write-Output "scheduler tests: $checks checks, $failures failed"
if ($failures) { exit 1 }
exit 0
