# Shared helpers, dot-sourced by the other tools. Works in Windows PowerShell 5.1 and PowerShell 7.
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$script:RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$script:ProjectSlug = 'sons_of_sparta'
$script:BuildLog = $null

# 8.3 short names (TMP is often E:\CLAUDE~1) are not matched by .NET directory enumeration.
function Get-SosLongPath([string]$Path) {
    if ($PSVersionTable.PSVersion.Major -ge 6 -and -not $IsWindows) { return $Path }
    if (-not ('SosLongPath' -as [type])) {
        Add-Type -TypeDefinition @'
using System.Runtime.InteropServices;
using System.Text;
public static class SosLongPath {
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern uint GetLongPathNameW(string shortPath, StringBuilder longPath, uint size);
    public static string Expand(string path) {
        var buffer = new StringBuilder(32768);
        uint length = GetLongPathNameW(path, buffer, (uint)buffer.Capacity);
        return length == 0 || length >= buffer.Capacity ? null : buffer.ToString();
    }
}
'@
    }
    $long = [SosLongPath]::Expand($Path)
    if (-not $long) { throw "cannot resolve the long form of $Path" }
    return $long
}

# The canonical directory of an existing absolute path: every segment resolved from the drive root (long names, real
# case), refusing ".", "..", .git, .claude, wildcards and reparse points anywhere on the way.
function Get-SosCanonicalDirectory([string]$Path) {
    if ([string]::IsNullOrWhiteSpace($Path) -or -not [IO.Path]::IsPathRooted($Path) -or
        $Path -match '(^|[\\/])(\.{1,2}|\.git|\.claude)([\\/]|$)') {
        throw "unsafe test directory path: '$Path'"
    }
    $absolute = [IO.Path]::GetFullPath($Path)
    if ($absolute.Contains('~')) { $absolute = Get-SosLongPath $absolute }
    $anchor = [IO.Path]::GetPathRoot($absolute)
    $item = Get-Item -Force -LiteralPath $anchor -ErrorAction Stop
    if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "reparse point in test directory path: $anchor" }
    foreach ($part in ($absolute.Substring($anchor.Length).TrimEnd('\', '/') -split '[\\/]')) {
        if (-not $part) { continue }
        if ($part -match '[*?]|[. ]$') { throw "unsafe test directory path segment: $part" }
        $children = @($item.GetDirectories($part))
        if ($children.Count -ne 1) { throw "cannot resolve test directory: $Path" }
        $item = $children[0]
        if ($item.Name -in '.git', '.claude' -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "unsafe test directory entry: $($item.FullName)"
        }
    }
    return $item
}

function Test-SosRepositoryOverlap([string]$Path) {
    $repo = $script:RepoRoot.TrimEnd('\') + '\'
    $dir = $Path.TrimEnd('\') + '\'
    return $dir.StartsWith($repo, [StringComparison]::OrdinalIgnoreCase) -or $repo.StartsWith($dir, [StringComparison]::OrdinalIgnoreCase)
}

# A time limit counts only while the computer is awake: unlike Stopwatch, a suspension is not part of Elapsed.
function New-ActiveClock {
    if (-not ('SosActiveClock' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.Diagnostics;
using System.Runtime.InteropServices;
public sealed class SosActiveClock {
    [DllImport("kernel32.dll")] static extern bool QueryUnbiasedInterruptTime(out ulong ticks);
    readonly Stopwatch wall = Stopwatch.StartNew();
    ulong start = Ticks();
    static ulong Ticks() { ulong ticks; QueryUnbiasedInterruptTime(out ticks); return ticks; }
    public TimeSpan Elapsed { get { return TimeSpan.FromTicks((long)(Ticks() - start)); } }
    public TimeSpan Suspended { get { TimeSpan asleep = wall.Elapsed - Elapsed; return asleep.TotalSeconds > 5 ? asleep : TimeSpan.Zero; } }
    public void Restart() { wall.Restart(); start = Ticks(); }
}
'@
    }
    return New-Object SosActiveClock
}

# A group's folder adds 48 characters to this, and the deepest test fixtures stop fitting in 260 past 92.
$script:SosMaxTempRootLength = 40

function Test-SosTempRootSuits([string]$Path) {
    return $Path.Length -le $script:SosMaxTempRootLength -and $Path -match '^[A-Za-z]:\\[A-Za-z0-9_.\\-]+$'
}

# The temp folder a test run moves to when the inherited one is too long or has spaces or non-ASCII characters; $null keeps
# the inherited one, also inside a test directory. It is only ever a parent: cleanup removes what a run created in it.
function Select-SosTestTempRoot([string]$Inherited = [IO.Path]::GetTempPath(), [string[]]$Candidates = @()) {
    $current = try { (Get-SosCanonicalDirectory $Inherited).FullName.TrimEnd('\') } catch { $Inherited.TrimEnd('\') }
    if ($current -match '\\sos_[a-z0-9_]+_test_[0-9a-f]{32}(\\|$)' -or (Test-SosTempRootSuits $current)) { return $null }
    if (-not $Candidates.Count) {
        $Candidates = @(if ($env:LOCALAPPDATA) { Join-Path $env:LOCALAPPDATA 'Temp' }) + "$env:SystemDrive\sos-tmp"
    }
    foreach ($candidate in $Candidates) {
        if (-not (Test-SosTempRootSuits $candidate) -or (Test-SosRepositoryOverlap $candidate)) { continue }
        try {
            $null = New-Item -ItemType Directory -Force -Path $candidate -ErrorAction Stop
            $resolved = (Get-SosCanonicalDirectory $candidate).FullName.TrimEnd('\')
        } catch { continue }
        if (Test-SosTempRootSuits $resolved) { return $resolved }
    }
    Write-Warning "no short temp folder could be used; the tests stay in $current"
    return $null
}

function Get-SosTestTempBase {
    $base = (Get-SosCanonicalDirectory ([IO.Path]::GetTempPath())).FullName.TrimEnd('\')
    if ((Test-SosRepositoryOverlap $base) -or $null -eq [IO.Path]::GetDirectoryName($base)) {
        throw "unsafe test temp directory: $base"
    }
    return $base
}

# Each directory remembers the canonical base it was created in. Cleanup checks against that captured base, never
# against TMP/TEMP at cleanup time, which a test may have redirected or restored in between.
# The registry is created once per script: loading this file again (the host runner does) must not forget directories already owned.
if (-not (Get-Variable -Name SosTestDirectories -Scope Script -ErrorAction SilentlyContinue)) {
    $script:SosTestDirectories = [Collections.Generic.Dictionary[string, string]]::new([StringComparer]::OrdinalIgnoreCase)
}

# Folders that a shared helper creates inside an owned test directory (the object folder of Invoke-ClangBuild), by exact canonical
# path: cleanup accepts these and no other subfolder.
# Directories this run created and removed: removing one again is no error, removing a path never owned is.
if (-not (Get-Variable -Name SosRemovedDirectories -Scope Script -ErrorAction SilentlyContinue)) {
    $script:SosRemovedDirectories = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
}

if (-not (Get-Variable -Name SosTestArtifactDirectories -Scope Script -ErrorAction SilentlyContinue)) {
    $script:SosTestArtifactDirectories = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
}

# Registers an existing folder named units_<name> below an owned test directory; returns whether it was registered.
function Register-SosTestArtifactDirectory([string]$Path) {
    try { $dir = Get-SosCanonicalDirectory $Path } catch { return $false }
    if ($dir.Name -notmatch '^units_[A-Za-z0-9_.-]+$') { return $false }
    foreach ($owner in $script:SosTestDirectories.Keys) {
        if ($dir.FullName.StartsWith($owner + '\', [StringComparison]::OrdinalIgnoreCase)) { [void]$script:SosTestArtifactDirectories.Add($dir.FullName); return $true }
    }
    return $false
}

# -Short is for a folder inside another test directory, where a long name would leave the fixtures no room.
function New-SosTestDirectory([string]$Name, [switch]$Short) {
    if ($Name -notmatch '^[a-z0-9_]+$') { throw 'invalid test directory name' }
    $base = Get-SosTestTempBase
    $id = [guid]::NewGuid().ToString('N')
    $path = Join-Path $base $(if ($Short) { 'sos_r' + $id.Substring(0, 8) } else { "sos_${Name}_test_$id" })
    $created = New-Item -ItemType Directory -Path $path -ErrorAction Stop
    $canonical = (Get-SosCanonicalDirectory $created.FullName).FullName
    $script:SosTestDirectories[$canonical] = $base
    return $canonical
}

# The programs that have a file open; none for a folder or when the system does not say.
function Get-SosFileUsers([string]$Path) {
    if (-not [IO.File]::Exists($Path)) { return @() }
    try {
        . (Join-Path $PSScriptRoot '_process.ps1')
        Import-ProcessTypes
        return @([SosFileUsers]::Find($Path))
    } catch { return @() }
}

# A file the system still holds for a moment (a process that just ended, a scanner) is retried a few times; anything else, and a
# lock that does not end, stops the run with the path and the error, and what is left stays where it is.
$script:SosRemoveAttempts = 20
$script:SosRemoveDelayMilliseconds = 150
function Invoke-SosTransientRetry([string]$Path, [scriptblock]$Action) {
    for ($attempt = 1; ; ++$attempt) {
        try { & $Action; return } catch {
            $failure = $_.Exception
            while ($failure.InnerException -and $failure -isnot [IO.IOException] -and $failure -isnot [UnauthorizedAccessException]) { $failure = $failure.InnerException }
            $readOnly = (Test-Path -LiteralPath $Path -PathType Leaf) -and ([IO.File]::GetAttributes($Path) -band [IO.FileAttributes]::ReadOnly)
            $transient = ($failure -is [IO.IOException] -or $failure -is [UnauthorizedAccessException]) -and -not $readOnly
            if (-not $transient -or $attempt -ge $script:SosRemoveAttempts) {
                $users = @(Get-SosFileUsers $Path)
                $reason = "could not remove '$Path' after $attempt attempt(s): $($failure.Message)$(if ($users.Count) { " Open in: $($users -join ', ')" }). It was left in place."
                Write-Host ('CLEANUP|FAILED|{0}|{1}{2}' -f $Path, ($failure.Message -replace '[\r\n|]+', ' '), $(if ($users.Count) { " Open in: $($users -join ', ')" }))
                throw $reason
            }
            Start-Sleep -Milliseconds $script:SosRemoveDelayMilliseconds
        }
    }
}

# A .git entry is accepted only as an empty folder (a stand-in for the check of a checkout): a real repository's never is.
function Test-SosEmptyGitStandIn($Entry) {
    return ($Entry.PSIsContainer -and -not ($Entry.Attributes -band [IO.FileAttributes]::ReparsePoint) -and @(Get-ChildItem -LiteralPath $Entry.FullName -Force).Count -eq 0)
}

# True when $Path is a directory this run owned (registered, or created and removed by it) that its resolvable parent no longer lists.
# An unreadable or invalid parent throws; it is never taken for an absent directory.
function Test-SosOwnedDirectoryGone([string]$Path, $Registry) {
    if (-not [IO.Path]::IsPathRooted($Path)) { return $false }
    $full = [IO.Path]::GetFullPath($Path).TrimEnd('\')
    $base = $null
    $registered = $Registry.TryGetValue($full, [ref]$base)
    if (-not $registered -and -not $script:SosRemovedDirectories.Contains($full)) { return $false }
    $parent = Get-SosCanonicalDirectory ([IO.Path]::GetDirectoryName($full))
    if ($registered -and $parent.FullName.TrimEnd('\') -ne $base) { throw "refusing to forget a directory outside its base: $Path" }
    $leaf = [IO.Path]::GetFileName($full)
    if ($leaf -notmatch '^sos_[a-z0-9_]+_test_[0-9a-f]{32}$' -or @($parent.GetFileSystemInfos($leaf)).Count -ne 0) { return $false }
    [void]$Registry.Remove($full)
    [void]$script:SosRemovedDirectories.Add($full)
    return $true
}

function Remove-SosTestDirectory([string]$Path, [switch]$AllowSubdirectories, [switch]$ClearReadOnly) {
    if (Test-SosOwnedDirectoryGone $Path $script:SosTestDirectories) { return }
    $dir = Get-SosCanonicalDirectory $Path
    $base = $null
    if (-not $script:SosTestDirectories.TryGetValue($dir.FullName, [ref]$base)) {
        throw "refusing to remove a directory this run did not create: $Path"
    }
    if ($dir -isnot [IO.DirectoryInfo] -or ($dir.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
        $null -eq $dir.Parent -or $dir.Parent.FullName.TrimEnd('\') -ne $base -or
        $dir.Name -notmatch '^sos_([a-z0-9_]+_test_[0-9a-f]{32}|r[0-9a-f]{8})$' -or (Test-SosRepositoryOverlap $dir.FullName)) {
        throw "refusing to remove test directory: $Path"
    }
    $dirs = [Collections.Generic.List[string]]::new()
    $files = [Collections.Generic.List[string]]::new()
    $dirs.Add($dir.FullName)
    for ($i = 0; $i -lt $dirs.Count; ++$i) {
        $objectFolder = $script:SosTestArtifactDirectories.Contains($dirs[$i])
        foreach ($entry in Get-ChildItem -LiteralPath $dirs[$i] -Force) {
            if (($entry.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
                $entry.Name -ieq '.claude' -or ($entry.Name -ieq '.git' -and -not (Test-SosEmptyGitStandIn $entry)) -or
                ($entry.PSIsContainer -and -not $AllowSubdirectories -and -not $script:SosTestArtifactDirectories.Contains($entry.FullName)) -or
                ($objectFolder -and -not $AllowSubdirectories -and ($entry.PSIsContainer -or $entry.Name -notmatch '^[0-9]+_.+\.o(\.d)?$'))) {
                throw "unexpected contents in test directory: $($entry.FullName)"
            }
            if ($entry.PSIsContainer) { $dirs.Add($entry.FullName) } else { $files.Add($entry.FullName) }
        }
    }
    # Git writes its objects read-only; only files found under the validated directory above are touched.
    foreach ($file in $files) {
        if ($ClearReadOnly) {
            $info = [IO.FileInfo]::new($file)
            if ($info.Attributes -band [IO.FileAttributes]::ReadOnly) { $info.Attributes = $info.Attributes -band -bnot [IO.FileAttributes]::ReadOnly }
        }
        Invoke-SosTransientRetry $file { [IO.File]::Delete($file) }
    }
    for ($i = $dirs.Count - 1; $i -ge 0; --$i) { $directory = $dirs[$i]; Invoke-SosTransientRetry $directory { [IO.Directory]::Delete($directory) } }
    [void]$script:SosTestDirectories.Remove($dir.FullName)
    [void]$script:SosRemovedDirectories.Add($dir.FullName)
    foreach ($registered in @($script:SosTestArtifactDirectories)) {
        if ($registered.StartsWith($dir.FullName + '\', [StringComparison]::OrdinalIgnoreCase)) { [void]$script:SosTestArtifactDirectories.Remove($registered) }
    }
}

# A fixture folder that has to sit in the repository's build folder (it hard-links game files of the same volume). Created new for each
# run and removed only by the run that created it, by exact canonical path; nothing is followed and nothing else is touched.
if (-not (Get-Variable -Name SosBuildFixtures -Scope Script -ErrorAction SilentlyContinue)) {
    $script:SosBuildFixtures = [Collections.Generic.Dictionary[string, string]]::new([StringComparer]::OrdinalIgnoreCase)
}

function New-SosBuildFixture([string]$Name, [string]$Build = (Join-Path $script:RepoRoot 'build')) {
    if ($Name -notmatch '^[a-z0-9_]+$') { throw 'invalid fixture name' }
    $build = (Get-SosCanonicalDirectory $Build).FullName.TrimEnd('\')
    $path = Join-Path $build ("sos_${Name}_test_" + [guid]::NewGuid().ToString('N'))
    $created = New-Item -ItemType Directory -Path $path -ErrorAction Stop
    $canonical = (Get-SosCanonicalDirectory $created.FullName).FullName
    $script:SosBuildFixtures[$canonical] = $build
    return $canonical
}

function Remove-SosBuildFixture([string]$Path) {
    if (Test-SosOwnedDirectoryGone $Path $script:SosBuildFixtures) { return }
    $dir = Get-SosCanonicalDirectory $Path
    $build = $null
    if (-not $script:SosBuildFixtures.TryGetValue($dir.FullName, [ref]$build)) { throw "refusing to remove a fixture this run did not create: $Path" }
    if (($dir.Attributes -band [IO.FileAttributes]::ReparsePoint) -or $null -eq $dir.Parent -or $dir.Parent.FullName.TrimEnd('\') -ne $build -or
        $dir.Name -notmatch '^sos_[a-z0-9_]+_test_[0-9a-f]{32}$') {
        throw "refusing to remove the fixture folder: $Path"
    }
    $dirs = [Collections.Generic.List[string]]::new()
    $files = [Collections.Generic.List[string]]::new()
    $dirs.Add($dir.FullName)
    for ($i = 0; $i -lt $dirs.Count; ++$i) {
        foreach ($entry in Get-ChildItem -LiteralPath $dirs[$i] -Force) {
            if (($entry.Attributes -band [IO.FileAttributes]::ReparsePoint) -or $entry.Name -in @('.git', '.claude')) { throw "unexpected contents in fixture folder: $($entry.FullName)" }
            if ($entry.PSIsContainer) { $dirs.Add($entry.FullName) } else { $files.Add($entry.FullName) }
        }
    }
    foreach ($file in $files) {
        $info = [IO.FileInfo]::new($file)
        if ($info.Attributes -band [IO.FileAttributes]::ReadOnly) { $info.Attributes = $info.Attributes -band -bnot [IO.FileAttributes]::ReadOnly }
        Invoke-SosTransientRetry $file { [IO.File]::Delete($file) }
    }
    for ($i = $dirs.Count - 1; $i -ge 0; --$i) { $directory = $dirs[$i]; Invoke-SosTransientRetry $directory { [IO.Directory]::Delete($directory) } }
    [void]$script:SosBuildFixtures.Remove($dir.FullName)
    [void]$script:SosRemovedDirectories.Add($dir.FullName)
}

# Takes over an empty directory that the process which started this one created for it (a group worker's temp folder): same name rule,
# same base, nothing in it. It is owned by this run from here on.
function Use-SosTestDirectory([string]$Path) {
    $dir = Get-SosCanonicalDirectory $Path
    $base = Get-SosTestTempBase
    if ($null -eq $dir.Parent -or $dir.Parent.FullName.TrimEnd('\') -ne $base -or $dir.Name -notmatch '^sos_[a-z0-9_]+_test_[0-9a-f]{32}$' -or
        (Test-SosRepositoryOverlap $dir.FullName) -or @(Get-ChildItem -LiteralPath $dir.FullName -Force).Count) {
        throw "refusing to take over a directory that is not an empty test directory of this base: $Path"
    }
    $script:SosTestDirectories[$dir.FullName] = $base
    return $dir.FullName
}

# The owned directory of the isolated temp that is running, for a cancel that has to empty it before the body returns.
$script:SosIsolatedTempCurrent = $null

# Runs $Body with TMP and TEMP pointing at a fresh owned directory (or $Existing, handed over empty). Both paths are captured before the
# redirection, the variables are restored before cleanup, and anything a test left behind stops the run instead of being deleted.
# $Abandoned says a program of the body was killed before its own cleanup: what it left is removed by the same checked removal,
# which still refuses links, .git, .claude and directories this run does not own.
function Invoke-SosIsolatedTemp([string]$Name, [scriptblock]$Body, [string]$Existing = '', [scriptblock]$Abandoned = $null) {
    $owned = if ($Existing) { Use-SosTestDirectory $Existing } else { New-SosTestDirectory $Name }
    $savedTmp = [Environment]::GetEnvironmentVariable('TMP', 'Process')
    $savedTemp = [Environment]::GetEnvironmentVariable('TEMP', 'Process')
    $script:SosIsolatedTempCurrent = $owned
    try {
        [Environment]::SetEnvironmentVariable('TMP', $owned, 'Process')
        [Environment]::SetEnvironmentVariable('TEMP', $owned, 'Process')
        & $Body $owned
    } finally {
        [Environment]::SetEnvironmentVariable('TMP', $savedTmp, 'Process')
        [Environment]::SetEnvironmentVariable('TEMP', $savedTemp, 'Process')
        $script:SosIsolatedTempCurrent = $null
        if ($Abandoned -and (& $Abandoned)) { Remove-SosTestDirectory $owned -AllowSubdirectories -ClearReadOnly }
        else {
            $residue = @(if (Test-Path -LiteralPath $owned) { Get-ChildItem -LiteralPath $owned -Force | ForEach-Object FullName })
            if ($residue.Count) { throw "test residue left in ${owned}: $($residue -join ', ')" }
            Remove-SosTestDirectory $owned
        }
    }
}

# Runs $Body with TMP and TEMP pointing at a new folder inside the owned test directory $Owner, so whatever a test program
# leaves in its temp folder (a crash, an uncaught exception) is removed with the owner. Both variables are restored first.
function Invoke-SosScratchTemp([string]$Owner, [scriptblock]$Body) {
    $owner = (Get-SosCanonicalDirectory $Owner).FullName
    if (-not $script:SosTestDirectories.ContainsKey($owner)) { throw "not a test directory of this run: $Owner" }
    $scratch = Join-Path $owner ('scratch_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
    New-Item -ItemType Directory -Path $scratch | Out-Null
    $savedTmp = [Environment]::GetEnvironmentVariable('TMP', 'Process')
    $savedTemp = [Environment]::GetEnvironmentVariable('TEMP', 'Process')
    try {
        [Environment]::SetEnvironmentVariable('TMP', $scratch, 'Process')
        [Environment]::SetEnvironmentVariable('TEMP', $scratch, 'Process')
        & $Body $scratch
    } finally {
        [Environment]::SetEnvironmentVariable('TMP', $savedTmp, 'Process')
        [Environment]::SetEnvironmentVariable('TEMP', $savedTemp, 'Process')
    }
}

function Write-Step([string]$Text) { Write-Host "==> $Text" -ForegroundColor Cyan; Write-BuildLogLine "==> $Text" }
function Write-Ok([string]$Text)   { Write-Host "  [ok]   $Text" -ForegroundColor Green; Write-BuildLogLine "  [ok]   $Text" }
function Write-Warn([string]$Text) { Write-Host "  [warn] $Text" -ForegroundColor Yellow; Write-BuildLogLine "  [warn] $Text" }
function Write-Bad([string]$Text)  { Write-Host "  [miss] $Text" -ForegroundColor Red; Write-BuildLogLine "  [miss] $Text" }

function Stop-Tool([string]$Text) {
    Write-Host "error: $Text" -ForegroundColor Red
    Write-BuildLogLine "error: $Text"
    Close-BuildLog 1
    exit 1
}

# Where a build logs. A build alone writes build\logs\build\build_NNN.log; a build that runs writes the session log,
# build\logs\sons_of_sparta_NNN.log, which the loader then continues, so one invocation has one log.
function Get-BuildLogPlan([switch]$Run) {
    if ($Run) { return @{ Directory = (Join-Path $script:RepoRoot 'build\logs'); Name = $script:ProjectSlug; Session = $true } }
    return @{ Directory = (Join-Path $script:RepoRoot 'build\logs\build'); Name = 'build'; Session = $false }
}

# The loader continues the session log given with --log; arguments that already choose the log are kept as they are.
function Get-SessionLoaderArgs([string]$SessionLog, [string[]]$Arguments = @()) {
    if ($Arguments -contains '--log' -or $Arguments -contains '--logs') { return $Arguments }
    return @('--log', $SessionLog) + $Arguments
}

# After the run: the runtime deletes its log after a clean exit when detailed logging is off, so the build section and
# the exit code are written back before the session ends.
function Complete-SessionLog([string]$Path, [string]$BuildSection, [int]$ExitCode) {
    if (-not (Test-Path -LiteralPath $Path)) {
        [IO.File]::WriteAllText($Path, $BuildSection, (New-Object Text.UTF8Encoding($false)))
    }
    Add-Content -LiteralPath $Path -Value "[run] sons_of_sparta.exe exit code $ExitCode"
}

# Reserves <name>_NNN.log with an exclusive create, so concurrent builds never share a number and an existing log is
# never reopened. A session log is numbered from the greater of the folder and build\.sons_of_sparta_log_sequence, so
# deleting build\logs never reuses a number; -Session starts the log with a [build] line.
function Start-BuildLog([string]$Mode, [string]$Configuration,
                        [string]$Directory = (Join-Path $script:RepoRoot 'build\logs\build'),
                        [string]$Name = 'build', [switch]$Session) {
    New-Item -ItemType Directory -Force -Path $Directory | Out-Null
    $pattern = '^' + [regex]::Escape($Name) + '_(\d+)\.log$'
    $sequenceFile = Join-Path $script:RepoRoot 'build\.sons_of_sparta_log_sequence'
    $stream = $null
    $number = 0
    for ($attempt = 0; $attempt -lt 1000 -and -not $stream; $attempt++) {
        $last = 0
        foreach ($file in [IO.Directory]::GetFiles($Directory)) {
            if ([IO.Path]::GetFileName($file) -match $pattern) {
                $found = [int64]$Matches[1]
                if ($found -gt $last) { $last = $found }
            }
        }
        if ($Session -and (Test-Path -LiteralPath $sequenceFile)) {
            $stored = [int64]0
            if ([int64]::TryParse((Get-Content -LiteralPath $sequenceFile -Raw).Trim(), [ref]$stored) -and $stored -gt $last) { $last = $stored }
        }
        $number = $last + 1
        $path = Join-Path $Directory ('{0}_{1:D3}.log' -f $Name, $number)
        try { $stream = New-Object IO.FileStream($path, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::Read) }
        catch [IO.IOException] { $stream = $null }
    }
    if (-not $stream) { throw "Could not reserve a build log in $Directory" }
    if ($Session) {
        New-Item -ItemType Directory -Force -Path (Split-Path $sequenceFile -Parent) | Out-Null
        [IO.File]::WriteAllText($sequenceFile, "$number", (New-Object Text.UTF8Encoding($false)))
    }
    $writer = New-Object IO.StreamWriter($stream, (New-Object Text.UTF8Encoding($false)))
    $writer.AutoFlush = $true
    $script:BuildLog = @{ Path = $path; Writer = $writer; Started = Get-Date; Warnings = 0; Errors = 0 }
    if ($Session) { $writer.WriteLine('[build]') }
    $writer.WriteLine("Project: $(if ($Session) { $script:ProjectSlug } else { 'build' })")
    $writer.WriteLine("Started: $($script:BuildLog.Started.ToString('yyyy-MM-dd HH:mm:ss zzz'))")
    $writer.WriteLine("Configuration: $Configuration")
    $writer.WriteLine("Mode: $Mode")
    $writer.WriteLine('')
    Write-Host "$(if ($Session) { 'Session log' } else { 'Build log' }): $path"
    return $path
}

function Write-BuildLogLine([string]$Line) {
    if (-not $script:BuildLog) { return }
    if ($Line -match '(?i)\bwarning\b:') { $script:BuildLog.Warnings++ }
    if ($Line -match '(?i)(\berror\b:|^FAILED:)') { $script:BuildLog.Errors++ }
    $script:BuildLog.Writer.WriteLine($Line)
}

# Idempotent; the exit code is recorded as given and never changed.
function Close-BuildLog([int]$ExitCode) {
    $log = $script:BuildLog
    if (-not $log) { return }
    $script:BuildLog = $null
    $finished = Get-Date
    $log.Writer.WriteLine('')
    $log.Writer.WriteLine("Warnings: $($log.Warnings)")
    $log.Writer.WriteLine("Errors: $($log.Errors)")
    $log.Writer.WriteLine("Result: $(if ($ExitCode -eq 0) { 'SUCCESS' } else { 'FAILED' })")
    $log.Writer.WriteLine("Exit code: $ExitCode")
    $log.Writer.WriteLine("Finished: $($finished.ToString('yyyy-MM-dd HH:mm:ss zzz')) ($([int]($finished - $log.Started).TotalSeconds) s)")
    $log.Writer.Dispose()
}

# Console and build log, line by line.
filter Out-BuildLog {
    $line = "$_"
    Write-Host $line
    Write-BuildLogLine $line
}

# Serialize Ninja builds that share build\cmake\clang64 (tools\build.ps1 and test helpers).
function Enter-BuildLock([string]$BuildDir) {
    $key = [BitConverter]::ToString([Security.Cryptography.SHA1]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($BuildDir.ToLowerInvariant()))).Replace('-', '')
    $mutex = New-Object System.Threading.Mutex($false, "Global\sos_build_$key")
    try { $acquired = $mutex.WaitOne(0) } catch [System.Threading.AbandonedMutexException] { $acquired = $true }
    if (-not $acquired) {
        Write-Host '  Another build of this directory is running; waiting for it to finish...'
        try { $acquired = $mutex.WaitOne([TimeSpan]::FromMinutes(30)) } catch [System.Threading.AbandonedMutexException] { $acquired = $true }
    }
    if (-not $acquired) { Stop-Tool 'Another build of this directory did not finish within 30 minutes.' }
    return $mutex
}

function Exit-BuildLock($Mutex) {
    if ($Mutex) { $Mutex.ReleaseMutex(); $Mutex.Dispose() }
}

# A pinned dependency is current only when the checkout is present and its stamp records the expected commit and patch
# fingerprint. The directory alone is never enough: a changed pin or patch must fetch it again.
function Test-PinnedDependency([string]$Directory, [string]$Stamp, [string]$Expected) {
    if (-not (Test-Path -LiteralPath $Directory)) { return $false }
    if (-not (Test-Path -LiteralPath (Join-Path $Directory '.git'))) { return $false }
    if (@(Get-ChildItem -LiteralPath $Directory -Force -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -notin '.git', '.sos_commit' }).Count -eq 0) { return $false }
    return (Test-Path -LiteralPath $Stamp) -and
        (((Get-Content -LiteralPath $Stamp -Raw).Trim() -replace "`r`n", "`n") -eq $Expected)
}

# An unpatched checkout is current when it is clean at the pinned commit. This also accepts a checkout fetched before
# the stamp existed without re-fetching it, which would rebuild all of its consumers for no source change.
function Test-PinnedCheckout([string]$Directory, [string]$Commit) {
    if (-not (Test-Path -LiteralPath (Join-Path $Directory '.git'))) { return $false }
    if (Test-Path -LiteralPath (Join-Path $Directory '.gitmodules')) { return $false }
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $head = (& git -C $Directory rev-parse HEAD 2>$null | Out-String).Trim()
        if ($LASTEXITCODE -ne 0 -or $head -ne $Commit) { return $false }
        $status = (& git -C $Directory status --porcelain --untracked-files=no 2>$null | Out-String).Trim()
        return ($LASTEXITCODE -eq 0 -and -not $status)
    }
    finally { $ErrorActionPreference = $previous }
}

# ANDROID_HOME, ANDROID_SDK_ROOT, then the Android Studio default; $null when none holds an SDK.
# UbuntuBuild when it is registered, or $null: the Linux side builds nowhere else.
function Find-LinuxDistro {
    if (-not (Get-Command wsl.exe -ErrorAction SilentlyContinue)) { return $null }
    $registered = @(& wsl.exe -l -q 2>$null | ForEach-Object { ($_ -replace "`0", '').Trim() } | Where-Object { $_ })
    if ($registered -contains 'UbuntuBuild') { return 'UbuntuBuild' }
    return $null
}

# Prefixes of the `sh -c` scripts that compile on Linux: $CC and $CXX come from tools\_linux_toolchain.sh, never from
# the caller's environment. No double quotes: Windows PowerShell 5.1 breaks them in a native argument.
$script:WslToolchainSource = "unset CC CXX; toolchain=`$(wslpath -a '$((Join-Path $PSScriptRoot '_linux_toolchain.sh').Replace('\', '/'))'); IFS=; . `$toolchain || exit 96; unset IFS; "
$script:WslCompilers = $script:WslToolchainSource + 'sos_select_linux_toolchain || exit 96; '

# Whether UbuntuBuild is here with the given pkg-config packages; throws when its compiler cannot be selected.
function Test-WslCompiler([string[]]$Packages = @()) {
    if (-not (Find-LinuxDistro)) { return $false }
    $probe = $script:WslCompilers + 'echo selected'
    if ($Packages.Count) { $probe += "; pkg-config --exists $($Packages -join ' ') && echo ready" } else { $probe += '; echo ready' }
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { $lines = @(& wsl.exe -d UbuntuBuild -e sh -c $probe 2>&1 | ForEach-Object { "$_" }) } finally { $ErrorActionPreference = $previous }
    # A distribution without the compiler is a broken host, never a reason to skip the Linux checks.
    if ($lines -notcontains 'selected') { throw "the Linux compiler of UbuntuBuild cannot be used: $($lines -join ' ')" }
    return $lines -contains 'ready'
}

# Tells tools\test.ps1 that a whole group did not run: it is reported as SKIPPED, never as PASS.
function Write-GroupSkipped([string]$Reason) { Write-Host "  SKIPPED|$Reason" }

function Get-AndroidSdk {
    $markers = @('cmdline-tools', 'platform-tools', 'platforms', 'ndk', 'build-tools')
    $defaults = @()
    if ($env:LOCALAPPDATA) { $defaults += Join-Path $env:LOCALAPPDATA 'Android\Sdk' }
    if ($env:HOME) { $defaults += Join-Path (Join-Path $env:HOME 'Android') 'Sdk' }
    foreach ($candidate in @($env:ANDROID_HOME, $env:ANDROID_SDK_ROOT) + $defaults) {
        if (-not $candidate -or -not (Test-Path -LiteralPath $candidate)) { continue }
        if (@($markers | Where-Object { Test-Path -LiteralPath (Join-Path $candidate $_) }).Count) { return $candidate }
    }
    return $null
}

function Get-FileSha256([string]$Path) {
    $sha = [Security.Cryptography.SHA256]::Create()
    $stream = [IO.File]::OpenRead($Path)
    try { return ([BitConverter]::ToString($sha.ComputeHash($stream)) -replace '-', '').ToLowerInvariant() }
    finally { $stream.Dispose(); $sha.Dispose() }
}

function Test-Sha256([string]$Path, [string]$Expected) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return $false }
    return (Get-FileSha256 $Path) -ieq $Expected
}

function Get-ContentSha256([string]$Path) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($sha.ComputeHash([IO.File]::ReadAllBytes($Path))).Replace('-', '') }
    finally { $sha.Dispose() }
}

function Get-StringSha256([string]$Text) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($Text))).Replace('-', '') }
    finally { $sha.Dispose() }
}

# The GPU inputs Ninja does not track, split by what they invalidate: the toolchain (compiler, configuration, FFmpeg)
# needs every GPU object recompiled; a dependency pin or patch only needs Ninja's affected consumers recompiled from
# the re-fetched sources. Sources, headers, shaders and flags stay in Ninja's dependency graph.
function Get-GpuRuntimeIdentity([string]$Configuration, [string]$CompilerIdentity, [string]$GpuRoot) {
    $toolchain = "config=$Configuration`ncompiler=$CompilerIdentity`n" +
        'ffmpeg=' + (Get-ContentSha256 (Join-Path $GpuRoot 'ffmpeg.txt'))
    $dependencies = New-Object Text.StringBuilder
    foreach ($line in Get-Content -LiteralPath (Join-Path $GpuRoot 'deps.txt')) {
        if ($line -match '^\s*(#|$)') { continue }
        $path, $url, $commit = -split $line
        # Dependencies outside gpu\ (LibAtrac9, trg-launcher) are not part of the video core.
        if ($path -match '^\.\.') { continue }
        $patchDir = Join-Path $GpuRoot ('patches\' + (Split-Path $path -Leaf))
        $patches = @(Get-ChildItem -LiteralPath $patchDir -Filter '*.patch' -File -ErrorAction SilentlyContinue | Sort-Object Name)
        [void]$dependencies.Append("dep=$path@$commit patches=").Append((Get-PatchFingerprint $patches)).Append("`n")
    }
    return "toolchain=$(Get-StringSha256 $toolchain)`ndependencies=$(Get-StringSha256 $dependencies.ToString())"
}

function Get-GpuIdentityPart([string]$Identity, [string]$Name) {
    $match = [regex]::Match($Identity, "(?m)^$Name=([0-9A-F]{64})$")
    if ($match.Success) { return $match.Groups[1].Value }
    return ''
}

function Get-CompilerIdentity([string]$CompilerPath) {
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { $text = (& $CompilerPath --version 2>&1 | Out-String).Trim() }
    finally { $ErrorActionPreference = $previous }
    if ($LASTEXITCODE -ne 0 -or -not $text) { Stop-Tool "clang++ --version failed ($CompilerPath)" }
    return $text
}

function Get-GpuRuntimeStampPath([string]$BuildDir) { return (Join-Path $BuildDir 'gpu\.sos_runtime_identity') }

function Read-GpuRuntimeStamp([string]$BuildDir) {
    $path = Get-GpuRuntimeStampPath $BuildDir
    if (-not (Test-Path -LiteralPath $path)) { return '' }
    return ((Get-Content -LiteralPath $path -Raw).Trim() -replace "`r`n", "`n")
}

# Written only when the identity changes, so an unchanged build leaves the artifact times alone.
function Set-GpuRuntimeStamp([string]$BuildDir, [string]$Identity) {
    if ((Read-GpuRuntimeStamp $BuildDir) -eq $Identity) { return }
    $path = Get-GpuRuntimeStampPath $BuildDir
    New-Item -ItemType Directory -Force -Path (Split-Path $path -Parent) | Out-Null
    [IO.File]::WriteAllText($path, $Identity, [Text.Encoding]::ASCII)
}

# The GPU objects, archive and executable built from other inputs. A file that cannot be deleted (a running game)
# throws; the build never goes on to launch old artifacts.
function Reset-GpuRuntimeArtifacts([string]$BuildDir) {
    $objects = Join-Path $BuildDir 'gpu\CMakeFiles\dcpgpu.dir'
    if (Test-Path -LiteralPath $objects) {
        Get-ChildItem -LiteralPath $objects -Force | Remove-Item -Recurse -Force -ErrorAction Stop
    }
    foreach ($file in (Join-Path $BuildDir 'gpu\libdcpgpu.a'), (Join-Path $BuildDir 'bin\sons_of_sparta.exe')) {
        if (Test-Path -LiteralPath $file) { Remove-Item -LiteralPath $file -Force -ErrorAction Stop }
    }
}

# A changed toolchain makes every GPU object unusable; a dependency-only change is rebuilt by Ninja from the sources
# that Sync-GpuDependencies re-fetched. Without a stamp, existing artifacts are accepted only when the compiler is not
# newer than all of them.
function Sync-GpuRuntimeArtifacts([string]$BuildDir, [string]$Identity, [string]$CompilerPath) {
    $stamp = Read-GpuRuntimeStamp $BuildDir
    if ($stamp -eq $Identity) { return }
    $objects = Join-Path $BuildDir 'gpu\CMakeFiles\dcpgpu.dir'
    $artifacts = @()
    if (Test-Path -LiteralPath $objects) { $artifacts += @(Get-ChildItem -LiteralPath $objects -Recurse -File) }
    foreach ($file in (Join-Path $BuildDir 'gpu\libdcpgpu.a'), (Join-Path $BuildDir 'bin\sons_of_sparta.exe')) {
        if (Test-Path -LiteralPath $file) { $artifacts += Get-Item -LiteralPath $file }
    }
    if ($artifacts.Count -eq 0) { return }
    if ($stamp) {
        $stampToolchain = Get-GpuIdentityPart $stamp 'toolchain'
        if ($stampToolchain -and $stampToolchain -eq (Get-GpuIdentityPart $Identity 'toolchain')) { return }
    }
    else {
        $compiler = Get-Item -LiteralPath $CompilerPath -ErrorAction SilentlyContinue
        $newest = @($artifacts | ForEach-Object { $_.LastWriteTimeUtc } | Sort-Object -Descending)[0]
        if ($compiler -and $newest -and $compiler.LastWriteTimeUtc -le $newest) { return }
    }
    Write-Step 'GPU runtime inputs changed: rebuilding the GPU artifacts'
    Reset-GpuRuntimeArtifacts $BuildDir
}

# Runs a native tool with stdout and stderr merged into the console and the build log. The tool's exit code stays in
# $LASTEXITCODE for the caller; nothing here changes it.
function Invoke-Native([string]$File, [string[]]$Arguments = @()) {
    Write-BuildLogLine ("$ $File " + ($Arguments -join ' '))
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { & $File @Arguments 2>&1 | Out-BuildLog }
    finally { $ErrorActionPreference = $previous }
}

# A -D define whose value is a C string, in the form the compiler receives it. Windows PowerShell 5.1 and the legacy
# argument mode drop embedded quotes unless they are escaped; PowerShell 7.3 and later escape them itself.
function Get-StringDefine([string]$Name, [string]$Value) {
    $mode = Get-Variable -Name PSNativeCommandArgumentPassing -ValueOnly -ErrorAction SilentlyContinue
    $escape = $PSVersionTable.PSVersion -lt [version]'7.3' -or "$mode" -eq 'Legacy'
    $quote = if ($escape) { '\"' } else { '"' }
    return "-D$Name=$quote$Value$quote"
}

function Get-VenvPython {
    $path = Join-Path $script:RepoRoot '.venv\Scripts\python.exe'
    if (Test-Path -LiteralPath $path) { return $path }
    return $null
}

# Interpreter for the scripts: the project venv, else the py launcher, else the first python on PATH.
function Get-Python {
    $venv = Get-VenvPython
    if ($venv) { return @{ Exe = $venv; Args = @() } }
    $launcher = Get-Command py -ErrorAction SilentlyContinue
    if ($launcher) { return @{ Exe = $launcher.Source; Args = @('-3') } }
    $python = Get-Command python -ErrorAction SilentlyContinue
    if ($python) { return @{ Exe = $python.Source; Args = @() } }
    return $null
}

# Runs scripts/<name> with isolated-mode Python so nothing next to the data is imported.
function Invoke-Script([string]$Name, [string[]]$Arguments = @()) {
    $python = Get-Python
    if (-not $python) { Stop-Tool 'Python 3 not found. Run tools\setup.ps1.' }
    $script = Join-Path $script:RepoRoot "scripts\$Name"
    & $python.Exe @($python.Args) '-I' $script @Arguments | Out-Host
    return $LASTEXITCODE
}

function Test-PythonModule([string]$Module) {
    $python = Get-Python
    if (-not $python) { return $false }
    & $python.Exe @($python.Args) '-I' '-c' "import $Module" 2>$null
    return ($LASTEXITCODE -eq 0)
}

function Get-Msys2Root {
    $candidates = @($env:MSYS2_ROOT, 'C:\msys64', 'D:\msys64') | Where-Object { $_ }
    foreach ($candidate in $candidates) {
        if (Test-Path -LiteralPath (Join-Path $candidate 'usr\bin\pacman.exe')) { return $candidate }
    }
    return $null
}

# The only supported toolchain: MSYS2 CLANG64, as in the reference ports.
$script:Toolchains = [ordered]@{
    clang64 = @{ Dir = 'clang64'; Compiler = 'clang.exe'; Package = 'mingw-w64-clang-x86_64' }
}
# The milestone loader/runtime needs only the compiler, CMake and Ninja (no SDL3/Vulkan yet).
$script:BuildTools = @('clang.exe', 'clang++.exe', 'cmake.exe', 'ninja.exe', 'pkgconf.exe', 'SDL3.dll', 'glslang.exe', 'vulkan-1.dll', 'libfreetype-6.dll')

function Get-ToolchainStatus([string]$Name) {
    $info = $script:Toolchains[$Name]
    $root = Get-Msys2Root
    $status = @{ Name = $Name; Ready = $false; Bin = $null; Missing = @() }
    if (-not $root) { $status.Missing = @('MSYS2'); return $status }
    $bin = Join-Path $root "$($info.Dir)\bin"
    $status.Bin = $bin
    foreach ($tool in $script:BuildTools) {
        if (-not (Test-Path -LiteralPath (Join-Path $bin $tool))) { $status.Missing += $tool }
    }
    $status.Ready = ($status.Missing.Count -eq 0)
    return $status
}

function Resolve-Toolchain([string]$Requested) {
    if ($Requested -and $Requested -ne 'auto') {
        $status = Get-ToolchainStatus $Requested
        if (-not $status.Ready) { Stop-Tool "Toolchain '$Requested' is incomplete (missing: $($status.Missing -join ', ')). Run tools\setup.ps1." }
        return $status
    }
    foreach ($name in $script:Toolchains.Keys) {
        $status = Get-ToolchainStatus $name
        if ($status.Ready) { return $status }
    }
    Stop-Tool 'MSYS2 CLANG64 (clang, cmake, ninja) not found. Run tools\setup.ps1 for what to install.'
}

# Content fingerprint of a dependency's patch set: empty when it has none.
function Get-PatchFingerprint($files) {
    if (-not $files -or $files.Count -eq 0) { return '' }
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $text = New-Object System.Text.StringBuilder
        foreach ($file in $files) {
            $hex = [System.BitConverter]::ToString($sha.ComputeHash([System.IO.File]::ReadAllBytes($file.FullName))).Replace('-', '')
            [void]$text.Append($file.Name).Append(':').Append($hex).Append("`n")
        }
        $hash = $sha.ComputeHash([System.Text.Encoding]::UTF8.GetBytes($text.ToString()))
        return [System.BitConverter]::ToString($hash).Replace('-', '')
    } finally { $sha.Dispose() }
}

# The pinned checkouts of the deps manifests that .gitignore does not cover: `git add` records each as a submodule.
function Get-UnignoredDependencies([string]$RepoRoot, [string[]]$Manifests = @('gpu\deps.txt', 'android\deps.txt')) {
    $base = [IO.Path]::GetFullPath($RepoRoot).TrimEnd('\')
    foreach ($manifest in $Manifests) {
        foreach ($line in Get-Content -LiteralPath ([IO.Path]::Combine($base, $manifest))) {
            if ($line -match '^\s*(#|$)') { continue }
            $full = [IO.Path]::GetFullPath((Join-Path (Join-Path $base 'gpu') (-split $line)[0]))
            $relative = $full.Substring($base.Length + 1).Replace('\', '/')
            & git -C $base check-ignore --quiet --no-index "$relative/"
            if ($LASTEXITCODE -ne 0) { $relative }
        }
    }
}

# Fetches the pinned sources in gpu\deps.txt missing, at another commit or with another patch set. The stamp holds the
# commit and, for a patched dependency, its patch fingerprint; an unpatched clean checkout at the pin is stamped without
# re-fetching, so its consumers keep their objects.
function Sync-GpuDependencies {
    $git = Get-Command git -ErrorAction SilentlyContinue
    if (-not $git) { Stop-Tool 'git is needed to fetch the video core dependencies (gpu\deps.txt).' }
    $gpu = Join-Path $script:RepoRoot 'gpu'
    foreach ($line in Get-Content -LiteralPath (Join-Path $gpu 'deps.txt')) {
        if ($line -match '^\s*(#|$)') { continue }
        $path, $url, $commit = -split $line
        $dir = Join-Path $gpu $path
        $stamp = Join-Path $dir '.sos_commit'
        $patch_dir = Join-Path $gpu ('patches\' + (Split-Path $path -Leaf))
        $patches = @(Get-ChildItem -LiteralPath $patch_dir -Filter '*.patch' -File -ErrorAction SilentlyContinue | Sort-Object Name)
        $fingerprint = Get-PatchFingerprint $patches
        $expected = if ($fingerprint) { "$commit`n$fingerprint" } else { $commit }
        if (Test-PinnedDependency $dir $stamp $expected) { continue }
        if ($patches.Count -eq 0 -and (Test-PinnedCheckout $dir $commit)) {
            [System.IO.File]::WriteAllText($stamp, $expected, [System.Text.Encoding]::ASCII)
            continue
        }
        Write-Step "Fetching $path ($($commit.Substring(0, 7)))"
        if (Test-Path -LiteralPath $dir) { Remove-Item -LiteralPath $dir -Recurse -Force }
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
        & git -C $dir init --quiet
        & git -C $dir fetch --quiet --depth 1 $url $commit
        if ($LASTEXITCODE -ne 0) { Stop-Tool "git fetch failed for $url" }
        & git -C $dir -c advice.detachedHead=false -c core.autocrlf=false checkout --quiet FETCH_HEAD
        if (Test-Path -LiteralPath (Join-Path $dir '.gitmodules')) {
            & git -C $dir submodule update --quiet --init --recursive --depth 1
            if ($LASTEXITCODE -ne 0) { Stop-Tool "submodules of $path failed" }
        }
        foreach ($patch in $patches) {
            & git -C $dir -c core.autocrlf=false apply $patch.FullName
            if ($LASTEXITCODE -ne 0) { Stop-Tool "patch $($patch.Name) does not apply to $path" }
        }
        [System.IO.File]::WriteAllText($stamp, $expected, [System.Text.Encoding]::ASCII)
    }
}

# FFmpeg is built from gpu\ffmpeg.txt by tools\build-ffmpeg.sh with the licence it pins, never taken from MSYS2, whose
# GPL-3.0-or-later build cannot ship with this GPL-2.0-only program.
function Read-FFmpegPin {
    $pin = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $script:RepoRoot 'gpu\ffmpeg.txt')) {
        if ($line -match '^\s*(#|$)') { continue }
        $key, $value = $line -split '\s+', 2
        $pin[$key] = $value
    }
    foreach ($key in 'version', 'url', 'sha256', 'license', 'configure') { if (-not $pin[$key]) { throw "gpu\ffmpeg.txt has no $key" } }
    return $pin
}

function Get-FFmpegPrefix { Join-Path $script:RepoRoot "cache\deps\ffmpeg\$((Read-FFmpegPin).version)\clang64" }

# Builds FFmpeg in MSYS2 CLANG64 when the prefix does not hold the current pin; returns the prefix.
function Sync-FFmpeg {
    $prefix = Get-FFmpegPrefix
    $work = Join-Path (Split-Path $prefix -Parent) 'work'
    $bash = Join-Path (Get-Msys2Root) 'usr\bin\bash.exe'
    if (-not (Test-Path -LiteralPath $bash)) { Stop-Tool 'MSYS2 bash is needed to build FFmpeg (tools\setup.ps1)' }
    $saved = @{ MSYSTEM = $env:MSYSTEM; CHERE_INVOKING = $env:CHERE_INVOKING }
    $env:MSYSTEM = 'CLANG64'
    $env:CHERE_INVOKING = '1'
    Push-Location $script:RepoRoot
    try {
        $command = "bash tools/build-ffmpeg.sh '$($prefix.Replace('\', '/'))' '$($work.Replace('\', '/'))'"
        & $bash -lc $command 2>&1 | ForEach-Object { Write-Host "  $_"; Write-BuildLogLine "  $_" }
        if ($LASTEXITCODE -ne 0) { Stop-Tool 'FFmpeg could not be built (tools\build-ffmpeg.sh, gpu\ffmpeg.txt)' }
    } finally {
        Pop-Location
        foreach ($name in $saved.Keys) {
            if ($null -eq $saved[$name]) { Remove-Item "env:$name" -ErrorAction SilentlyContinue } else { Set-Item "env:$name" $saved[$name] }
        }
    }
    return $prefix
}

# An FFmpeg DLL is the pinned build: it carries the licence gpu\ffmpeg.txt names, never a version 3 licence.
function Test-PinnedFFmpegDll([string]$Path) {
    $text = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($Path))
    return $text.Contains((Read-FFmpegPin).license) -and -not $text.Contains('version 3 or later')
}

# The FFmpeg DLLs sit beside the loader, as in a release; the build installs them from the pinned prefix.
function Install-FFmpegRuntime([string]$Prefix, [string]$Directory) {
    foreach ($dll in Get-ChildItem -LiteralPath (Join-Path $Prefix 'bin') -Filter '*.dll' -File) {
        if (-not (Test-PinnedFFmpegDll $dll.FullName)) { Stop-Tool "$($dll.Name) is not the FFmpeg of gpu\ffmpeg.txt" }
        $target = Join-Path $Directory $dll.Name
        if (-not (Test-Path -LiteralPath $target) -or (Get-FileHash -LiteralPath $target).Hash -ne (Get-FileHash -LiteralPath $dll.FullName).Hash) {
            Copy-Item -LiteralPath $dll.FullName -Destination $target -Force
        }
    }
}

function Get-PeImports([string]$Objdump, [string]$Path) {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { $lines = & $Objdump -p $Path 2>$null } finally { $ErrorActionPreference = $prev }
    if ($LASTEXITCODE -ne 0) { Stop-Tool "llvm-objdump -p failed on $Path" }
    $imports = New-Object System.Collections.Generic.List[string]
    foreach ($line in $lines) {
        if ($line -match '^\s*DLL Name:\s*(\S+)') { $imports.Add($Matches[1]) }
    }
    return @($imports | Sort-Object -Unique)
}

function Test-WindowsSystemDll([string]$Name) {
    $lower = $Name.ToLowerInvariant()
    if ($lower -match '^(api-ms-win-|ext-ms-win-)') { return $true }
    $sys = @(
        'advapi32.dll', 'avrt.dll', 'bcrypt.dll', 'cfgmgr32.dll', 'comctl32.dll', 'comdlg32.dll',
        'crypt32.dll', 'd3d11.dll', 'd3d12.dll', 'dbghelp.dll', 'dinput8.dll', 'dwmapi.dll',
        'dwrite.dll', 'dxgi.dll', 'gdi32.dll', 'hid.dll', 'imm32.dll', 'iphlpapi.dll', 'kernel32.dll',
        'kernelbase.dll', 'mmdevapi.dll', 'msvcrt.dll', 'ntdll.dll', 'ole32.dll', 'oleaut32.dll',
        'opengl32.dll', 'powrprof.dll', 'propsys.dll', 'psapi.dll', 'rpcrt4.dll', 'secur32.dll',
        'setupapi.dll', 'shell32.dll', 'shlwapi.dll', 'ucrtbase.dll', 'user32.dll', 'userenv.dll',
        'usp10.dll', 'uxtheme.dll', 'version.dll', 'vulkan-1.dll', 'winhttp.dll', 'winmm.dll', 'ws2_32.dll',
        'xinput1_4.dll', 'xinput9_1_0.dll', 'api-ms-win-core-synch-l1-2-0.dll', 'synchronization.dll'
    )
    return $sys -contains $lower
}


function Test-FFmpegDllName([string]$Name) {
    return $Name -match '^(avcodec|avformat|avutil|swresample|swscale|avfilter|avdevice)-\d+\.dll$'
}

# The pinned FFmpeg imports Windows system DLLs and its own libraries only: x264 is static inside avcodec.
function Get-FFmpegImportProblems([hashtable]$ImportsByDll) {
    $problems = New-Object System.Collections.Generic.List[string]
    foreach ($name in @($ImportsByDll.Keys | Sort-Object)) {
        foreach ($import in $ImportsByDll[$name]) {
            if ((Test-WindowsSystemDll $import) -or (Test-FFmpegDllName $import)) { continue }
            $problems.Add("FFmpeg DLL $name imports $import, which the pinned build (static x264, no autodetected libraries) does not use")
        }
    }
    return $problems
}

function Get-FFmpegFolderImportProblems([string]$Objdump, [string]$Folder) {
    $imports = @{}
    foreach ($dll in @(Get-ChildItem -LiteralPath $Folder -Filter '*.dll' -File | Where-Object { Test-FFmpegDllName $_.Name })) {
        $imports[$dll.Name] = @(Get-PeImports $Objdump $dll.FullName)
    }
    if ($imports.Count -eq 0) { return @("No FFmpeg DLL in $Folder") }
    return Get-FFmpegImportProblems $imports
}

# Every component built into the FFmpeg DLLs ships its notice beside them.
function Get-FFmpegLicenseProblems([string]$LicenseFolder) {
    $pin = Read-FFmpegPin
    $required = @('BUILD.txt', 'LICENSE.md', 'COPYING.LGPLv2.1')
    if ($pin.license -like 'GPL*') { $required += 'COPYING.GPLv2' }
    if ($pin.configure -match '--enable-libx264') { $required += 'x264-COPYING.txt' }
    if ($pin.configure -match '--enable-ffnvcodec') { $required += 'nv-codec-headers.txt' }
    if ($pin.windows -match '--enable-amf') { $required += 'AMF-headers.txt' }
    $problems = New-Object System.Collections.Generic.List[string]
    foreach ($name in $required) {
        $file = Join-Path $LicenseFolder $name
        if (-not (Test-Path -LiteralPath $file -PathType Leaf) -or (Get-Item -LiteralPath $file).Length -eq 0) {
            $problems.Add("Missing FFmpeg notice: licenses/ffmpeg/$name")
        }
    }
    return $problems
}
# The local evidence of the supported builds (boot images, game folders) and its summary.
. (Join-Path $PSScriptRoot '_evidence.ps1')
