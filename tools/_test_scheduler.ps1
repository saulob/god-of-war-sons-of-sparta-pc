# Scheduling of the groups of tools\test.ps1 when several run at once: the job policy, which queued group may start next,
# and the result record a group worker hands to the run that started it. Pure functions: processes, output and the clock
# belong to the caller. Works in Windows PowerShell 5.1 and PowerShell 7.

$script:MaxTestJobs = 4
$script:DefaultTestJobs = 3
$script:WorkerRecordPrefix = '@@sos-worker '
$script:PartialLinePrefix = '@@sos-partial '

# Precedence: -Sequential, then -TestJobs, then SOS_TEST_JOBS, then the default (3, fewer on a small CPU). Never more than
# 4 groups at once: a machine is shared with other agents.
function Get-TestJobPolicy([int]$Jobs = 0, [string]$EnvJobs = '', [bool]$Sequential = $false, [int]$Processors = [Environment]::ProcessorCount) {
    $count = [Math]::Max(1, [Math]::Min($script:DefaultTestJobs, [int][Math]::Floor($Processors / 4)))
    $from = 'default'
    $fromEnv = 0
    if ($EnvJobs -and [int]::TryParse($EnvJobs.Trim(), [ref]$fromEnv) -and $fromEnv -ge 1 -and $fromEnv -le $script:MaxTestJobs) { $count = $fromEnv; $from = 'SOS_TEST_JOBS' }
    if ($Jobs -gt 0) { $count = [Math]::Min($Jobs, $script:MaxTestJobs); $from = '-TestJobs' }
    if ($Sequential) { $count = 1; $from = '-Sequential' }
    return [pscustomobject]@{ Jobs = $count; From = $from; Parallel = ($count -gt 1) }
}

function New-QueuedGroup([string]$Name, [int]$Index, [string[]]$Resources = @(), [bool]$Alone = $false, [double]$Estimate = 30) {
    return [pscustomobject]@{ Name = $Name; Index = $Index; Resources = @($Resources); Alone = $Alone; Estimate = $Estimate }
}

# The group that may start now, or $null. Rules:
#  - a group needing a resource (wsl, gpu, net) waits while a running group holds it, and while a group queued before it in the
#    list needs the same one, so the groups of one resource keep the order of the list (gpu-production-link before its users);
#  - an Alone group (it measures real time or stresses threads) starts only when nothing runs and nothing else is queued,
#    and nothing starts while it runs;
#  - of the groups that may start, the one expected to take longest goes first (the list order breaks ties), so the long
#    ones are not left for the end.
function Select-NextGroup($Queue, $Running) {
    $queued = @($Queue)
    $active = @($Running)
    if (@($active | Where-Object { $_.Alone }).Count) { return $null }
    $held = @($active | ForEach-Object { $_.Resources } | Where-Object { $_ })
    $ordinary = @($queued | Where-Object { -not $_.Alone })
    $best = $null
    foreach ($entry in $queued) {
        if ($entry.Alone) {
            if ($ordinary.Count -or $active.Count) { continue }
        }
        $blocked = $false
        foreach ($resource in $entry.Resources) {
            if ($held -contains $resource) { $blocked = $true; break }
            foreach ($earlier in $queued) {
                if ($earlier.Index -lt $entry.Index -and $earlier.Resources -contains $resource) { $blocked = $true; break }
            }
            if ($blocked) { break }
        }
        if ($blocked) { continue }
        if ($null -eq $best -or $entry.Estimate -gt $best.Estimate -or ($entry.Estimate -eq $best.Estimate -and $entry.Index -lt $best.Index)) { $best = $entry }
    }
    return $best
}

# What a group worker prints last: one line the run that started it reads. Lines is the group's own output.
function Format-WorkerRecord($Record) {
    return $script:WorkerRecordPrefix + (ConvertTo-Json -InputObject $Record -Compress -Depth 6)
}

# The record in a worker's output lines, or $null when it ended without one (a crash, a timeout, a kill).
function Read-WorkerRecord([string[]]$Lines) {
    foreach ($line in @($Lines | Where-Object { $_ -and $_.StartsWith($script:WorkerRecordPrefix) } | Select-Object -Last 1)) {
        try { return (ConvertFrom-Json -InputObject $line.Substring($script:WorkerRecordPrefix.Length)) } catch { return $null }
    }
    return $null
}

# Why a worker's output holds no usable record; '' when it does.
function Get-WorkerRecordProblem([string[]]$Lines) {
    if (-not @($Lines | Where-Object { $_ -and $_.StartsWith($script:WorkerRecordPrefix) }).Count) { return 'no record line in the output' }
    if (-not (Read-WorkerRecord $Lines)) { return 'the last record line is not valid JSON' }
    return ''
}

# The lines of a worker's output the run shows: everything but the record and the partial lines.
function Get-WorkerDisplayLines([string[]]$Lines) {
    return @($Lines | Where-Object { $null -ne $_ -and -not $_.StartsWith($script:WorkerRecordPrefix) -and -not $_.StartsWith($script:PartialLinePrefix) })
}

# What a worker's programs printed so far: the log of a worker that ended without a record.
function Format-PartialLine([string]$Line) { return $script:PartialLinePrefix + $Line }

function Get-WorkerPartialLines([string[]]$Lines) {
    return @($Lines | Where-Object { $_ -and $_.StartsWith($script:PartialLinePrefix) } | ForEach-Object { $_.Substring($script:PartialLinePrefix.Length) })
}
