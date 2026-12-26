# Process and result helpers shared by tools\test.ps1 and the validation runs (tools\_validation.ps1): child environment,
# owned process trees, WSL processes of this run, exit codes and result markers. Works in Windows PowerShell 5.1 and 7.

function Format-ExitCode([long]$Code) {
    'exit code {0}, 0x{1:X8}' -f $Code, [uint32]($Code -band 0xFFFFFFFFL)
}

# The exit code of a run that stopped because of a filesystem safety failure (residue, refused cleanup): a consolidated run ends
# every platform on it, whatever -FailFast says.
function Get-SafetyExitCode { return 86 }

function ConvertTo-ArgumentString([string[]]$Arguments) {
    ($Arguments | ForEach-Object { if ($_ -match '[\s"]' -or $_ -eq '') { '"' + ($_ -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"' } else { $_ } }) -join ' '
}

# Set when tools\test.ps1 runs inside a validation run: every group gets its own log there and reports its result as a
# "@@sos-" line that the run collects.
$script:SuiteLogDir = ''

function Enable-ValidationMarkers([string]$Directory) {
    $script:SuiteLogDir = $Directory
    if ($Directory) { New-Item -ItemType Directory -Force -Path $Directory | Out-Null }
}

function Get-SuiteLogPath([string]$Name) {
    if (-not $script:SuiteLogDir -or -not $Name) { return '' }
    return Join-Path $script:SuiteLogDir ((($Name -replace '[^A-Za-z0-9._-]+', '_').Trim('_')) + '.log')
}

function Write-SuiteLog([string]$Name, [string[]]$Lines) {
    $path = Get-SuiteLogPath $Name
    if (-not $path) { return }
    [IO.File]::AppendAllText($path, ((@($Lines) -join "`n") + "`n"), (New-Object Text.UTF8Encoding($false)))
}

function Write-Marker([string]$Line) {
    if (-not $script:SuiteLogDir) { return }
    if ((Get-Variable Progress -Scope Script -ErrorAction SilentlyContinue) -and $script:Progress) { Clear-ProgressLine $script:Progress }
    Write-Host $Line
}

function Write-ResultMarker([string]$Kind, [string]$Platform, [string]$Status, $Seconds, [string]$Name, [string]$Detail = '') {
    Write-Marker ([string]::Format([Globalization.CultureInfo]::InvariantCulture, '@@sos-{0}|{1}|{2}|{3:0.#}|{4}|{5}|{6}',
            $Kind, $Platform, $Status, [double]$Seconds, $Name, (Get-SuiteLogPath $Name), ($Detail -replace '[\r\n]+', ' ')))
}

# Every child carries its launcher's mark, which WSL processes inherit: killing wsl.exe alone can leave them running.
function Set-ChildEnvironment($Info, [string]$File) {
    # Windows PowerShell 5.1 started with PowerShell 7's module path loses its own modules (Get-FileHash).
    if ($PSVersionTable.PSEdition -eq 'Core' -and [IO.Path]::GetFileNameWithoutExtension($File) -ieq 'powershell') {
        $Info.EnvironmentVariables.Remove('PSModulePath')
    }
    $owner = [guid]::NewGuid().ToString('N')
    $Info.EnvironmentVariables['SOS_RUN_OWNER'] = (@($env:SOS_RUN_OWNER, $owner) | Where-Object { $_ }) -join ','
    if (@("$env:WSLENV".Split(':')) -notcontains 'SOS_RUN_OWNER/u') {
        $Info.EnvironmentVariables['WSLENV'] = (@($env:WSLENV, 'SOS_RUN_OWNER/u') | Where-Object { $_ }) -join ':'
    }
    return $owner
}

function Invoke-Wsl([string[]]$Arguments, [int]$Seconds = 20) {
    $info = New-Object System.Diagnostics.ProcessStartInfo('wsl.exe')
    $info.Arguments = ConvertTo-ArgumentString $Arguments
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardInput = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.EnvironmentVariables['WSL_UTF8'] = '1'
    $process = [Diagnostics.Process]::Start($info)
    $process.StandardInput.Close()
    $output = $process.StandardOutput.ReadToEndAsync()
    $null = $process.StandardError.ReadToEndAsync()
    if (-not $process.WaitForExit($Seconds * 1000)) { $process.Kill(); return @{ Code = -1; Lines = @() } }
    return @{ Code = $process.ExitCode; Lines = @($output.Result -split '\r?\n' | Where-Object { $_.Trim() }) }
}

# Ends only the Linux processes marked with $Owner, in UbuntuBuild when it is already running. Never wsl --shutdown
# or --terminate: other agents and sessions share the distribution.
function Stop-WslOwned([string]$Owner) {
    if (-not $Owner -or -not (Get-Command wsl.exe -ErrorAction SilentlyContinue)) { return }
    $script = 'owner=$1; list() { for f in /proc/[0-9]*/environ; do p=${f%/environ}; p=${p#/proc/}; [ $p = $$ ] && continue; ' +
        'grep -qsz -e ^SOS_RUN_OWNER=.*$owner $f && echo $p; done; }; pids=$(list); [[ -z $pids ]] && exit 0; ' +
        'kill -TERM $pids 2>/dev/null; for i in 1 2 3 4 5 6 7 8 9 10; do pids=$(list); [[ -z $pids ]] && exit 0; sleep 0.2; done; ' +
        'kill -KILL $pids 2>/dev/null; exit 0'
    try {
        $running = Invoke-Wsl @('--list', '--running', '--quiet')
        if ($running.Code -ne 0) { return }
        foreach ($distro in @($running.Lines | ForEach-Object { ($_ -replace "`0", '').Trim() } | Where-Object { $_ -eq 'UbuntuBuild' })) { $null = Invoke-Wsl @('-d', $distro, '--exec', 'bash', '-c', $script, 'sos-stop', $Owner) }
    } catch { Write-Warning "Linux processes of this run could not be stopped: $($_.Exception.Message)" }
}

# Only the tree this run started: never by image name.
function Stop-NativeTree($Process) {
    try { if (-not $Process.HasExited) { & taskkill.exe /PID $Process.Id /T /F *> $null } } catch { $null = $_ }
    try { if (-not $Process.HasExited) { $Process.Kill() } } catch { $null = $_ }
    if ($Process.PSObject.Properties['SosOwner']) { Stop-WslOwned $Process.SosOwner }
}

# A PID names a process only while it lives: the start time tells a reused one apart.
function Get-ProcessIdentity([int]$Id) {
    $process = Get-Process -Id $Id -ErrorAction SilentlyContinue
    if (-not $process) { return '' }
    try { return "$Id|$($process.StartTime.ToFileTimeUtc())" } catch { return '' }
}

# The identities still running after at most $Seconds on each one's handle, for an end already asked for.
function Get-SurvivingProcesses([string[]]$Identities, [int]$Seconds = 5) {
    foreach ($identity in @($Identities | Where-Object { $_ })) {
        $process = Get-Process -Id ([int]$identity.Split('|')[0]) -ErrorAction SilentlyContinue
        if (-not $process) { continue }
        try {
            $null = $process.Handle
            $same = "$($process.Id)|$($process.StartTime.ToFileTimeUtc())" -eq $identity
        } catch { $same = $false }
        if ($same -and -not $process.WaitForExit($Seconds * 1000)) { "$identity|$($process.ProcessName)" }
    }
}

# Both streams are read while the program writes them; at the limit its whole tree is ended.
function Invoke-CapturedProcess($Info, [int]$Seconds) {
    $Info.UseShellExecute = $false
    $Info.CreateNoWindow = $true
    $Info.RedirectStandardOutput = $true
    $Info.RedirectStandardError = $true
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $process = [Diagnostics.Process]::Start($Info)
    $out = $process.StandardOutput.ReadToEndAsync()
    $err = $process.StandardError.ReadToEndAsync()
    $timedOut = -not $process.WaitForExit($Seconds * 1000)
    if ($timedOut) {
        Stop-NativeTree $process
        $null = $process.WaitForExit(10000)
    }
    # A descendant that outlived the program still holds the pipes.
    $closed = [Threading.Tasks.Task]::WaitAll([Threading.Tasks.Task[]]@($out, $err), 10000)
    $result = [pscustomobject]@{
        Pid = $process.Id; Code = $(if ($timedOut) { -1 } else { $process.ExitCode }); Seconds = [Math]::Round($clock.Elapsed.TotalSeconds, 1); TimedOut = $timedOut; Closed = $closed
        Out = $(if ($out.IsCompleted) { $out.Result } else { '' }); Err = $(if ($err.IsCompleted) { $err.Result } else { '' })
    }
    $process.Dispose()
    return $result
}
