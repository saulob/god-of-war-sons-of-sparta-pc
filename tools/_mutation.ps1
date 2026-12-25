# Helpers of the headless test scripts that prove a gate can fail: a mutated copy of production sources is compiled with
# the same test, and the test must reject it. Nothing production is ever written; copies live in the run's temp folder.

# Copies a production file to <Workspace>\<Destination> (the path the test includes it by).
function Copy-ToWorkspace([string]$Workspace, [string]$Source, [string]$Destination) {
    $target = Join-Path $Workspace $Destination
    New-Item -ItemType Directory -Force -Path (Split-Path $target -Parent) | Out-Null
    Copy-Item -LiteralPath $Source -Destination $target -Force
    return $target
}

# Replaces the first occurrence of $Old in a workspace file; a mutation that matches nothing is a broken mutation.
function Edit-WorkspaceText([string]$Path, [string]$Old, [string]$New) {
    $text = [IO.File]::ReadAllText($Path)
    $old = $Old.Replace("`r`n", "`n")
    $new = $New.Replace("`r`n", "`n")
    if ($text.Contains("`r`n")) { $text = $text.Replace("`r`n", "`n") }
    $at = $text.IndexOf($old, [StringComparison]::Ordinal)
    if ($at -lt 0) { throw "mutation text not found in ${Path}: $($old.Trim())" }
    [IO.File]::WriteAllText($Path, $text.Substring(0, $at) + $new + $text.Substring($at + $old.Length), (New-Object Text.UTF8Encoding($false)))
}

# One argument as the Windows command line carries it. A value with embedded quotes is escaped; one that already holds \" is the form
# Get-StringDefine gives Windows PowerShell 5.1 (escaped for it) and is kept. A value wrapped in quotes would reach the compiler with
# them (a define taken for a file name), so it is refused.
function ConvertTo-CompilerArgument([string]$Value) {
    if ($Value -eq '') { return '""' }
    if ($Value.Length -ge 2 -and $Value.StartsWith('"') -and $Value.EndsWith('"')) { throw "compiler argument wrapped in quotes: $Value; pass the value without the outer quotes" }
    if ($Value -notmatch '[\s"]') { return $Value }
    if ($Value.Contains('\"')) { return $(if ($Value -match '\s' -and $Value -notmatch '^"') { '"' + $Value + '"' } else { $Value }) }
    $escaped = [regex]::Replace($Value, '(\\*)"', '$1$1\"')
    $escaped = [regex]::Replace($escaped, '(\\+)$', '$1$1')
    return '"' + $escaped + '"'
}

# The compile slots of this validation run, shared by every process of it: a named semaphore, so that groups running beside each
# other and their mutation compiles never start more compilers than SOS_COMPILE_SLOTS (default 4, as the worker limit).
function Get-CompileSlots {
    $count = 0
    if (-not [int]::TryParse("$env:SOS_COMPILE_SLOTS", [ref]$count) -or $count -lt 1 -or $count -gt 4) { $count = 4 }
    if (-not $env:SOS_TEST_SESSION) { return $null }
    try {
        $created = $false
        return New-Object System.Threading.Semaphore -ArgumentList $count, $count, "Local\sos-compile-$($env:SOS_TEST_SESSION)", ([ref]$created)
    } catch { return $null }
}

# Runs compiler or linker commands (Exe, Arguments, What), at most $Workers at a time and within the compile slots of the run
# (a slot that cannot be had for $SlotWait seconds is not waited for: a killed process may have kept one); returns the failed ones
# with their output. A job fails on any error output, or with -ExitCodeOnly on its exit code alone (warnings are then printed).
function Invoke-CompilerJobs($Commands, [int]$Workers = 4, [int]$Timeout = 180, [int]$SlotWait = 60, [switch]$ExitCodeOnly) {
    $waiting = New-Object System.Collections.Queue (,@($Commands))
    $running = New-Object System.Collections.Generic.List[object]
    $failed = @()
    $slots = Get-CompileSlots
    $idle = (New-ActiveClock)
    try {
        while ($waiting.Count -or $running.Count) {
            while ($waiting.Count -and $running.Count -lt $Workers) {
                $held = $false
                if ($slots) {
                    $held = $slots.WaitOne(0)
                    if (-not $held -and -not ($running.Count -eq 0 -and $idle.Elapsed.TotalSeconds -gt $SlotWait)) { break }
                }
                $command = $waiting.Dequeue()
                $info = New-Object System.Diagnostics.ProcessStartInfo $command.Exe
                $info.Arguments = ($command.Arguments | ForEach-Object { ConvertTo-CompilerArgument "$_" }) -join ' '
                $info.UseShellExecute = $false
                $info.CreateNoWindow = $true
                $info.RedirectStandardError = $true
                $process = [System.Diagnostics.Process]::Start($info)
                $running.Add(@{ Process = $process; Error = $process.StandardError.ReadToEndAsync(); Command = $command; Clock = (New-ActiveClock); Slot = $held })
                $idle.Restart()
            }
            $done = @($running | Where-Object { $_.Process.WaitForExit(50) -or $_.Clock.Elapsed.TotalSeconds -gt $Timeout })
            foreach ($job in $done) {
                if (-not $job.Process.HasExited) { $job.Process.Kill(); $job.Process.WaitForExit() }
                $text = $job.Error.Result.Trim()
                if ($job.Process.ExitCode -ne 0 -or ($text -and -not $ExitCodeOnly)) { $failed += "$($job.Command.What): $(if ($text) { $text } else { "exit $($job.Process.ExitCode)" })" }
                elseif ($text) { Write-Host $text }
                $job.Process.Dispose()
                if ($job.Slot) { [void]$slots.Release() }
                [void]$running.Remove($job)
            }
            if (-not $done.Count -and -not $running.Count) { Start-Sleep -Milliseconds 100 }
        }
    } finally {
        foreach ($job in $running) { if (-not $job.Process.HasExited) { $job.Process.Kill() }; $job.Process.Dispose(); if ($job.Slot) { [void]$slots.Release() } }
        if ($slots) { $slots.Dispose() }
    }
    return $failed
}

# Runs a program with a time limit. A program that reaches it throws, so a hang is never taken for a mutated copy that
# the test rejected; -ReturnTimeout hands the caller TimedOut to report instead.
function Invoke-TimedProgram([string]$File, [int]$Seconds = 60, [string]$Arguments = '', [switch]$ReturnTimeout) {
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $File
    $info.Arguments = $Arguments
    $info.UseShellExecute = $false
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.CreateNoWindow = $true
    $process = [System.Diagnostics.Process]::Start($info)
    $out = $process.StandardOutput.ReadToEndAsync()
    $err = $process.StandardError.ReadToEndAsync()
    try {
        if (-not $process.WaitForExit($Seconds * 1000)) {
            try { $process.Kill() } catch { $null = $_ }
            $null = $process.WaitForExit(10000)
            if (-not $ReturnTimeout) { Stop-TimedOut $File $Seconds }
            return [pscustomobject]@{ Code = 124; Text = 'timed out'; TimedOut = $true }
        }
        $process.WaitForExit()
        return [pscustomobject]@{ Code = $process.ExitCode; Text = ($out.Result + $err.Result); TimedOut = $false }
    } finally {
        $process.Dispose()
    }
}

function Stop-TimedOut([string]$File, [int]$Seconds) {
    $message = "TIMEOUT: $File did not finish within $Seconds s"
    Write-Host $message
    throw $message
}

# Programs that mostly wait, at most $AtOnce at a time; one result (Code, Text) per program, in order. Any that reaches the
# limit throws once the others have ended.
function Invoke-TimedPrograms([string[]]$Files, [int]$Seconds = 60, [int]$AtOnce = 4) {
    $results = New-Object object[] $Files.Count
    $next = 0
    $running = New-Object System.Collections.Generic.List[object]
    try {
        while ($next -lt $Files.Count -or $running.Count) {
            while ($next -lt $Files.Count -and $running.Count -lt $AtOnce) {
                $info = New-Object System.Diagnostics.ProcessStartInfo $Files[$next]
                $info.UseShellExecute = $false
                $info.RedirectStandardOutput = $true
                $info.RedirectStandardError = $true
                $info.CreateNoWindow = $true
                $process = [System.Diagnostics.Process]::Start($info)
                $running.Add(@{ Process = $process; Index = $next; Clock = (New-ActiveClock)
                        Out = $process.StandardOutput.ReadToEndAsync(); Error = $process.StandardError.ReadToEndAsync() })
                $next++
            }
            foreach ($job in @($running | Where-Object { $_.Process.WaitForExit(50) -or $_.Clock.Elapsed.TotalSeconds -gt $Seconds })) {
                $late = -not $job.Process.HasExited
                if ($late) { $job.Process.Kill() }
                $job.Process.WaitForExit()
                $results[$job.Index] = [pscustomobject]@{ Code = $(if ($late) { 124 } else { $job.Process.ExitCode }); Text = $(if ($late) { 'timed out' } else { $job.Out.Result + $job.Error.Result }) }
                $job.Process.Dispose()
                [void]$running.Remove($job)
            }
        }
    } finally {
        foreach ($job in $running) { if (-not $job.Process.HasExited) { $job.Process.Kill() }; $job.Process.Dispose() }
    }
    for ($i = 0; $i -lt $Files.Count; $i++) { if ($results[$i].Code -eq 124 -and $results[$i].Text -eq 'timed out') { Stop-TimedOut $Files[$i] $Seconds } }
    return $results
}

# The lines of a harness's output as the test run reports them: a line that says SKIPPED in capitals (a scenario, a missing loader
# or device) becomes one [skip] line; a summary that counts "0 skipped" in lower case is an ordinary line, printed once.
function Format-HarnessReport([string[]]$Lines) {
    foreach ($line in $Lines) {
        if (-not $line) { continue }
        if ($line -cmatch '\bSKIPPED\b') { "  [skip] $($line.Trim())" } else { $line }
    }
}

# A program the system or abort() killed, or a signal a shell reports, never got to judge anything.
function Test-CrashExitCode([int]$Code) {
    return ($Code -lt 0 -or $Code -eq 3 -or ($Code -ge 132 -and $Code -le 139))
}

# True when a failure the program reported has the text the mutation should cause.
function Test-MutationReason([string]$Text, [string]$Expect) {
    return [bool]@($Text -split "`r?`n" | Where-Object { $_ -match '^\s*(\[fail\s*\]|FAIL\b|not ok\b)' -and $_.Contains($Expect) }).Count
}

# A crash is no verdict: it counts only when the program had already reported a failed check.
function Test-CrashOnly([int]$Code, [string]$Text) {
    return ((Test-CrashExitCode $Code) -and $Text -notmatch '(?m)^\s*(\[fail\]|FAIL\b)')
}

# Why a mutation does not count as detected, with the failure it should cause and what the program reported; the last failure
# comes first, where a run that waits in vain gives its verdict.
function Write-MutationFailure([string]$Name, [string]$Problem, [string]$File = '', [string]$Expect = '', [string]$Text = '') {
    Write-Host "  [fail] mutation '$Name' $Problem"
    if ($File) { Write-Host "    file: $File" }
    if ($Expect) { Write-Host "    expected: $Expect" }
    $lines = @($Text -split "`r?`n" | Where-Object { $_.Trim() })
    $seen = @($lines | Where-Object { $_ -match '^\s*(\[fail\s*\]|FAIL\b|not ok\b)' })
    if (-not $seen.Count) { $seen = @($lines | Select-Object -Last 3) }
    if (-not $seen.Count) { return }
    Write-Host "    observed: $($seen[-1].Trim())"
    $seen | Select-Object -First ([Math]::Min(6, $seen.Count - 1)) | ForEach-Object { Write-Host "    also observed: $($_.Trim())" }
}

# One mutation: build the test against the mutated workspace, run it, and require it to fail, with -Expect in one of the failures
# it reports. Returns $true when the mutation was detected. A mutated build that does not compile, a run that hangs and a crash
# are not detections.
function Test-MutationDetected([string]$Name, [scriptblock]$Build, [string]$Exe, [int]$Seconds = 60, [string]$File = '', [string]$Expect = '') {
    if (Test-Path -LiteralPath $Exe) { Remove-Item -LiteralPath $Exe -Force }
    & $Build
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $Exe)) {
        Write-MutationFailure $Name 'did not compile' $File $Expect
        return $false
    }
    $run = Invoke-TimedProgram $Exe $Seconds -ReturnTimeout
    if ($run.TimedOut) {
        Write-MutationFailure $Name "timed out after $Seconds s" $File $Expect
        return $false
    }
    if ($run.Code -eq 0) {
        Write-MutationFailure $Name 'was not detected' $File $Expect
        return $false
    }
    if (Test-CrashOnly $run.Code $run.Text) {
        Write-MutationFailure $Name "crashed (exit $($run.Code))" $File $Expect $run.Text
        return $false
    }
    if ($Expect -and -not (Test-MutationReason $run.Text $Expect)) {
        Write-MutationFailure $Name "failed for another reason (exit $($run.Code))" $File $Expect $run.Text
        return $false
    }
    Write-Host "  mutation detected: $Name"
    return $true
}

# The file names (no folders) a compiler listed in a dependency file (clang -MD -MF). Empty when the file is missing or
# unreadable, which callers treat as "depends on everything".
function Get-DependencyNames([string]$DepFile) {
    $names = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)
    if (-not (Test-Path -LiteralPath $DepFile -PathType Leaf)) { return ,$names }
    $text = ([IO.File]::ReadAllText($DepFile)) -replace '\\\r?\n', ' '
    foreach ($token in ($text -split '(?<!\\)\s+')) {
        if (-not $token -or $token.EndsWith(':')) { continue }
        [void]$names.Add([IO.Path]::GetFileName(($token -replace '\\ ', ' ').Replace('\', '/')))
    }
    return ,$names
}

# True unless the object compiled into $Object provably does not read $FileName: its dependency file must exist and not list
# it. A mutated file that is none of an object's inputs leaves that object exactly as the baseline built it.
function Test-ObjectDependsOn([string]$Object, [string]$FileName) {
    $dependencies = Get-DependencyNames "$Object.d"
    if (-not (Test-Path -LiteralPath $Object -PathType Leaf) -or $dependencies.Count -eq 0) { return $true }
    return $dependencies.Contains($FileName)
}

. (Join-Path $PSScriptRoot '_clang_build.ps1')
