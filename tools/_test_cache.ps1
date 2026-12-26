# Persistent, conservative evidence cache of tools\test.ps1 and of the harnesses it runs, kept under build\test-cache: the
# result of a group that passed, the compiled test programs of the mutation harnesses and the fingerprints that decide when
# either may be used again. An entry is used only when every input it was made from has the same content now; whatever
# cannot be proven equal is run again. Works in Windows PowerShell 5.1 and PowerShell 7.
#
# Modes (SOS_TEST_CACHE_MODE): use (default), rerun (compiled programs are reused, every check runs again: -Fresh and the
# groups that measure time or hardware) and off (nothing is read or written).

$script:TestCacheSchema = 1
# Raise it when the way a group decides pass or fail changes: every cached result is then stale.
$script:TestCacheEpoch = 1
$script:CacheRepoRoot = Split-Path -Parent $PSScriptRoot
$script:FileDigestMemo = @{}
$script:EnvironmentMemo = @{}
$script:TreeManifestMemo = $null
$script:ToolReaders = $null
$script:TextMemo = @{}
$script:CacheTextEncoding = New-Object System.Text.UTF8Encoding($false)

function ConvertTo-HexText([byte[]]$Bytes) {
    $text = New-Object System.Text.StringBuilder ($Bytes.Length * 2)
    foreach ($byte in $Bytes) { [void]$text.Append($byte.ToString('x2')) }
    return $text.ToString()
}

function Get-TextDigest([string]$Text) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try { return ConvertTo-HexText ($sha.ComputeHash($script:CacheTextEncoding.GetBytes($Text))) } finally { $sha.Dispose() }
}

function Get-PartsDigest([object[]]$Parts) {
    return Get-TextDigest ((@($Parts) | ForEach-Object { "$_" }) -join "`0")
}

# SHA-256 of a file's content, remembered by this process for an unchanged size and write time. 'missing' for a file that is not there.
function Get-FileDigest([string]$Path) {
    $item = New-Object System.IO.FileInfo $Path
    if (-not $item.Exists) { return 'missing' }
    $memo = '{0}|{1}|{2}' -f $item.FullName, $item.Length, $item.LastWriteTimeUtc.Ticks
    if ($script:FileDigestMemo.ContainsKey($memo)) { return $script:FileDigestMemo[$memo] }
    $sha = [System.Security.Cryptography.SHA256]::Create()
    $stream = $null
    try {
        $stream = [System.IO.File]::Open($item.FullName, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::ReadWrite)
        $digest = ConvertTo-HexText ($sha.ComputeHash($stream))
    } catch { return 'unreadable' } finally { if ($stream) { $stream.Dispose() }; $sha.Dispose() }
    $script:FileDigestMemo[$memo] = $digest
    return $digest
}

function Test-RecordObject($Value) {
    return ($Value -is [System.Management.Automation.PSCustomObject] -or $Value -is [System.Collections.IDictionary])
}

function Test-RecordHas($Record, [string]$Name) {
    if ($Record -is [System.Collections.IDictionary]) { return $Record.Contains($Name) }
    return ($Record -is [System.Management.Automation.PSCustomObject] -and $null -ne $Record.PSObject.Properties[$Name])
}

# A field of a stored record, $null when the record has none: stored records come from disk, so no field is taken for granted.
function Get-RecordField($Record, [string]$Name) {
    if (-not (Test-RecordHas $Record $Name)) { return $null }
    if ($Record -is [System.Collections.IDictionary]) { return $Record[$Name] }
    return $Record.PSObject.Properties[$Name].Value
}

function Test-RecordText($Record, [string]$Name, [bool]$AllowEmpty = $false) {
    $value = Get-RecordField $Record $Name
    return ($value -is [string] -and ($AllowEmpty -or $value.Length -gt 0))
}

function Test-RecordNumber($Record, [string]$Name) {
    $value = Get-RecordField $Record $Name
    return ($value -is [long] -or $value -is [int] -or $value -is [double])
}

function Test-RecordList($Record, [string]$Name) {
    if (-not (Test-RecordHas $Record $Name)) { return $false }
    if ($Record -is [System.Collections.IDictionary]) { return ($Record[$Name] -is [System.Array]) }
    return ($Record.PSObject.Properties[$Name].Value -is [System.Array])
}

# The digest of an input that could be told. 'missing' and 'unreadable' are states, not content: two of them are never the same input.
function Test-DigestValue($Value) {
    return ($Value -is [string] -and $Value -match '^[0-9a-f]{64}$')
}

function Test-ArtifactMeta($Meta) {
    if (-not (Test-RecordObject $Meta) -or -not (Test-RecordNumber $Meta 'Length')) { return $false }
    return ((Get-RecordField $Meta 'Length') -ge 0 -and (Test-DigestValue (Get-RecordField $Meta 'Sha256')))
}

function Get-TestCacheMode {
    $mode = "$env:SOS_TEST_CACHE_MODE".Trim().ToLowerInvariant()
    if ($mode -eq 'rerun' -or $mode -eq 'off') { return $mode }
    return 'use'
}

function Get-TestCacheRoot {
    $root = if ($env:SOS_TEST_CACHE) { $env:SOS_TEST_CACHE } else { Join-Path $script:CacheRepoRoot 'build\test-cache' }
    return [System.IO.Path]::GetFullPath($root).TrimEnd('\', '/')
}

# One id for everything a validation run starts: results written under it count as run now, not as earlier evidence.
function Initialize-TestSession {
    if (-not $env:SOS_TEST_SESSION) { $env:SOS_TEST_SESSION = [guid]::NewGuid().ToString('N').Substring(0, 12) }
    return $env:SOS_TEST_SESSION
}

function Get-TestSession { return "$env:SOS_TEST_SESSION" }

# A path the cache may delete: inside its root, never the root itself, with no reparse point on the way down.
function Test-CachePath([string]$Path) {
    if ([string]::IsNullOrWhiteSpace($Path)) { return $false }
    try { $full = [System.IO.Path]::GetFullPath($Path) } catch { return $false }
    $root = Get-TestCacheRoot
    if ($full.Length -le $root.Length + 1 -or -not $full.StartsWith($root + [System.IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) { return $false }
    $cursor = $full
    while ($cursor.Length -gt $root.Length) {
        if (Test-Path -LiteralPath $cursor) {
            if ((Get-Item -LiteralPath $cursor -Force).Attributes -band [System.IO.FileAttributes]::ReparsePoint) { return $false }
        }
        $cursor = Split-Path -Parent $cursor
        if (-not $cursor) { return $false }
    }
    return $true
}

function Remove-CacheFile([string]$Path) {
    if (-not (Test-CachePath $Path)) { return }
    try { Remove-Item -LiteralPath $Path -Force -ErrorAction Stop } catch { $null = $_ }
}

function Remove-CacheDirectory([string]$Path) {
    if (-not (Test-CachePath $Path)) { return }
    try { Remove-Item -LiteralPath $Path -Recurse -Force -ErrorAction Stop } catch { $null = $_ }
}

# The new content is written beside the target and moved over it: a reader sees the old file or the whole new one.
function Write-CacheFileAtomic([string]$Path, [string]$Text) {
    $folder = Split-Path -Parent $Path
    if (-not (Test-Path -LiteralPath $folder)) { New-Item -ItemType Directory -Force -Path $folder | Out-Null }
    $partial = '{0}.{1}.{2}.tmp' -f $Path, $PID, [guid]::NewGuid().ToString('N').Substring(0, 8)
    $lock = Enter-CacheLock "file|$Path" 10
    try {
        [System.IO.File]::WriteAllText($partial, $Text, $script:CacheTextEncoding)
        for ($attempt = 0; $attempt -lt 5; $attempt++) {
            try {
                if (Test-Path -LiteralPath $Path) { [System.IO.File]::Replace($partial, $Path, [NullString]::Value) } else { [System.IO.File]::Move($partial, $Path) }
                return $true
            } catch { Start-Sleep -Milliseconds (20 * ($attempt + 1)) }
        }
        return $false
    } finally {
        Exit-CacheLock $lock
        if (Test-Path -LiteralPath $partial) { Remove-Item -LiteralPath $partial -Force -ErrorAction SilentlyContinue }
    }
}

function Get-CacheEntryPath([string]$Kind, [string]$Key) {
    $safe = ($Key -replace '[^A-Za-z0-9._-]', '_')
    return Join-Path (Join-Path (Join-Path (Get-TestCacheRoot) $Kind) $safe.Substring(0, [Math]::Min(2, $safe.Length))) "$safe.json"
}

# One entry: the digest of its own text on the first line, the record on the second. A truncated or edited file fails the check.
function Write-CacheEntry([string]$Kind, [string]$Key, $Body) {
    if ((Get-TestCacheMode) -eq 'off') { return $false }
    try {
        $record = [ordered]@{ schema = $script:TestCacheSchema; kind = $Kind; key = $Key; epoch = $script:TestCacheEpoch
                              created = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds(); session = (Get-TestSession); body = $Body }
        $json = ConvertTo-Json -InputObject $record -Depth 10 -Compress
        return Write-CacheFileAtomic (Get-CacheEntryPath $Kind $Key) ((Get-TextDigest $json) + "`n" + $json)
    } catch { return $false }
}

function Read-CacheEntry([string]$Kind, [string]$Key) {
    if ((Get-TestCacheMode) -eq 'off') { return $null }
    $path = Get-CacheEntryPath $Kind $Key
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { return $null }
    $text = $null
    for ($attempt = 0; $attempt -lt 4 -and $null -eq $text; $attempt++) {
        try { $text = [System.IO.File]::ReadAllText($path) }
        catch {
            # One catch: compiled code of Windows PowerShell 5.1 picks the wrong one of several typed catches.
            $why = $_.Exception.GetBaseException()
            if ($why -is [System.IO.FileNotFoundException] -or $why -is [System.IO.DirectoryNotFoundException]) { return $null }
            if ($why -isnot [System.IO.IOException] -and $why -isnot [System.UnauthorizedAccessException]) { throw }
            Start-Sleep -Milliseconds (25 * ($attempt + 1))
        }
    }
    if ($null -eq $text) { return $null }
    $record = ConvertFrom-CacheEntryText $text $Kind $Key
    if ($record) { return $record }
    Remove-CacheEntryIfInvalid $path $Kind $Key
    return $null
}

# The record of an entry's text, or $null when the text is not a whole entry of this kind and key: truncated, edited, another schema or epoch, or not a record.
function ConvertFrom-CacheEntryText([string]$Text, [string]$Kind, [string]$Key) {
    try {
        $split = $Text.IndexOf("`n")
        if ($split -ne 64) { return $null }
        $json = $Text.Substring($split + 1)
        if ((Get-TextDigest $json) -ne $Text.Substring(0, $split)) { return $null }
        $record = $json | ConvertFrom-Json
        if (-not (Test-RecordObject $record)) { return $null }
        if ((Get-RecordField $record 'schema') -ne $script:TestCacheSchema -or (Get-RecordField $record 'kind') -ne $Kind -or (Get-RecordField $record 'key') -ne $Key -or (Get-RecordField $record 'epoch') -ne $script:TestCacheEpoch) { return $null }
        if (-not (Test-RecordText $record 'session' $true) -or -not (Test-RecordObject (Get-RecordField $record 'body'))) { return $null }
        return $record
    } catch { return $null }
}

# A writer may be replacing the file: it is removed only when it is still invalid after taking the writer's lock.
function Remove-CacheEntryIfInvalid([string]$Path, [string]$Kind, [string]$Key) {
    $lock = Enter-CacheLock "file|$Path" 10
    if (-not $lock) { return }
    try {
        $again = $null
        try { $again = [System.IO.File]::ReadAllText($Path) } catch { return }
        if (-not (ConvertFrom-CacheEntryText $again $Kind $Key)) { Remove-CacheFile $Path }
    } finally { Exit-CacheLock $lock }
}

# A compiled test program kept by the content it was built from: size and digest are checked again before it is handed out.
function Save-CacheArtifact([string]$Key, [string]$Source) {
    if ((Get-TestCacheMode) -eq 'off' -or -not (Test-Path -LiteralPath $Source -PathType Leaf)) { return $null }
    try {
        $target = (Get-CacheEntryPath 'artifacts' $Key) -replace '\.json$', '.bin'
        $folder = Split-Path -Parent $target
        if (-not (Test-Path -LiteralPath $folder)) { New-Item -ItemType Directory -Force -Path $folder | Out-Null }
        $partial = '{0}.{1}.{2}.tmp' -f $target, $PID, [guid]::NewGuid().ToString('N').Substring(0, 8)
        try {
            Copy-Item -LiteralPath $Source -Destination $partial -Force
            $meta = [pscustomobject]@{ Sha256 = (Get-FileDigest $partial); Length = (Get-Item -LiteralPath $partial).Length }
            if (-not (Test-ArtifactMeta $meta)) { return $null }
            if (Test-Path -LiteralPath $target) { [System.IO.File]::Replace($partial, $target, [NullString]::Value) } else { [System.IO.File]::Move($partial, $target) }
            return $meta
        } finally { if (Test-Path -LiteralPath $partial) { Remove-Item -LiteralPath $partial -Force -ErrorAction SilentlyContinue } }
    } catch { return $null }
}

function Restore-CacheArtifact([string]$Key, $Meta, [string]$Destination) {
    if ((Get-TestCacheMode) -eq 'off' -or -not (Test-ArtifactMeta $Meta)) { return $false }
    $source = (Get-CacheEntryPath 'artifacts' $Key) -replace '\.json$', '.bin'
    if (-not (Test-Path -LiteralPath $source -PathType Leaf)) { return $false }
    if ((Get-Item -LiteralPath $source).Length -ne [long]$Meta.Length -or (Get-FileDigest $source) -ne $Meta.Sha256) { Remove-CacheFile $source; return $false }
    try {
        $folder = Split-Path -Parent $Destination
        if (-not (Test-Path -LiteralPath $folder)) { New-Item -ItemType Directory -Force -Path $folder | Out-Null }
        Copy-Item -LiteralPath $source -Destination $Destination -Force
        (Get-Item -LiteralPath $source).LastWriteTimeUtc = [DateTime]::UtcNow
        return $true
    } catch { return $false }
}

# Keeps the programs and workspaces of the compile cache under a size: the least recently used go first.
function Invoke-TestCachePrune([long]$MaxBytes = 0) {
    if ($MaxBytes -le 0) {
        $megabytes = 0
        if (-not [int]::TryParse("$env:SOS_TEST_CACHE_MAX_MB", [ref]$megabytes) -or $megabytes -lt 64) { $megabytes = 4096 }
        $MaxBytes = [long]$megabytes * 1MB
    }
    $removed = 0
    foreach ($kind in 'artifacts', 'hostws') {
        $folder = Join-Path (Get-TestCacheRoot) $kind
        if (-not (Test-Path -LiteralPath $folder -PathType Container)) { continue }
        $units = @(if ($kind -eq 'artifacts') { Get-ChildItem -LiteralPath $folder -Recurse -File -Force -ErrorAction SilentlyContinue }
                   else { Get-ChildItem -LiteralPath $folder -Directory -Force -ErrorAction SilentlyContinue | ForEach-Object { Get-ChildItem -LiteralPath $_.FullName -Directory -Force -ErrorAction SilentlyContinue } })
        $sized = @($units | ForEach-Object {
                $size = if ($_.PSIsContainer) { [long](Get-ChildItem -LiteralPath $_.FullName -Recurse -File -Force -ErrorAction SilentlyContinue | Measure-Object Length -Sum).Sum } else { $_.Length }
                [pscustomobject]@{ Path = $_.FullName; Size = $size; Used = $_.LastWriteTimeUtc; Container = $_.PSIsContainer }
            })
        $total = [long](@($sized | Measure-Object Size -Sum).Sum)
        foreach ($unit in @($sized | Sort-Object Used)) {
            if ($total -le $MaxBytes) { break }
            if ($unit.Used -gt [DateTime]::UtcNow.AddHours(-2)) { continue }
            if ($unit.Container) { Remove-CacheDirectory $unit.Path } else { Remove-CacheFile $unit.Path }
            $total -= $unit.Size
            $removed++
        }
    }
    return $removed
}

# One holder at a time of a named piece of the cache across processes, with a time limit: $null when it could not be had.
function Enter-CacheLock([string]$Name, [int]$Seconds = 600) {
    $mutex = [System.Threading.Mutex]::new($false, ('Local\sos-cache-' + (Get-TextDigest $Name).Substring(0, 24)))
    $held = $false
    try { $held = $mutex.WaitOne($Seconds * 1000) } catch [System.Threading.AbandonedMutexException] { $held = $true }
    if ($held) { return $mutex }
    $mutex.Dispose()
    return $null
}

function Exit-CacheLock($Mutex) {
    if (-not $Mutex) { return }
    try { $Mutex.ReleaseMutex() } catch { $null = $_ }
    $Mutex.Dispose()
}

function Invoke-GitText([string]$Root, [string[]]$Arguments) {
    $info = New-Object System.Diagnostics.ProcessStartInfo('git')
    $info.Arguments = ConvertTo-ArgumentString (@('-C', $Root, '-c', 'core.quotepath=off') + $Arguments)
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.StandardOutputEncoding = [System.Text.Encoding]::UTF8
    $process = [System.Diagnostics.Process]::Start($info)
    $error = $process.StandardError.ReadToEndAsync()
    $text = $process.StandardOutput.ReadToEnd()
    $process.WaitForExit()
    $code = $process.ExitCode
    $process.Dispose()
    if ($code -ne 0) { throw "git $($Arguments -join ' ') failed: $($error.Result.Trim())" }
    return $text
}

# What no group's verdict can depend on except the groups that test it: the runner, its reports, history and cache. They are
# kept out of the tree digest so that changing them does not make every group stale; a group that tests one of them says so.
$script:NeutralFiles = @('tools/test.ps1', 'tools/_progress.ps1', 'tools/_test_history.ps1', 'tools/_test_scheduler.ps1', 'tools/_test_cache.ps1',
    'tools/_validation.ps1', 'tools/_validation_project.ps1', 'tools/_validation.sh')

# Libraries whose text only names scripts, in messages and tables: a group that loads them depends on them and on what they load,
# not on what they mention.
$script:UnexpandedFiles = 'tools/_common.ps1', 'tools/test.ps1', 'tools/_validation.ps1', 'tools/_validation_project.ps1', 'tools/_test_cache.ps1',
    'tools/_test_runner.ps1', 'tools/_test_scheduler.ps1', 'tools/_test_history.ps1', 'tools/_test_scope.ps1', 'tools/_progress.ps1',
    'tools/_preflight.ps1', 'tools/_harness_audit.ps1', 'tools/_clang_build.ps1', 'tools/_mutation.ps1', 'tools/_host_test.ps1', 'tools/_wsl_deps.ps1'

# Scripts a group runs: kept out of the tree digest, and added back to the groups that run or load them.
function Test-NeutralPath([string]$Relative) {
    $path = $Relative.Replace('\', '/')
    if ($script:NeutralFiles -contains $path) { return $true }
    if ($path -match '^tools/(_[^/]+\.(ps1|sh)|test_[^/]+\.ps1)$') { return $true }
    return ($path -match '^tests/(.+/)?[^/]+\.(ps1|sh)$')
}

# The id git gives this content, so committing a file unchanged keeps its identity.
function Get-GitBlobId([string]$Path) {
    $sha = [System.Security.Cryptography.SHA1]::Create()
    $stream = [System.IO.File]::Open($Path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::ReadWrite)
    try {
        $header = [System.Text.Encoding]::ASCII.GetBytes("blob $($stream.Length)`0")
        [void]$sha.TransformBlock($header, 0, $header.Length, $null, 0)
        $buffer = New-Object byte[] 65536
        while (($read = $stream.Read($buffer, 0, $buffer.Length)) -gt 0) { [void]$sha.TransformBlock($buffer, 0, $read, $null, 0) }
        [void]$sha.TransformFinalBlock($buffer, 0, 0)
        return ConvertTo-HexText $sha.Hash
    } finally { $stream.Dispose(); $sha.Dispose() }
}

$script:TestSourcePattern = '^tests/[^/]+\.(c|cpp)$'
# Text that runs over the whole tests folder or builds a program name at run time.
$script:WholeTestsPattern = '(?im)tests[\\/][^\s''"]*\*|tests[\\/]\$[^\s''"\\/]*(\.(cpp|c)\b|[''"\s)]|$)|=\s*\(?\s*Join-Path[^\r\n]*[''"]tests[''"]\s*\)?\s*$|\bcd\b[^\r\n]*[\\/]tests[''"]?\s*($|&&|;)'

function Get-TreeText([string]$Root, [string]$Relative) {
    $file = Join-Path $Root $Relative
    if (-not $script:TextMemo.ContainsKey($file)) {
        $script:TextMemo[$file] = if (Test-Path -LiteralPath $file -PathType Leaf) { [System.IO.File]::ReadAllText($file) } else { '' }
    }
    return $script:TextMemo[$file]
}

function Find-TestSourceMentions([string]$Text, $Sources) {
    $words = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)
    foreach ($match in [regex]::Matches($Text, '[A-Za-z0-9_]+')) { [void]$words.Add($match.Value) }
    return @($Sources.Keys | Where-Object { $words.Contains([System.IO.Path]::GetFileNameWithoutExtension($_)) })
}

# Test programs whose content reaches only the groups that name them. One that a header, a nested test folder or a build file
# names stays part of every group.
function Get-TestSources([string]$Root, $Entries) {
    $sources = @{}
    foreach ($path in $Entries.Keys) { if ($path -match $script:TestSourcePattern) { $sources[$path] = $Entries[$path] } }
    if (-not $sources.Count) { return $sources }
    foreach ($path in @($Entries.Keys | Where-Object { $_ -notmatch '(^|/)third_party/' -and $_ -match '^tests/.+\.(h|hpp|inc)$|^tests/[^/]+/.+\.(c|cpp)$|(^|/)CMakeLists\.txt$|\.(cmake|gradle|kts)$' })) {
        foreach ($shared in @(Find-TestSourceMentions (Get-TreeText $Root $path) $sources)) { $sources.Remove($shared) }
    }
    return $sources
}

# The test programs a group can read: those its block and scripts name, and those these name. Every one when the group takes
# every script, or something it runs goes over the whole tests folder.
function Get-GroupTestSources($Manifest, [string[]]$Neutral, [string]$BlockText) {
    $sources = $Manifest.TestSources
    if (-not $sources.Count) { return @() }
    $every = @($sources.Keys | Sort-Object)
    if ($Neutral.Count -eq $Manifest.Neutral.Count) { return $every }
    $helpers = @{}
    foreach ($path in $Manifest.Entries.Keys) {
        if ($path -match '\.(py|mjs|js)$|^tests/.+\.(json|txt)$') { $helpers[$path.Substring($path.LastIndexOf('/') + 1).ToLowerInvariant()] += @($path) }
    }
    $seen = New-Object 'System.Collections.Generic.HashSet[string]'
    $queue = New-Object System.Collections.Generic.Queue[object]
    $queue.Enqueue(@($BlockText, $true))
    foreach ($path in $Neutral) { $queue.Enqueue(@((Get-TreeText $Manifest.Root $path), ($script:UnexpandedFiles -notcontains $path))) }
    while ($queue.Count) {
        $text, $judged = $queue.Dequeue()
        if ($judged) {
            if ($text -match $script:WholeTestsPattern) { return $every }
            if ($text -match '[''"]tests[''"]' -and $text -match 'Get-ChildItem|EnumerateFiles|directory_iterator|\bls-files\b|\brglob\b|os\.walk') { return $every }
        }
        foreach ($source in @(Find-TestSourceMentions $text $sources)) {
            if ($seen.Add($source)) { $queue.Enqueue(@((Get-TreeText $Manifest.Root $source), $true)) }
        }
        foreach ($match in [regex]::Matches($text, '[A-Za-z0-9_.-]+\.(?:py|mjs|js|json|txt)\b')) {
            foreach ($helper in @($helpers[$match.Value.ToLowerInvariant()])) {
                if ($helper -and $seen.Add($helper)) { $queue.Enqueue(@((Get-TreeText $Manifest.Root $helper), $true)) }
            }
        }
    }
    return @($every | Where-Object { $seen.Contains($_) })
}

# The files of the working tree, tracked and not ignored, by the git blob id of their content, so uncommitted work is part of it;
# build output, game data and user data are ignored by git and never are.
function Get-TreeManifest([string]$Root, [switch]$Refresh) {
    $full = [System.IO.Path]::GetFullPath($Root).TrimEnd('\', '/')
    if (-not $Refresh -and $script:TreeManifestMemo -and $script:TreeManifestMemo.Root -eq $full) { return $script:TreeManifestMemo }
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $entries = @{}
    $problem = ''
    try {
        $separator = [char]0
        foreach ($record in ((Invoke-GitText $full @('ls-files', '-s', '-z')).Split($separator))) {
            if (-not $record) { continue }
            $tab = $record.IndexOf("`t")
            $fields = $record.Substring(0, $tab).Split(' ')
            $entries[$record.Substring($tab + 1)] = 'g:' + $fields[1]
        }
        foreach ($path in ((Invoke-GitText $full @('ls-files', '-d', '-z')).Split($separator))) { if ($path) { [void]$entries.Remove($path) } }
        foreach ($listing in @('-m'), @('-o', '--exclude-standard')) {
            foreach ($path in ((Invoke-GitText $full (@('ls-files') + $listing + @('-z'))).Split($separator))) {
                if (-not $path) { continue }
                $file = Join-Path $full $path
                if (Test-Path -LiteralPath $file -PathType Leaf) { $entries[$path] = 'g:' + (Get-GitBlobId $file) } else { [void]$entries.Remove($path) }
            }
        }
    } catch { $problem = $_.Exception.Message }
    $base = New-Object System.Collections.Generic.List[string]
    $all = New-Object System.Collections.Generic.List[string]
    $neutral = @{}
    $testSources = Get-TestSources $full $entries
    foreach ($path in @($entries.Keys | Sort-Object)) {
        $all.Add("$path`t$($entries[$path])")
        if (Test-NeutralPath $path) { $neutral[$path] = $entries[$path] }
        elseif ($testSources.ContainsKey($path)) { $base.Add("$path`ttest-source") }
        else { $base.Add("$path`t$($entries[$path])") }
    }
    $manifest = [pscustomobject]@{ Root = $full; Entries = $entries; Neutral = $neutral; TestSources = $testSources; Problem = $problem; Count = $entries.Count
                                   Digest = $(if ($problem) { '' } else { Get-TextDigest ($base -join "`n") }); FullDigest = $(if ($problem) { '' } else { Get-TextDigest ($all -join "`n") }); Seconds = $clock.Elapsed.TotalSeconds }
    $script:TreeManifestMemo = $manifest
    return $manifest
}

# Fetched dependencies are ignored by git and read by the builds: their pinned commit stamps and sizes stand for their content.
function Get-DependencyIdentity([string]$Root) {
    $parts = New-Object System.Collections.Generic.List[string]
    foreach ($relative in 'third_party\trg-launcher', 'third_party\LibAtrac9', 'gpu\third_party\imgui', 'gpu\third_party\magic_enum', 'gpu\third_party\miniz', 'gpu\third_party\xbyak') {
        $folder = Join-Path $Root $relative
        if (-not (Test-Path -LiteralPath $folder -PathType Container)) { $parts.Add("$relative|absent"); continue }
        $stamp = Join-Path $folder '.sos_commit'
        $files = @([System.IO.Directory]::EnumerateFiles($folder, '*', [System.IO.SearchOption]::AllDirectories))
        $size = [long]0
        foreach ($file in $files) { $size += (New-Object System.IO.FileInfo $file).Length }
        $parts.Add(('{0}|{1}|{2}|{3}' -f $relative, $files.Count, $size, $(if (Test-Path -LiteralPath $stamp) { (Get-FileDigest $stamp) } else { 'no stamp' })))
    }
    return Get-TextDigest ($parts -join "`n")
}

# The local game data the build-specific groups read: every file of the boot images and game folders by path, size and write time.
function Get-EvidenceIdentity([string]$Root) {
    $parts = New-Object System.Collections.Generic.List[string]
    foreach ($relative in 'build\image', 'build\research\image', 'game\prepared', 'game\extracted') {
        $folder = Join-Path $Root $relative
        if (-not (Test-Path -LiteralPath $folder -PathType Container)) { $parts.Add("$relative|absent"); continue }
        $prefix = $folder.Length + 1
        foreach ($file in [System.IO.Directory]::EnumerateFiles($folder, '*', [System.IO.SearchOption]::AllDirectories)) {
            $item = New-Object System.IO.FileInfo $file
            $parts.Add(('{0}|{1}|{2}|{3}' -f $relative, $file.Substring($prefix), $item.Length, $item.LastWriteTimeUtc.Ticks))
        }
    }
    $sorted = $parts.ToArray()
    [Array]::Sort($sorted, [StringComparer]::Ordinal)
    return Get-TextDigest ($sorted -join "`n")
}

# The machine, tool or device identity a group asks for in its policy; $null when it cannot be told (such a group is not cached).
function Get-EnvironmentIdentity([string]$Name, [string]$Root = $script:CacheRepoRoot) {
    if ($script:EnvironmentMemo.ContainsKey($Name)) { return $script:EnvironmentMemo[$Name] }
    $value = $null
    try {
        switch ($Name) {
            'host' { $value = "$([Environment]::OSVersion.Version)|$([Environment]::Is64BitOperatingSystem)|$($PSVersionTable.PSEdition)" }
            'toolchain' {
                $status = Get-ToolchainStatus 'clang64'
                $compiler = if ($status.Bin) { Join-Path $status.Bin 'clang++.exe' } else { '' }
                if ($compiler -and (Test-Path -LiteralPath $compiler)) {
                    $text = (& $compiler '--version' 2>&1 | Out-String)
                    $value = if ($LASTEXITCODE -eq 0 -and $text) { Get-TextDigest ($text + (Get-Item -LiteralPath $compiler).Length) } else { $null }
                } else { $value = 'toolchain:absent' }
            }
            'python' {
                $python = Get-Python
                $value = if ($python) { Get-TextDigest ((& $python.Exe @($python.Args) '--version' 2>&1 | Out-String)) } else { 'python:none' }
            }
            'wsl' {
                if (-not (Get-Command wsl.exe -ErrorAction SilentlyContinue)) { $value = 'wsl:none' }
                else {
                    if (-not (Get-Command Get-LinuxToolchain -ErrorAction SilentlyContinue)) { . (Join-Path $PSScriptRoot '_wsl_deps.ps1') }
                    $toolchain = Get-LinuxToolchain
                    $value = if ($toolchain.Identity) { Get-TextDigest $toolchain.Identity } else { 'wsl:unavailable' }
                }
            }
            'cpu' {
                $cpu = @(Get-CimInstance -ClassName Win32_Processor -ErrorAction Stop | Select-Object -First 1)
                if ($cpu.Count) { $value = "$($cpu[0].Name)|$([Environment]::ProcessorCount)" }
            }
            'gpu' {
                $cards = @(Get-CimInstance -ClassName Win32_VideoController -ErrorAction Stop | Sort-Object Name | ForEach-Object { "$($_.Name)|$($_.DriverVersion)" })
                if ($cards.Count) { $value = Get-TextDigest ($cards -join "`n") }
            }
            'android' {
                $names = New-Object System.Collections.Generic.List[string]
                foreach ($variable in 'ANDROID_HOME', 'ANDROID_SDK_ROOT', 'ANDROID_NDK_HOME', 'JAVA_HOME') {
                    $path = [Environment]::GetEnvironmentVariable($variable)
                    $names.Add("$variable=$path")
                    if ($path -and (Test-Path -LiteralPath $path -PathType Container)) {
                        foreach ($sub in 'ndk', 'build-tools', 'platforms', 'platform-tools') {
                            $folder = Join-Path $path $sub
                            if (Test-Path -LiteralPath $folder -PathType Container) { $names.Add("$sub=" + ((Get-ChildItem -LiteralPath $folder -Directory -Force | Sort-Object Name | ForEach-Object { $_.Name }) -join ',')) }
                        }
                    }
                }
                $value = Get-TextDigest ($names -join "`n")
            }
            'device' { $value = "serial=$env:ANDROID_SERIAL" }
            'dependencies' { $value = Get-DependencyIdentity $Root }
            'evidence' { $value = Get-EvidenceIdentity $Root }
        }
    } catch { $value = $null }
    $script:EnvironmentMemo[$Name] = $value
    return $value
}

function Reset-CacheMemo {
    $script:FileDigestMemo = @{}
    $script:EnvironmentMemo = @{}
    $script:TreeManifestMemo = $null
    $script:TextMemo = @{}
}

# The neutral files a group is made of: the scripts it runs and loads, and the ones those name. A name built at run time (a $variable
# inside a quoted .ps1 name) or a group that tests the runner itself takes every neutral file: nothing is left out that cannot be found.
# The scripts of the repository that read the test scripts themselves (a parity or coverage check, a package extractor): a group that
# runs one depends on every neutral file.
function Get-ToolReadingScripts([string]$Root) {
    if ($script:ToolReaders -and $script:ToolReaders.Root -eq $Root) { return $script:ToolReaders.Names }
    $names = @()
    $folder = Join-Path $Root 'scripts'
    if (Test-Path -LiteralPath $folder -PathType Container) {
        $names = @(Get-ChildItem -LiteralPath $folder -Filter '*.py' -File | Where-Object { [IO.File]::ReadAllText($_.FullName) -match '\.ps1|tools[/\\]|tests[/\\]' } | ForEach-Object { $_.Name.ToLowerInvariant() })
    }
    $script:ToolReaders = @{ Root = $Root; Names = $names }
    return $names
}

function Get-GroupNeutralFiles($Manifest, [string[]]$Seeds, [bool]$All, [string]$BlockText = '') {
    if ($All) { return @($Manifest.Neutral.Keys | Sort-Object) }
    if (-not $Seeds.Count) { return @($Manifest.Neutral.Keys | Sort-Object) }
    $byName = @{}
    foreach ($path in $Manifest.Neutral.Keys) {
        $leaf = $path.Substring($path.LastIndexOf('/') + 1).ToLowerInvariant()
        if (-not $byName.ContainsKey($leaf)) { $byName[$leaf] = New-Object System.Collections.Generic.List[string] }
        $byName[$leaf].Add($path)
    }
    $found = New-Object 'System.Collections.Generic.HashSet[string]'
    $queue = New-Object System.Collections.Generic.Queue[string]
    foreach ($reader in (Get-ToolReadingScripts $Manifest.Root)) { if ($BlockText.ToLowerInvariant().Contains($reader)) { return @($Manifest.Neutral.Keys | Sort-Object) } }
    foreach ($match in [regex]::Matches($BlockText, '[A-Za-z0-9_.-]+\.(?:ps1|sh)')) {
        foreach ($candidate in @($byName[$match.Value.ToLowerInvariant()])) { if ($candidate -and $found.Add($candidate)) { $queue.Enqueue($candidate) } }
    }
    foreach ($seed in $Seeds) {
        $relative = $seed.Replace('\', '/')
        if ($relative.StartsWith($Manifest.Root.Replace('\', '/') + '/', [StringComparison]::OrdinalIgnoreCase)) { $relative = $relative.Substring($Manifest.Root.Length + 1) }
        if ($Manifest.Neutral.ContainsKey($relative) -and $found.Add($relative)) { $queue.Enqueue($relative) }
    }
    while ($queue.Count) {
        $current = $queue.Dequeue()
        $file = Join-Path $Manifest.Root $current
        if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { continue }
        if (-not $script:TextMemo.ContainsKey($file)) { $script:TextMemo[$file] = [System.IO.File]::ReadAllText($file) }
        $text = $script:TextMemo[$file]
        $library = $script:UnexpandedFiles -contains $current
        if (-not $library) {
            if ($text -match '(?m)["''][^"''\r\n]*\$[^"''\r\n]*\.(ps1|sh)["'']') { return @($Manifest.Neutral.Keys | Sort-Object) }
            foreach ($reader in (Get-ToolReadingScripts $Manifest.Root)) { if ($text.ToLowerInvariant().Contains($reader)) { return @($Manifest.Neutral.Keys | Sort-Object) } }
        }
        $pattern = if ($library) { '(?m)^[^#\r\n]*?(?<![^\s{;])\.\s+\(Join-Path \$PSScriptRoot ''([A-Za-z0-9_.-]+\.ps1)''\)' } else { '()[A-Za-z0-9_.-]+\.(?:ps1|sh)' }
        foreach ($match in [regex]::Matches($text, $pattern)) {
            $leaf = $(if ($match.Groups[1].Value) { $match.Groups[1].Value } else { $match.Value }).ToLowerInvariant()
            if (-not $byName.ContainsKey($leaf)) { continue }
            foreach ($candidate in $byName[$leaf]) { if ($found.Add($candidate)) { $queue.Enqueue($candidate) } }
        }
    }
    return @($found | Sort-Object)
}

# The environment switches a group's behavior may follow (SOS_* settings, the Android serial): part of every key, except what
# only steers the runner itself.
function Get-SettingsDigest {
    $skip = '^SOS_(TEST_(SESSION|SCOPE|CACHE|CACHE_MODE|CACHE_MAX_MB|HISTORY|JOBS|PROGRESS)|RUN_OWNER|GROUP_TEMP|CANCEL_FILE|CANCEL_GRACE_SECONDS|VALIDATION_.*|PROGRESS|COMPILE_SLOTS|GPU_PRODUCTION_CURRENT)$'
    $pairs = @(Get-ChildItem Env: | Where-Object { ($_.Name -like 'SOS_*' -and $_.Name -notmatch $skip) -or $_.Name -eq 'ANDROID_SERIAL' } | Sort-Object Name | ForEach-Object { "$($_.Name)=$($_.Value)" })
    return Get-TextDigest ($pairs -join "`n")
}

# The inputs of one group, as named digests, and the key they make. Policy: Infra (tests the runner: takes every neutral file),
# Env (identities it depends on), Rerun (never reused), TimingSensitive (reused only inside the validation run that ran it).
function Get-GroupFingerprint([string]$Root, [string]$Name, [string]$Platform, [string]$BlockText, [string[]]$Seeds, $Policy, [string]$RunnerDigest) {
    $manifest = Get-TreeManifest $Root
    if ($manifest.Problem) { return [pscustomobject]@{ Key = $null; ScopeKey = $null; Parts = $null; Why = "the working tree could not be read: $($manifest.Problem)" } }
    $parts = [ordered]@{}
    $parts['runner'] = Get-PartsDigest @($script:TestCacheEpoch, $RunnerDigest)
    $parts['group'] = Get-PartsDigest @($Platform, $Name, ($BlockText -replace '\s+', ' ').Trim())
    $parts['tree'] = $manifest.Digest
    $neutral = @(Get-GroupNeutralFiles $manifest $Seeds ([bool]$Policy.Infra) $BlockText)
    $parts['scripts'] = Get-PartsDigest @($neutral | ForEach-Object { "$_`t$($manifest.Neutral[$_])" })
    $parts['test-sources'] = Get-PartsDigest @(Get-GroupTestSources $manifest $neutral $BlockText | ForEach-Object { "$_`t$($manifest.TestSources[$_])" })
    $parts['settings'] = Get-SettingsDigest
    $names = @('host', 'toolchain') + @($Policy.Env | Where-Object { $_ })
    if ($Policy.Evidence) { $names += 'evidence' }
    $names += 'dependencies'
    foreach ($identity in @($names | Select-Object -Unique)) {
        $value = Get-EnvironmentIdentity $identity $Root
        if ($null -eq $value) { return [pscustomobject]@{ Key = $null; ScopeKey = $null; Parts = $null; Why = "the $identity identity could not be told" } }
        $parts["env:$identity"] = Get-TextDigest $value
    }
    $scoped = @($parts.Keys | Where-Object { $_ -ne 'tree' } | ForEach-Object { $parts[$_] })
    return [pscustomobject]@{ Key = (Get-PartsDigest @($parts.Values)); ScopeKey = (Get-PartsDigest $scoped); Parts = $parts; Why = '' }
}

# The input that changed since the last passing record of a group, for the line that explains why it ran.
function Get-FingerprintChange($Record, $Parts) {
    $stored = Get-RecordField $Record 'parts'
    if (-not (Test-RecordObject $stored)) { return 'no earlier passing result' }
    $changed = @($Parts.Keys | Where-Object { (Test-RecordHas $stored $_) -and (Get-RecordField $stored $_) -ne $Parts[$_] })
    $missing = @($Parts.Keys | Where-Object { -not (Test-RecordHas $stored $_) })
    if ($changed.Count -or $missing.Count) { return 'changed: ' + ((@($changed) + @($missing)) -join ', ') }
    return 'nothing changed'
}

# The stored passing results of a group, newest first, each with its key: a handful, so alternating checkouts do not erase each other.
function Read-GroupRecords([string]$Name) {
    $entry = Read-CacheEntry 'groups' (Get-TextDigest "group|$Name")
    if (-not $entry) { return @() }
    $body = Get-RecordField $entry 'body'
    if (-not (Test-RecordList $body 'records')) { return @() }
    return @(@(Get-RecordField $body 'records') | Where-Object { Test-GroupRecord $_ $Name })
}

function Test-ScopedDepsShape($Deps) {
    if (-not (Test-RecordObject $Deps) -or -not (Test-RecordList $Deps 'files') -or -not (Test-RecordList $Deps 'dirs')) { return $false }
    $files = @(Get-RecordField $Deps 'files')
    if (-not $files.Count) { return $false }
    foreach ($item in @($files) + @(Get-RecordField $Deps 'dirs')) {
        if (-not (Test-RecordObject $item) -or -not (Test-RecordText $item 'p') -or -not (Test-RecordText $item 'd')) { return $false }
    }
    return $true
}

# Whether a stored record has every field a consumer reads, of the type it reads it as. An incomplete or foreign record is a miss.
function Test-GroupRecord($Record, [string]$Name = '') {
    if (-not (Test-RecordObject $Record)) { return $false }
    foreach ($field in 'key', 'run', 'createdText', 'group') { if (-not (Test-RecordText $Record $field)) { return $false } }
    if (-not (Test-RecordText $Record 'session' $true) -or -not (Test-RecordNumber $Record 'created')) { return $false }
    if ($Name -and (Get-RecordField $Record 'group') -ne $Name) { return $false }
    if (-not (Test-RecordObject (Get-RecordField $Record 'parts'))) { return $false }
    foreach ($field in 'display', 'lines', 'evidence', 'coverage') { if (-not (Test-RecordList $Record $field)) { return $false } }
    foreach ($item in @(Get-RecordField $Record 'evidence')) {
        if (-not (Test-RecordObject $item)) { return $false }
        foreach ($field in 'Group', 'Scope', 'Passed', 'Cleanup', 'Kind', 'Build', 'State', 'Detail') { if (-not (Test-RecordHas $item $field)) { return $false } }
    }
    $scoped = Test-RecordHas $Record 'scopeKey'
    if ($scoped -ne (Test-RecordHas $Record 'deps')) { return $false }
    if ($scoped -and (-not (Test-RecordText $Record 'scopeKey') -or -not (Test-ScopedDepsShape (Get-RecordField $Record 'deps')))) { return $false }
    return $true
}

function Save-GroupRecord([string]$Name, $Record) {
    if (-not (Test-GroupRecord $Record $Name)) { return $false }
    $keep = @(Read-GroupRecords $Name | Where-Object { (Get-RecordField $_ 'key') -ne (Get-RecordField $Record 'key') } | Select-Object -First 3)
    return Write-CacheEntry 'groups' (Get-TextDigest "group|$Name") ([ordered]@{ group = $Name; records = @(@($Record) + $keep) })
}

# What a group may reuse: a result of this session (always, it was run now), else an earlier passing record with the same key when the
# mode and the policy allow it. Kind is 'session', 'cached' or '' with the Reason it is run.
function Find-GroupResult([string]$Name, [string]$Key, $Policy, $Parts = $null, $Scope = $null) {
    $records = @(Read-GroupRecords $Name)
    $same = @($records | Where-Object { (Get-RecordField $_ 'key') -eq $Key } | Select-Object -First 1)
    $viaScope = $false
    if (-not $same.Count -and $Policy.Scoped -and $Scope -and $Scope.Key) {
        $same = @($records | Where-Object { (Get-RecordField $_ 'scopeKey') -eq $Scope.Key -and (Test-ScopedDepsCurrent $_ $Scope.Root $Scope.Manifest) } | Select-Object -First 1)
        $viaScope = [bool]$same.Count
    }
    if (-not $same.Count) {
        $last = if ($records.Count) { $records[0] } else { $null }
        $why = if ($Parts) { Get-FingerprintChange $last $Parts } else { 'no earlier passing result with these inputs' }
        return [pscustomobject]@{ Kind = ''; Record = $null; Reason = $why; Last = $last }
    }
    $record = $same[0]
    $session = Get-TestSession
    if ($session -and (Get-RecordField $record 'session') -eq $session) { return [pscustomobject]@{ Kind = 'session'; Record = $record; Reason = ''; Last = $record; Scoped = $viaScope } }
    $mode = Get-TestCacheMode
    if ($mode -ne 'use') { return [pscustomobject]@{ Kind = ''; Record = $record; Reason = '-Fresh runs every selected check'; Last = $record } }
    if ($Policy.Rerun) { return [pscustomobject]@{ Kind = ''; Record = $record; Reason = "this group is always run: $($Policy.Why)"; Last = $record } }
    if ($Policy.TimingSensitive) { return [pscustomobject]@{ Kind = ''; Record = $record; Reason = 'it measures time or stresses threads, so earlier evidence does not tell how this machine behaves now'; Last = $record } }
    return [pscustomobject]@{ Kind = 'cached'; Record = $record; Reason = ''; Last = $record; Scoped = $viaScope }
}

# Whether a finished group is evidence worth keeping: it passed in full, left nothing behind and skipped nothing.
function Test-RecordableResult([string]$State, [string]$Status, $Skipped, $Data, [bool]$Cleanup, $Residue) {
    return ($State -eq 'PASS' -and $Status -eq 'passed' -and -not $Cleanup -and -not $Residue -and @($Skipped).Count -eq 0 -and @($Data).Count -eq 0)
}

# Scoped fingerprints. A group whose whole reading of the repository goes through the shared host runner (tools\_host_test.ps1) has
# a provable dependency set: the test, the files it copies into its workspace (the program reads nothing else there), the
# headers the compiler listed and the listing of the include folders. The runner writes that set while the group runs; a later run
# in which the set is unchanged reuses the result although other files of the tree changed. Any other group keeps the whole tree.
function Test-ScopedScript([string]$Text) {
    if ($Text -notmatch '\bInvoke-HostMutationTest\b') { return $false }
    $body = $Text -replace '(?m)^\s*\.\s+\(Join-Path \$PSScriptRoot ''[A-Za-z0-9_.-]+\.ps1''\)\s*$', ''
    return $body -notmatch '(?i)Get-Content|ReadAll(Text|Lines|Bytes)|Get-ChildItem|Select-String|Test-Path|Get-Item\b|\bgit\b|python|\bwsl|Invoke-Helper|Invoke-Script|Start-Process|Invoke-Expression|\biex\b|clang|Copy-ToWorkspace|Edit-WorkspaceText|\.ps1|\.sh\b|\$env:|\[Environment\]'
}

function Test-ScopedGroup([string]$BlockText, [string[]]$ScriptTexts) {
    if (@($ScriptTexts).Count -ne 1 -or $BlockText -notmatch "^\s*\{?\s*Invoke-Helper\s+'[A-Za-z0-9_.-]+\.ps1'\s+'host'\s*\}?\s*$") { return $false }
    return (Test-ScopedScript $ScriptTexts[0])
}

function Get-DepsFilePath([string]$Name) {
    return Join-Path (Join-Path (Get-TestCacheRoot) 'deps') ((Get-TestSession) + '-' + ($Name -replace '[^A-Za-z0-9._-]', '_') + '.txt')
}

# Called by the host runner while a group runs: names the repository files and folders its result depends on, or says they could not all be told.
function Add-ScopedDependencies([string]$Root, [string[]]$Files, [string[]]$Directories, [bool]$Complete) {
    if (-not $env:SOS_DEPS_FILE) { return }
    $base = [IO.Path]::GetFullPath($Root).TrimEnd('\', '/') + '\'
    $lines = New-Object System.Collections.Generic.List[string]
    foreach ($file in @($Files | Where-Object { $_ })) {
        $full = [IO.Path]::GetFullPath($(if ([IO.Path]::IsPathRooted($file)) { $file } else { Join-Path $Root $file }))
        if ($full.StartsWith($base, [StringComparison]::OrdinalIgnoreCase)) { $lines.Add("file`t" + $full.Substring($base.Length).Replace('\', '/')) } else { $Complete = $false }
    }
    foreach ($directory in @($Directories | Where-Object { $_ })) { $lines.Add("dir`t" + ($directory.Replace('\', '/').Trim('/'))) }
    if (-not $Complete) { $lines.Add('unknown') }
    $folder = Split-Path $env:SOS_DEPS_FILE -Parent
    if (-not (Test-Path -LiteralPath $folder)) { New-Item -ItemType Directory -Force -Path $folder | Out-Null }
    [IO.File]::AppendAllLines($env:SOS_DEPS_FILE, [string[]]$lines.ToArray())
}

# A file of the repository as the working tree has it: its entry in the manifest, or its content when git ignores it (fetched dependencies, generated files).
function Get-DependencyDigest($Manifest, [string]$Root, [string]$Relative) {
    if ($Manifest.Entries.ContainsKey($Relative)) { return [string]$Manifest.Entries[$Relative] }
    $file = Join-Path $Root $Relative.Replace('/', '\')
    if (Test-Path -LiteralPath $file -PathType Leaf) {
        $digest = Get-FileDigest $file
        return $(if (Test-DigestValue $digest) { "s:$digest" } else { 'unreadable' })
    }
    return 'absent'
}

function Get-DirectoryListingDigest($Manifest, [string]$Relative) {
    $prefix = $Relative.TrimEnd('/') + '/'
    return Get-TextDigest (@($Manifest.Entries.Keys | Where-Object { $_.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase) } | Sort-Object) -join "`n")
}

# The dependency set a group wrote, with the digests of the working tree it was read from; $null when it is missing, empty or incomplete.
function Read-ScopedDependencies([string]$Path, [string]$Root, $Manifest) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return $null }
    $files = New-Object System.Collections.Generic.List[object]
    $directories = New-Object System.Collections.Generic.List[object]
    $seen = @{}
    foreach ($line in [IO.File]::ReadAllLines($Path)) {
        if ($line -eq 'unknown') { return $null }
        $fields = $line.Split("`t")
        if ($fields.Count -ne 2 -or $seen.ContainsKey($line)) { continue }
        $seen[$line] = $true
        if ($fields[0] -eq 'file') {
            $digest = Get-DependencyDigest $Manifest $Root $fields[1]
            if ($digest -eq 'unreadable') { return $null }
            $files.Add([ordered]@{ p = $fields[1]; d = $digest })
        }
        elseif ($fields[0] -eq 'dir') { $directories.Add([ordered]@{ p = $fields[1]; d = (Get-DirectoryListingDigest $Manifest $fields[1]) }) }
    }
    if (-not $files.Count) { return $null }
    return [ordered]@{ files = @($files.ToArray()); dirs = @($directories.ToArray()) }
}

function Test-ScopedDepsCurrent($Record, [string]$Root, $Manifest) {
    $deps = Get-RecordField $Record 'deps'
    if (-not (Test-ScopedDepsShape $deps)) { return $false }
    foreach ($item in @(Get-RecordField $deps 'files')) {
        $current = Get-DependencyDigest $Manifest $Root (Get-RecordField $item 'p')
        if ($current -eq 'unreadable' -or $current -ne (Get-RecordField $item 'd')) { return $false }
    }
    foreach ($item in @(Get-RecordField $deps 'dirs')) { if ((Get-DirectoryListingDigest $Manifest (Get-RecordField $item 'p')) -ne (Get-RecordField $item 'd')) { return $false } }
    return $true
}

# The group-level policy: what a group's result depends on beyond the working tree, and when it must run again.
$script:RerunGroups = [ordered]@{
    'android-fex' = 'it drives the connected Android device'
    'android-device' = 'it reads the connected Android device'
    'gpu-production-link' = 'it links the GPU production tree, shared with other builds'
    'build-graph' = 'it reads the state of the build tree'
    'build-run-rebuild' = 'it reads the state of the build tree'
    'build-install' = 'it reads the state of the build tree'
    'git-whitespace' = 'it reads the index and the staged changes, which the tree digest does not'
    'ffmpeg-preflight' = 'it checks the packages of the Linux build host'
    'temp-dirs' = 'it checks the real temporary folders of this computer'
}
$script:InfraGroups = 'validation', 'test-runner', 'scheduler', 'harness-audit', 'mutation-reuse', 'clang-cache', 'progress-reporter', 'feature-coverage', 'package-release', 'build-parity', 'build-parity-selftest',
    'recomplauncher-manifest', 'build-contract', 'ffmpeg-preflight', 'linux-toolchain', 'android-package', 'android-logs'

function Get-GroupCachePolicy([string]$Name, [string]$Scope, $Schedule, [string]$BlockText, [string[]]$ScriptTexts) {
    $text = $BlockText + "`n" + (@($ScriptTexts) -join "`n")
    $envs = New-Object System.Collections.Generic.List[string]
    $envs.Add('python')
    if (@($Schedule.Resources) -contains 'wsl' -or $text -match '(?i)\bwsl(\.exe)?\b|Invoke-Wsl|UbuntuBuild|ub-run') { $envs.Add('wsl') }
    if (@($Schedule.Resources) -contains 'gpu' -or $text -match 'Win32_VideoController|vkEnumerate|vulkaninfo') { $envs.Add('gpu') }
    if ($Schedule.Alone) { $envs.Add('cpu') }
    if (@($Schedule.Resources) -contains 'device') { $envs.Add('device') }
    if ($Name -match '^android-|^mobile-launcher$|^trg-patches$|^pixel-diagnostics$|^pre-rotation$' -or $text -match '(?i)ANDROID_HOME|ANDROID_SDK_ROOT|ANDROID_NDK|JAVA_HOME|\badb\b') { $envs.Add('android') }
    $evidence = $Scope -eq 'build' -or $text -match '(?i)game\\(prepared|extracted)|Get-BuildGameFolders|Find-BuildBootImage|build\\(research\\)?image'
    $rerun = $script:RerunGroups.Contains($Name)
    return [pscustomobject]@{
        Rerun = $rerun; Why = $(if ($rerun) { $script:RerunGroups[$Name] } else { '' })
        Infra = ($script:InfraGroups -contains $Name -or $text -match 'tools[\\/]test\.ps1|_progress\.ps1|_validation|_test_scheduler|_test_cache|_test_history')
        Env = @($envs | Select-Object -Unique); Evidence = [bool]$evidence
        Scoped = ((-not $rerun) -and (Test-ScopedGroup $BlockText $ScriptTexts))
        TimingSensitive = [bool]$Schedule.Alone
    }
}

# What decides how a group passes or fails besides its own script: the helpers of the runner that judge output. A change to one is a new epoch of results.
function Get-RunnerDigest([string]$TestScriptPath, [string[]]$FunctionNames) {
    $parts = New-Object System.Collections.Generic.List[string]
    $ast = [System.Management.Automation.Language.Parser]::ParseFile($TestScriptPath, [ref]$null, [ref]$null)
    foreach ($name in $FunctionNames) {
        $found = $ast.Find({ param($node) $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq $name }, $true)
        $parts.Add($(if ($found) { $found.Extent.Text } else { "missing:$name" }))
    }
    foreach ($helper in '_test_runner.ps1', '_test_cache.ps1') { $parts.Add((Get-FileDigest (Join-Path $PSScriptRoot $helper))) }
    return Get-PartsDigest $parts
}

# When a record was made: seconds since 1970 for the age check, and a text that is no date for the report (a JSON reader turns dates into objects).
function Get-CreatedStamp {
    return [ordered]@{ created = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds(); createdText = ([DateTime]::UtcNow.ToString('yyyy-MM-dd HH:mm', [Globalization.CultureInfo]::InvariantCulture) + ' UTC') }
}
