. (Join-Path $PSScriptRoot '_common.ps1')

$script:checks = 0
$script:failures = 0
function Check([bool]$Condition, [string]$What) {
    $script:checks++
    if (-not $Condition) { $script:failures++; Write-Host "  [fail] $What" }
}
function Refused([scriptblock]$Action) {
    try { & $Action; return $false } catch { return $true }
}
function Get-BaseEntries {
    return @(Get-ChildItem -LiteralPath (Get-SosTestTempBase) -Force -Filter 'sos_*' | ForEach-Object Name | Sort-Object)
}

$before = Get-BaseEntries
$originalTmp = [Environment]::GetEnvironmentVariable('TMP', 'Process')
$originalTemp = [Environment]::GetEnvironmentVariable('TEMP', 'Process')
$base = Get-SosTestTempBase
Check (-not (Test-SosRepositoryOverlap $base)) 'the temporary base is outside the repository'

Invoke-SosIsolatedTemp 'temp_dirs' {
    param($owned)
    Check ((Get-SosTestTempBase) -eq $owned) 'TMP and TEMP point at the owned directory inside the isolation'
    Check ((Split-Path -Parent $owned) -eq $base) 'the owned directory was created directly in the captured base'

    $nested = New-SosTestDirectory 'nested'
    Set-Content -LiteralPath (Join-Path $nested 'file.txt') -Value 'x'
    [Environment]::SetEnvironmentVariable('TMP', $originalTmp, 'Process')
    [Environment]::SetEnvironmentVariable('TEMP', $originalTemp, 'Process')
    Remove-SosTestDirectory $nested
    Check (-not (Test-Path -LiteralPath $nested)) 'cleanup uses the captured base after TMP and TEMP were restored'
    [Environment]::SetEnvironmentVariable('TMP', $owned, 'Process')
    [Environment]::SetEnvironmentVariable('TEMP', $owned, 'Process')

    $short = New-SosTestDirectory 'short_env'
    [Environment]::SetEnvironmentVariable('TMP', 'C:\', 'Process')
    Remove-SosTestDirectory $short
    Check (-not (Test-Path -LiteralPath $short)) 'cleanup ignores a TMP that changed to an unrelated directory'
    [Environment]::SetEnvironmentVariable('TMP', $owned, 'Process')

    $kept = New-SosTestDirectory 'kept'
    $sub = New-Item -ItemType Directory -Path (Join-Path $kept 'sub')
    Check (Refused { Remove-SosTestDirectory $kept }) 'a subdirectory is refused without -AllowSubdirectories'
    Check (Test-Path -LiteralPath $sub.FullName) 'a refused cleanup deletes nothing'
    $junction = Join-Path $kept 'link'
    $target = New-SosTestDirectory 'junction_target'
    Set-Content -LiteralPath (Join-Path $target 'keep.txt') -Value 'keep'
    New-Item -ItemType Junction -Path $junction -Target $target | Out-Null
    Check (Refused { Remove-SosTestDirectory $kept -AllowSubdirectories }) 'a reparse point inside a test directory is refused'
    Check (Test-Path -LiteralPath (Join-Path $target 'keep.txt')) 'the junction target is untouched'
    [IO.Directory]::Delete($junction)
    Remove-SosTestDirectory $kept -AllowSubdirectories
    Remove-SosTestDirectory $target
    Check (-not (Test-Path -LiteralPath $kept)) 'a nested tree is removed with -AllowSubdirectories'

    $foreign = Join-Path $owned ('sos_foreign_test_' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $foreign | Out-Null
    Check (Refused { Remove-SosTestDirectory $foreign }) 'a well-named directory this run did not create is refused'
    Check (Test-Path -LiteralPath $foreign) 'the foreign directory is untouched'
    [IO.Directory]::Delete($foreign)

    $repoParent = Split-Path -Parent $script:RepoRoot
    foreach ($bad in @('', '.', '..', 'relative\path', "$owned\..", "$owned\.", $script:RepoRoot, $repoParent,
                       (Join-Path $script:RepoRoot '.git'), (Join-Path $script:RepoRoot '.claude'), $base,
                       [IO.Path]::GetPathRoot($owned))) {
        Check (Refused { Remove-SosTestDirectory $bad }) "cleanup refuses '$bad'"
    }
    Check (Test-Path -LiteralPath (Join-Path $script:RepoRoot '.git')) 'the repository is intact'

    $residue = $null
    try {
        Invoke-SosIsolatedTemp 'residue' {
            param($inner)
            Set-Content -LiteralPath (Join-Path $inner 'left.txt') -Value 'x'
            $script:residueDir = $inner
        }
    } catch { $residue = $_.Exception.Message }
    Check ($residue -like 'test residue left in*') 'residue inside an isolation stops the run'
    Check (Test-Path -LiteralPath (Join-Path $script:residueDir 'left.txt')) 'residue is reported, never deleted'
    Check ((Get-SosTestTempBase) -eq $owned) 'the inner isolation restored the outer TMP and TEMP'
    Remove-SosTestDirectory $script:residueDir
}

Check ([Environment]::GetEnvironmentVariable('TMP', 'Process') -eq $originalTmp) 'TMP is restored'
Check ([Environment]::GetEnvironmentVariable('TEMP', 'Process') -eq $originalTemp) 'TEMP is restored'
$after = Get-BaseEntries
Check ((@($before) -join '|') -eq (@($after) -join '|')) 'no directory was added to or removed from the temporary base'

if ($script:failures) {
    Write-Host "FAIL: $($script:failures) of $($script:checks) temporary-directory checks failed"
    exit 1
}
Write-Host "Temporary directories: $($script:checks) checks passed"
