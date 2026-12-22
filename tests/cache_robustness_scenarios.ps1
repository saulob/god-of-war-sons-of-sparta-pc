# Records of the test cache that are missing, foreign, old, truncated or damaged: each is a miss and never a pass. Prints RESULT|name|True/False
# lines for tests\mutation_reuse_tests.ps1, which runs it in both PowerShell editions and against copies of the cache helpers with an
# unsafe access put back. Works only in its own temporary folder.
param([Parameter(Mandatory)][string]$CacheScript, [Parameter(Mandatory)][string]$Work)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$toolsRoot = Split-Path -Parent (Split-Path -Parent $PSCommandPath)
$work = [IO.Path]::GetFullPath($Work)
if (-not (Test-Path -LiteralPath $work -PathType Container) -or $work.Length -lt 8 -or $work.TrimEnd('\') -eq [IO.Path]::GetFullPath($toolsRoot).TrimEnd('\')) { throw "unsafe work folder: $Work" }
$env:SOS_TEST_CACHE = Join-Path $work 'cache'
$env:SOS_TEST_SESSION = 'earlier-session'
Remove-Item Env:SOS_TEST_CACHE_MODE -ErrorAction SilentlyContinue
. (Join-Path $toolsRoot 'tools\_common.ps1')
. (Join-Path $toolsRoot 'tools\_test_runner.ps1')
. $CacheScript
. (Join-Path $toolsRoot 'tools\_clang_build.ps1')
. (Join-Path $toolsRoot 'tools\_host_test.ps1')

function Report([string]$Name, [scriptblock]$Body) {
    $ok = $false
    try { $ok = [bool](& $Body) } catch { $ok = $false; Write-Output "NOTE|$Name|$($_.Exception.Message)" }
    Write-Output "RESULT|$Name|$ok"
}

$none = [pscustomobject]@{ Rerun = $false; Why = ''; Infra = $false; Env = @(); Evidence = $false; Scoped = $false; TimingSensitive = $false }
$scopedPolicy = [pscustomobject]@{ Rerun = $false; Why = ''; Infra = $false; Env = @(); Evidence = $false; Scoped = $true; TimingSensitive = $false }
$parts = [ordered]@{ runner = 'r'; group = 'g'; tree = 't' }
$manifest = [pscustomobject]@{ Entries = @{ 'src/a.cpp' = 'g:aaa' }; Neutral = @{}; Root = $work }
$scope = [pscustomobject]@{ Key = 'scope-1'; Root = $work; Manifest = $manifest }

function New-Record([string]$Key, [string]$Group = 'g') {
    return [ordered]@{ key = $Key; parts = $parts; group = $Group; session = 'recorded-session'; run = 'run_001'; created = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds(); createdText = '2026-01-01 00:00 UTC'
                       seconds = 1.5; checks = 3; display = @('x'); lines = @('x'); evidence = @(); coverage = @() }
}
function Get-GroupKey([string]$Name) { return Get-TextDigest "group|$Name" }
function Set-GroupEntry([string]$Name, $Body) { return Write-CacheEntry 'groups' (Get-GroupKey $Name) $Body }
function Without($Record, [string]$Field) { $copy = [ordered]@{}; foreach ($key in $Record.Keys) { if ($key -ne $Field) { $copy[$key] = $Record[$key] } }; return $copy }
function Find($Name, $Key, $Policy = $none, $FindScope = $null) { return Find-GroupResult $Name $Key $Policy $parts $FindScope }
function Reset-Cache { Reset-CacheMemo; if (Test-Path -LiteralPath $env:SOS_TEST_CACHE) { Remove-Item -LiteralPath $env:SOS_TEST_CACHE -Recurse -Force } }

Report 'scopeless-record-in-scoped-lookup' {
    Reset-Cache
    $null = Save-GroupRecord 'g' (New-Record 'k1')
    $found = Find 'g' 'k2' $scopedPolicy $scope
    return ($found.Kind -eq '' -and @(Read-GroupRecords 'g').Count -eq 1)
}

Report 'record-without-deps-but-with-scopekey' {
    Reset-Cache
    $record = New-Record 'k1'; $record['scopeKey'] = 'scope-1'
    $null = Set-GroupEntry 'g' ([ordered]@{ group = 'g'; records = @($record) })
    return ((Find 'g' 'k1').Kind -eq '' -and (Find 'g' 'k2' $scopedPolicy $scope).Kind -eq '')
}

Report 'record-without-scopekey-but-with-deps' {
    Reset-Cache
    $record = New-Record 'k1'; $record['deps'] = [ordered]@{ files = @([ordered]@{ p = 'src/a.cpp'; d = 'g:aaa' }); dirs = @() }
    $null = Set-GroupEntry 'g' ([ordered]@{ group = 'g'; records = @($record) })
    return ((Find 'g' 'k2' $scopedPolicy $scope).Kind -eq '' -and @(Read-GroupRecords 'g').Count -eq 0)
}

Report 'invalid-kinds-among-valid-records' {
    Reset-Cache
    $partial = Without (New-Record 'k1') 'display'
    $null = Set-GroupEntry 'g' ([ordered]@{ group = 'g'; records = @($null, 'text', 42, @(1, 2), @{}, [ordered]@{ key = 'k1' }, $partial, (New-Record 'k1' 'other-group'), (New-Record 'k1')) })
    $records = @(Read-GroupRecords 'g')
    $found = Find 'g' 'k1'
    return ($records.Count -eq 1 -and $found.Kind -eq 'cached' -and $found.Record.run -eq 'run_001')
}

Report 'earlier-format-record-without-created-text' {
    Reset-Cache
    $null = Set-GroupEntry 'g' ([ordered]@{ group = 'g'; records = @((Without (New-Record 'k1') 'createdText')) })
    return ((Find 'g' 'k1').Kind -eq '' -and @(Read-GroupRecords 'g').Count -eq 0)
}

Report 'body-without-records' {
    Reset-Cache
    $results = @()
    foreach ($body in @([ordered]@{ group = 'g' }, [ordered]@{ group = 'g'; records = 'text' }, [ordered]@{ group = 'g'; records = $null }, [ordered]@{ group = 'g'; records = 7 })) {
        $null = Set-GroupEntry 'g' $body
        $results += (@(Read-GroupRecords 'g').Count -eq 0 -and (Find 'g' 'k1').Kind -eq '')
    }
    return (@($results | Where-Object { -not $_ }).Count -eq 0)
}

Report 'entry-that-is-not-a-record' {
    Reset-Cache
    $path = Get-CacheEntryPath 'groups' (Get-GroupKey 'g')
    $null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $path)
    $results = @()
    foreach ($json in 'null', '[1,2]', '"text"', '12', '{"schema":1}', '{"schema":1,"kind":"groups","key":"x","epoch":1,"body":null}') {
        [IO.File]::WriteAllText($path, ((Get-TextDigest $json) + "`n" + $json))
        $results += ($null -eq (Read-CacheEntry 'groups' (Get-GroupKey 'g')))
    }
    return (@($results | Where-Object { -not $_ }).Count -eq 0 -and @(Read-GroupRecords 'g').Count -eq 0)
}

Report 'earlier-schema-entry' {
    Reset-Cache
    $null = Set-GroupEntry 'g' ([ordered]@{ group = 'g'; records = @((New-Record 'k1')) })
    $path = Get-CacheEntryPath 'groups' (Get-GroupKey 'g')
    $text = [IO.File]::ReadAllText($path)
    $json = $text.Substring(65) -replace '"schema":1', '"schema":0'
    [IO.File]::WriteAllText($path, ((Get-TextDigest $json) + "`n" + $json))
    return ((Find 'g' 'k1').Kind -eq '' -and -not (Test-Path -LiteralPath $path))
}

Report 'truncated-entry' {
    Reset-Cache
    $null = Set-GroupEntry 'g' ([ordered]@{ group = 'g'; records = @((New-Record 'k1')) })
    $path = Get-CacheEntryPath 'groups' (Get-GroupKey 'g')
    $text = [IO.File]::ReadAllText($path)
    [IO.File]::WriteAllText($path, $text.Substring(0, $text.Length - 40))
    return ((Find 'g' 'k1').Kind -eq '' -and @(Read-GroupRecords 'g').Count -eq 0)
}

Report 'wrong-checksum' {
    Reset-Cache
    $null = Set-GroupEntry 'g' ([ordered]@{ group = 'g'; records = @((New-Record 'k1')) })
    $path = Get-CacheEntryPath 'groups' (Get-GroupKey 'g')
    $text = [IO.File]::ReadAllText($path)
    [IO.File]::WriteAllText($path, ('0' * 64) + $text.Substring(64))
    return ((Find 'g' 'k1').Kind -eq '' -and -not (Test-Path -LiteralPath $path))
}

Report 'valid-record-kept-and-reused' {
    Reset-Cache
    $null = Save-GroupRecord 'g' (New-Record 'k1')
    $first = Find 'g' 'k1'
    $second = Find 'g' 'k1'
    return ($first.Kind -eq 'cached' -and $second.Kind -eq 'cached' -and @(Read-GroupRecords 'g').Count -eq 1)
}

Report 'invalid-record-is-a-miss-then-replaced' {
    Reset-Cache
    $null = Set-GroupEntry 'g' ([ordered]@{ group = 'g'; records = @((Without (New-Record 'k1') 'lines')) })
    $miss = Find 'g' 'k1'
    $saved = Save-GroupRecord 'g' (New-Record 'k1')
    $hit = Find 'g' 'k1'
    return ($miss.Kind -eq '' -and $saved -and $hit.Kind -eq 'cached' -and @(Read-GroupRecords 'g').Count -eq 1)
}

Report 'incomplete-record-is-never-saved' {
    Reset-Cache
    $saved = Save-GroupRecord 'g' (Without (New-Record 'k1') 'createdText')
    return (-not $saved -and (Find 'g' 'k1').Kind -eq '')
}

Report 'fresh-then-normal' {
    Reset-Cache
    $null = Save-GroupRecord 'g' (New-Record 'k1')
    $env:SOS_TEST_CACHE_MODE = 'rerun'
    $fresh = Find 'g' 'k1'
    Remove-Item Env:SOS_TEST_CACHE_MODE
    $normal = Find 'g' 'k1'
    return ($fresh.Kind -eq '' -and $fresh.Reason -match 'Fresh' -and $normal.Kind -eq 'cached')
}

Report 'partly-filled-cache-after-an-interruption' {
    Reset-Cache
    $null = Save-GroupRecord 'done' (New-Record 'k1' 'done')
    $path = Get-CacheEntryPath 'groups' (Get-GroupKey 'interrupted')
    $null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $path)
    [IO.File]::WriteAllText("$path.1234.abcdef12.tmp", 'half a record')
    [IO.File]::WriteAllText($path, ((Get-TextDigest '{"schema":1') + "`n" + '{"schema":1'))
    return ((Find 'done' 'k1').Kind -eq 'cached' -and (Find 'interrupted' 'k1').Kind -eq '' -and @(Read-GroupRecords 'interrupted').Count -eq 0)
}

Report 'entry-being-replaced-is-not-removed' {
    Reset-Cache
    $null = Set-GroupEntry 'g' ([ordered]@{ group = 'g'; records = @((New-Record 'k1')) })
    $path = Get-CacheEntryPath 'groups' (Get-GroupKey 'g')
    $stream = [IO.File]::Open($path, [IO.FileMode]::Open, [IO.FileAccess]::ReadWrite, [IO.FileShare]::Delete)
    try { $during = Read-CacheEntry 'groups' (Get-GroupKey 'g') } finally { $stream.Dispose() }
    return ($null -eq $during -and (Test-Path -LiteralPath $path) -and (Find 'g' 'k1').Kind -eq 'cached')
}

$depsRoot = Join-Path $work 'repo'
$null = New-Item -ItemType Directory -Force -Path (Join-Path $depsRoot 'src')
[IO.File]::WriteAllText((Join-Path $depsRoot 'src\ignored.h'), 'one')
$ignoredDigest = 's:' + (Get-FileDigest (Join-Path $depsRoot 'src\ignored.h'))
$depsManifest = [pscustomobject]@{ Entries = @{ 'src/a.cpp' = 'g:aaa'; 'inc/x.h' = 'g:bbb' } }
function New-ScopedRecord($Files, $Dirs = @()) {
    $record = New-Record 'k1'
    $record['scopeKey'] = 'scope-1'
    $record['deps'] = [ordered]@{ files = @($Files); dirs = @($Dirs) }
    return $record
}
function Test-Current($Record) { return Test-ScopedDepsCurrent $Record $depsRoot $depsManifest }

Report 'dependencies-current-changed-or-removed' {
    $files = @([ordered]@{ p = 'src/a.cpp'; d = 'g:aaa' }, [ordered]@{ p = 'src/ignored.h'; d = $ignoredDigest })
    $dirs = @([ordered]@{ p = 'inc'; d = (Get-DirectoryListingDigest $depsManifest 'inc') })
    $current = Test-Current (New-ScopedRecord $files $dirs)
    $changed = Test-Current (New-ScopedRecord @([ordered]@{ p = 'src/a.cpp'; d = 'g:other' }))
    $removed = Test-Current (New-ScopedRecord @([ordered]@{ p = 'src/gone.h'; d = $ignoredDigest }))
    $listing = Test-Current (New-ScopedRecord $files @([ordered]@{ p = 'inc'; d = 'stale' }))
    return ($current -and -not $changed -and -not $removed -and -not $listing)
}

Report 'malformed-dependencies-are-stale' {
    $bad = @(
        $null, 'text', @(), [ordered]@{ files = @() ; dirs = @() }, [ordered]@{ files = @('x'); dirs = @() }, [ordered]@{ files = @([ordered]@{ p = 'src/a.cpp' }); dirs = @() },
        [ordered]@{ files = @([ordered]@{ d = 'g:aaa' }); dirs = @() }, [ordered]@{ files = @([ordered]@{ p = 'src/a.cpp'; d = 'g:aaa' }) }, [ordered]@{ dirs = @() })
    $results = @()
    foreach ($deps in $bad) {
        $record = New-Record 'k1'; $record['scopeKey'] = 'scope-1'; $record['deps'] = $deps
        $results += (-not (Test-Current $record))
    }
    return (@($results | Where-Object { -not $_ }).Count -eq 0)
}

Report 'unreadable-dependency-is-never-current' {
    $locked = Join-Path $depsRoot 'src\locked.h'
    [IO.File]::WriteAllText($locked, 'locked')
    $stream = [IO.File]::Open($locked, [IO.FileMode]::Open, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    try {
        Reset-CacheMemo
        $record = New-ScopedRecord @([ordered]@{ p = 'src/locked.h'; d = 'unreadable' })
        $current = Test-Current $record
    } finally { $stream.Dispose() }
    return (-not $current)
}

Report 'artifact-meta-and-corruption' {
    Reset-Cache
    $source = Join-Path $work 'object.o'
    [IO.File]::WriteAllText($source, 'compiled object')
    $meta = Save-CacheArtifact 'object-one' $source
    $target = Join-Path $work 'restored.o'
    $restored = Restore-CacheArtifact 'object-one' $meta $target
    $badMetas = @($null, 'text', [pscustomobject]@{}, [pscustomobject]@{ Length = 1 }, [pscustomobject]@{ Sha256 = 'unreadable'; Length = 15 }, [pscustomobject]@{ Sha256 = ('0' * 64); Length = -1 })
    $refused = @($badMetas | ForEach-Object { Restore-CacheArtifact 'object-one' $_ (Join-Path $work 'never.o') } | Where-Object { $_ }).Count -eq 0
    $stored = (Get-CacheEntryPath 'artifacts' 'object-one') -replace '\.json$', '.bin'
    $kept = Test-Path -LiteralPath $stored -PathType Leaf
    [IO.File]::WriteAllText($stored, 'corrupted bytes!')
    $corrupt = Restore-CacheArtifact 'object-one' $meta (Join-Path $work 'corrupt.o')
    return ($meta -and $restored -and $kept -and (Test-DigestValue $meta.Sha256) -and $refused -and -not $corrupt -and -not (Test-Path -LiteralPath $stored) -and -not (Test-Path -LiteralPath (Join-Path $work 'never.o')))
}

Report 'object-entry-bodies' {
    $meta = [pscustomobject]@{ Sha256 = ('a' * 64); Length = 3 }
    $dep = [pscustomobject]@{ p = '<R0>/a.h'; d = ('b' * 64); r = 'a.h'; w = -1; s = $false }
    $good = [pscustomobject]@{ deps = @($dep); meta = $meta; independentOf = @() }
    $bodies = @($null, 'text', [pscustomobject]@{}, [pscustomobject]@{ meta = $meta }, [pscustomobject]@{ deps = @($dep); independentOf = @() })
    $rejected = @($bodies | ForEach-Object { Test-UnitEntryBody $_ } | Where-Object { $_ }).Count -eq 0
    $single = [pscustomobject]@{ deps = $dep; meta = $meta; independentOf = 'a' }
    $roots = @($depsRoot)
    $malformed = -not (Test-UnitDependencies @('x') $roots @() '') -and -not (Test-UnitDependencies @($null) $roots @() '')
    return ((Test-UnitEntryBody $good) -and (Test-UnitEntryBody $single) -and $rejected -and $malformed)
}

Report 'unit-dependency-items' {
    $roots = @($depsRoot)
    $header = Join-Path $depsRoot 'src\unit.h'
    [IO.File]::WriteAllText($header, 'header')
    $digest = Get-FileDigest $header
    $good = [pscustomobject]@{ p = '<R0>/src/unit.h'; d = $digest; r = 'unit.h'; w = -1; s = $false }
    $without = foreach ($field in 'p', 'd', 'r', 'w', 's') { $copy = [ordered]@{}; foreach ($property in $good.PSObject.Properties) { if ($property.Name -ne $field) { $copy[$property.Name] = $property.Value } }; [pscustomobject]$copy }
    $broken = @($without | ForEach-Object { Test-UnitDependencies @($_) $roots @() '' } | Where-Object { $_ }).Count -eq 0
    $unreadable = -not (Test-UnitDependencies @([pscustomobject]@{ p = '<R0>/src/unit.h'; d = 'unreadable'; r = 'unit.h'; w = -1; s = $false }) $roots @() '')
    return ((Test-UnitDependencies @($good) $roots @() '') -and $broken -and $unreadable -and -not (Test-UnitDependencies @($null) $roots @() ''))
}

Report 'host-ready-marks' {
    $folder = Join-Path $work 'ready'
    $null = New-Item -ItemType Directory -Force -Path $folder
    $sha = 'c' * 64
    $cases = [ordered]@{
        'whole baseline' = @{ Json = "{`"exeSha`":`"$sha`",`"externalPaths`":[`"C:\\x.h`"],`"externals`":`"e`",`"files`":`"f`"}"; Baseline = $true; Valid = $true }
        'whole mutation' = @{ Json = "{`"exeSha`":`"$sha`",`"externals`":`"e`",`"files`":`"f`"}"; Baseline = $false; Valid = $true }
        'no exeSha' = @{ Json = '{"externals":"e","files":"f"}'; Baseline = $false; Valid = $false }
        'no files' = @{ Json = "{`"exeSha`":`"$sha`",`"externals`":`"e`"}"; Baseline = $false; Valid = $false }
        'no external paths' = @{ Json = "{`"exeSha`":`"$sha`",`"externals`":`"e`",`"files`":`"f`"}"; Baseline = $true; Valid = $false }
        'unreadable program digest' = @{ Json = '{"exeSha":"unreadable","externals":"e","files":"f"}'; Baseline = $false; Valid = $false }
        'not an object' = @{ Json = '[1,2]'; Baseline = $false; Valid = $false }
        'null' = @{ Json = 'null'; Baseline = $false; Valid = $false }
        'truncated' = @{ Json = '{"exeSha":'; Baseline = $false; Valid = $false }
    }
    $wrong = @()
    foreach ($name in $cases.Keys) {
        [IO.File]::WriteAllText((Join-Path $folder '.ready'), $cases[$name].Json)
        $ready = if ($cases[$name].Baseline) { Read-HostReady $folder -Baseline } else { Read-HostReady $folder }
        if ([bool]$ready -ne $cases[$name].Valid) { $wrong += $name }
    }
    if ($wrong.Count) { Write-Output "NOTE|host-ready-marks|wrong: $($wrong -join ', ')" }
    return ($wrong.Count -eq 0)
}
