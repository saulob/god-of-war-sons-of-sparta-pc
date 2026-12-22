. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_test_links.ps1')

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
    Use-SosTestJunction $junction $target {
        Check (Refused { Remove-SosTestDirectory $kept -AllowSubdirectories }) 'a reparse point inside a test directory is refused'
        Check (Test-Path -LiteralPath (Join-Path $target 'keep.txt')) 'the junction target is untouched'
    }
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

    $savedAttempts = $script:SosRemoveAttempts
    $savedDelay = $script:SosRemoveDelayMilliseconds
    try {
        $locked = New-SosTestDirectory 'locked'
        $lockedFile = Join-Path $locked 'held.exe'
        [IO.File]::WriteAllText($lockedFile, 'x')
        $script:SosRemoveAttempts = 3
        $script:SosRemoveDelayMilliseconds = 20
        $hold = [IO.File]::Open($lockedFile, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::None)
        $refusal = $null
        try { Remove-SosTestDirectory $locked } catch { $refusal = $_.Exception.Message }
        $hold.Dispose()
        Check ($refusal -like "could not remove '*held.exe' after 3 attempt(s)*left in place*") 'a file that stays locked stops the run naming its path and the error'
        Check ((Test-Path -LiteralPath $lockedFile) -and (Test-Path -LiteralPath $locked)) 'a locked file and its directory are left in place'
        Remove-SosTestDirectory $locked
        Check (-not (Test-Path -LiteralPath $locked)) 'the directory is removed once the file is free'

        $released = New-SosTestDirectory 'released'
        $releasedFile = Join-Path $released 'held.exe'
        [IO.File]::WriteAllText($releasedFile, 'x')
        $script:SosRemoveAttempts = 40
        $script:SosRemoveDelayMilliseconds = 100
        $shell = (Get-Process -Id $PID).Path
        $info = New-Object System.Diagnostics.ProcessStartInfo($shell)
        $holdScript = "`$s = [IO.File]::Open('" + $releasedFile.Replace("'", "''") + "', 3, 1, 0); [Console]::Out.WriteLine('held'); Start-Sleep -Milliseconds 1200; `$s.Dispose()"
        $info.Arguments = '-NoProfile -NonInteractive -EncodedCommand ' + [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($holdScript))
        $info.UseShellExecute = $false
        $info.RedirectStandardOutput = $true
        $info.CreateNoWindow = $true
        $holder = [System.Diagnostics.Process]::Start($info)
        try {
            $line = $holder.StandardOutput.ReadLine()
            Check ($line -eq 'held') 'the helper process holds the file'
            $freed = $null
            try { Remove-SosTestDirectory $released } catch { $freed = $_.Exception.Message }
            Check ($null -eq $freed -and -not (Test-Path -LiteralPath $released)) "a file released a moment later is removed after a bounded retry ($freed)"
        } finally {
            if (-not $holder.WaitForExit(15000)) { $holder.Kill() }
            $holder.Dispose()
        }

        $readOnly = New-SosTestDirectory 'readonly'
        $readOnlyFile = Join-Path $readOnly 'locked.txt'
        [IO.File]::WriteAllText($readOnlyFile, 'x')
        [IO.File]::SetAttributes($readOnlyFile, [IO.FileAttributes]::ReadOnly)
        $script:SosRemoveAttempts = 5
        $script:SosRemoveDelayMilliseconds = 500
        $clock = [Diagnostics.Stopwatch]::StartNew()
        $readOnlyRefusal = $null
        try { Remove-SosTestDirectory $readOnly } catch { $readOnlyRefusal = $_.Exception.Message }
        Check ($readOnlyRefusal -like "*after 1 attempt(s)*" -and $clock.Elapsed.TotalSeconds -lt 1.5) 'a read-only file is not retried: it is not transient'
        Remove-SosTestDirectory $readOnly -ClearReadOnly
        Check (-not (Test-Path -LiteralPath $readOnly)) '-ClearReadOnly still removes it'
    } finally {
        $script:SosRemoveAttempts = $savedAttempts
        $script:SosRemoveDelayMilliseconds = $savedDelay
    }

    # Ownership follows the registry of this process, whatever loads the helpers again, and never crosses a process boundary.
    function Import-CommonAgain {
        . (Join-Path $PSScriptRoot '_common.ps1')
        . (Join-Path $PSScriptRoot '_mutation.ps1')
        . (Join-Path $PSScriptRoot '_test_cache.ps1')
    }
    $reloaded = New-SosTestDirectory 'reloaded'
    Set-Content -LiteralPath (Join-Path $reloaded 'a.txt') -Value 'x'
    Import-CommonAgain
    . (Join-Path $PSScriptRoot '_common.ps1')
    $viaFunction = New-SosTestDirectory 'via_function'
    Remove-SosTestDirectory $reloaded
    Check (-not (Test-Path -LiteralPath $reloaded)) 'loading the helpers again, the way the host runner does, keeps the directories already owned'
    Remove-SosTestDirectory $viaFunction
    Check (-not (Test-Path -LiteralPath $viaFunction)) 'a directory created after the helpers were loaded again is owned as well'

    $outer = New-SosTestDirectory 'outer'
    $innerSeen = $null
    Invoke-SosIsolatedTemp 'inner' {
        param($inner)
        Import-CommonAgain
        $deep = New-SosTestDirectory 'deep'
        Set-Content -LiteralPath (Join-Path $deep 'a.txt') -Value 'x'
        Import-CommonAgain
        Remove-SosTestDirectory $deep
        $script:innerSeen = (Split-Path -Parent $deep) -eq $inner
    }
    Check ($script:innerSeen -and (Test-Path -LiteralPath $outer)) 'a directory nested in an isolation is created, owned and removed there, and the outer one is untouched'
    Remove-SosTestDirectory $outer

    $shellPath = (Get-Process -Id $PID).Path
    $commonPath = Join-Path $PSScriptRoot '_common.ps1'
    function Start-ChildShell([string]$Body) {
        $text = ". '" + $commonPath.Replace("'", "''") + "'`n" + $Body
        $info = New-Object System.Diagnostics.ProcessStartInfo($shellPath)
        $info.Arguments = '-NoProfile -NonInteractive -EncodedCommand ' + [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($text))
        $info.UseShellExecute = $false
        $info.RedirectStandardOutput = $true
        $info.RedirectStandardError = $true
        $info.CreateNoWindow = $true
        $process = [System.Diagnostics.Process]::Start($info)
        $null = $process.StandardError.ReadToEndAsync()
        return $process
    }
    function Wait-ChildShell($Process, [int]$Seconds = 90) {
        $output = $Process.StandardOutput.ReadToEndAsync()
        if (-not $Process.WaitForExit($Seconds * 1000)) { $Process.Kill(); $Process.WaitForExit() }
        return [pscustomobject]@{ Code = $Process.ExitCode; Text = $output.Result }
    }

    $parentOwned = New-SosTestDirectory 'parent_owned'
    Set-Content -LiteralPath (Join-Path $parentOwned 'keep.txt') -Value 'keep'
    $crossBody = @'
$mine = New-SosTestDirectory 'child_own'
Set-Content -LiteralPath (Join-Path $mine 'a.txt') -Value 'x'
$refusal = ''
try { Remove-SosTestDirectory '__PARENT__' -AllowSubdirectories } catch { $refusal = $_.Exception.Message }
Write-Output ('refusal=' + $refusal)
Remove-SosTestDirectory $mine
Write-Output ('removed=' + (-not (Test-Path -LiteralPath $mine)))
'@.Replace('__PARENT__', $parentOwned.Replace("'", "''"))
    $cross = Wait-ChildShell (Start-ChildShell $crossBody)
    Check ($cross.Code -eq 0 -and $cross.Text -match 'refusal=refusing to remove a directory this run did not create' -and $cross.Text -match 'removed=True') 'a child process owns what it created, removes it, and refuses a directory of its parent'
    Check (Test-Path -LiteralPath (Join-Path $parentOwned 'keep.txt')) 'the directory of the parent is untouched by the child'

    $siblingOther = Join-Path $owned ('sos_other_test_' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $siblingOther | Out-Null
    Set-Content -LiteralPath (Join-Path $siblingOther 'session.txt') -Value 'another session'
    $parallelBody = @'
$mine = New-SosTestDirectory 'child_parallel'
New-Item -ItemType Directory -Path (Join-Path $mine 'sub\deep') | Out-Null
Set-Content -LiteralPath (Join-Path $mine 'sub\deep\a.txt') -Value 'x'
Start-Sleep -Milliseconds 400
Remove-SosTestDirectory $mine -AllowSubdirectories
Write-Output ('removed=' + (-not (Test-Path -LiteralPath $mine)))
'@
    $children = @(1..3 | ForEach-Object { Start-ChildShell $parallelBody })
    $results = @($children | ForEach-Object { Wait-ChildShell $_ })
    Check (@($results | Where-Object { $_.Code -eq 0 -and $_.Text -match 'removed=True' }).Count -eq 3) 'three processes creating and removing their own directories at once all succeed'
    Check (@(Get-ChildItem -LiteralPath $owned -Directory -Filter 'sos_child_parallel_test_*').Count -eq 0) 'and none of them leaves anything'
    Check ((Test-Path -LiteralPath (Join-Path $siblingOther 'session.txt')) -and (Test-Path -LiteralPath (Join-Path $parentOwned 'keep.txt'))) 'directories of other owners beside them are untouched'

    $cancelBody = @'
$mine = New-SosTestDirectory 'child_cancel'
Set-Content -LiteralPath (Join-Path $mine 'a.txt') -Value 'x'
Write-Output ('created=' + $mine)
[Console]::Out.Flush()
Start-Sleep -Seconds 60
'@
    $canceled = Start-ChildShell $cancelBody
    $createdLine = $canceled.StandardOutput.ReadLine()
    $left = if ($createdLine -like 'created=*') { $createdLine.Substring(8) } else { '' }
    $canceled.Kill()
    $canceled.WaitForExit()
    Check ($left -and (Test-Path -LiteralPath (Join-Path $left 'a.txt'))) 'a process stopped before its cleanup leaves its directory behind'
    if ($left) {
        Check (Refused { Remove-SosTestDirectory $left -AllowSubdirectories }) 'the directory of a stopped process is refused by another process, never deleted by prefix'
        Check (Test-Path -LiteralPath (Join-Path $left 'a.txt')) 'and it is reported as left in place'
        $stillResidue = $null
        try { Invoke-SosIsolatedTemp 'cancel_check' { param($inner) $script:cancelInner = $inner; Copy-Item -LiteralPath $left -Destination $inner -Recurse } } catch { $stillResidue = $_.Exception.Message }
        Check ($stillResidue -like 'test residue left in*') 'a run that finds such residue in its isolation stops'
        Remove-SosTestDirectory $script:cancelInner -AllowSubdirectories
        [IO.File]::Delete((Join-Path $left 'a.txt'))
        [IO.Directory]::Delete($left)
    }

    $failBody = @'
$ErrorActionPreference = 'Stop'
$mine = New-SosTestDirectory 'child_fail'
Write-Output ('created=' + $mine)
try { Set-Content -LiteralPath (Join-Path $mine 'broken.cpp') -Value 'int'; throw 'compile failed' } finally { Remove-SosTestDirectory $mine }
'@
    $failed = Wait-ChildShell (Start-ChildShell $failBody)
    $failedPath = if ($failed.Text -match 'created=([^\r\n]+)') { $Matches[1] } else { '' }
    Check ($failed.Code -ne 0 -and $failedPath -and -not (Test-Path -LiteralPath $failedPath)) 'a failing step still removes its directory and the process still fails'

    $failedHere = New-SosTestDirectory 'failing_step'
    $failureText = $null
    try { try { Set-Content -LiteralPath (Join-Path $failedHere 'x.cpp') -Value 'int'; throw 'compile failed' } finally { Remove-SosTestDirectory $failedHere } } catch { $failureText = $_.Exception.Message }
    Check ($failureText -eq 'compile failed' -and -not (Test-Path -LiteralPath $failedHere)) 'cleanup in a finally does not hide the failure of the step'

    $linked = New-SosTestDirectory 'linked'
    $external = New-SosTestDirectory 'external_target'
    Set-Content -LiteralPath (Join-Path $external 'keep.txt') -Value 'keep'
    [IO.Directory]::Delete($linked)
    Use-SosTestJunction $linked $external {
        Check (Refused { Remove-SosTestDirectory $linked -AllowSubdirectories }) 'an owned directory replaced by a junction is refused'
        Check (Test-Path -LiteralPath (Join-Path $external 'keep.txt')) 'and what the junction points to is untouched'
    }
    [void]$script:SosTestDirectories.Remove($linked)
    Remove-SosTestDirectory $external -AllowSubdirectories
    $viaLink = New-SosTestDirectory 'via_link'
    $linkRoot = Join-Path $owned 'link_root'
    Use-SosTestJunction $linkRoot $viaLink {
        Check (Refused { Remove-SosTestDirectory (Join-Path $linkRoot '.') }) 'a path that goes through a junction is refused'
    }
    Remove-SosTestDirectory $viaLink

    $genericPrefix = Join-Path $owned ('sos_generic_test_' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $genericPrefix | Out-Null
    Set-Content -LiteralPath (Join-Path $genericPrefix 'a.txt') -Value 'x'
    Check ((Refused { Remove-SosTestDirectory $genericPrefix -AllowSubdirectories }) -and (Test-Path -LiteralPath (Join-Path $genericPrefix 'a.txt'))) 'a directory that only matches the naming pattern is refused'
    [IO.File]::Delete((Join-Path $genericPrefix 'a.txt'))
    [IO.Directory]::Delete($genericPrefix)

    $built = New-SosTestDirectory 'built'
    $objects = Join-Path $built 'units_program'
    New-Item -ItemType Directory -Path $objects | Out-Null
    Check (Register-SosTestArtifactDirectory $objects) 'the object folder of a helper inside an owned directory is registered'
    foreach ($name in '1_main.o', '1_main.o.d', '2_util.o') { Set-Content -LiteralPath (Join-Path $objects $name) -Value 'x' }
    foreach ($name in 'program.exe', 'mutation1.c', 'mutation1.o', 'mutation1.o.d') { Set-Content -LiteralPath (Join-Path $built $name) -Value 'x' }
    Remove-SosTestDirectory $built
    Check (-not (Test-Path -LiteralPath $built)) 'a directory holding its registered object folder is removed without -AllowSubdirectories'

    $strict = New-SosTestDirectory 'strict'
    $other = Join-Path $strict 'units_other'
    New-Item -ItemType Directory -Path $other | Out-Null
    Set-Content -LiteralPath (Join-Path $other '1_a.o') -Value 'x'
    Check ((Refused { Remove-SosTestDirectory $strict }) -and (Test-Path -LiteralPath (Join-Path $other '1_a.o'))) 'an object-like folder nobody registered is refused and left in place'
    Check (-not (Register-SosTestArtifactDirectory (Join-Path $strict 'missing')) -and -not (Register-SosTestArtifactDirectory $strict)) 'a missing folder and a folder not named units_* are not registered'
    Check (Register-SosTestArtifactDirectory $other) 'the same folder is accepted once it is registered'
    Set-Content -LiteralPath (Join-Path $other 'notes.txt') -Value 'x'
    Check ((Refused { Remove-SosTestDirectory $strict }) -and (Test-Path -LiteralPath (Join-Path $other 'notes.txt'))) 'a file that is not an object or its dependency list is refused inside a registered folder'
    [IO.File]::Delete((Join-Path $other 'notes.txt'))
    New-Item -ItemType Directory -Path (Join-Path $other 'deeper') | Out-Null
    Check ((Refused { Remove-SosTestDirectory $strict }) -and (Test-Path -LiteralPath (Join-Path $other 'deeper'))) 'a subfolder of a registered folder is refused'
    [IO.Directory]::Delete((Join-Path $other 'deeper'))
    Remove-SosTestDirectory $strict
    Check (-not (Test-Path -LiteralPath $strict)) 'the folder is removed once only registered content is left'

    $outside = Join-Path $base ('units_outside_' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $outside | Out-Null
    Check (-not (Register-SosTestArtifactDirectory $outside)) 'a folder outside every owned directory is not registered'
    [IO.Directory]::Delete($outside)

    $linked = New-SosTestDirectory 'linked'
    $target = New-SosTestDirectory 'link_target'
    Set-Content -LiteralPath (Join-Path $target 'keep.o') -Value 'x'
    Use-SosTestJunction (Join-Path $linked 'units_link') $target {
        Check (-not (Register-SosTestArtifactDirectory (Join-Path $linked 'units_link'))) 'a junction named units_* is not registered'
        Check ((Refused { Remove-SosTestDirectory $linked -AllowSubdirectories }) -and (Test-Path -LiteralPath (Join-Path $target 'keep.o'))) 'a junction in place of an object folder is refused and its target is untouched'
    }
    Remove-SosTestDirectory $linked
    Remove-SosTestDirectory $target

    $toolsRoot = $PSScriptRoot
    $migrated = @(Get-ChildItem -LiteralPath $toolsRoot -Filter 'test_*.ps1' -File | Where-Object { [IO.File]::ReadAllText($_.FullName) -match 'Invoke-ClangBuild|Invoke-HostMutationTest' } | Where-Object { $_.Name -ne 'test_clang_cache.ps1' })
    Check ($migrated.Count -ge 24) "every harness built through the shared compile helpers is inventoried ($($migrated.Count))"
    $cleanups = @{}
    foreach ($file in $migrated) {
        $tree = [Management.Automation.Language.Parser]::ParseFile($file.FullName, [ref]$null, [ref]$null)
        $calls = @($tree.FindAll({ param($node) $node -is [Management.Automation.Language.CommandAst] }, $true))
        $removals = @($calls | Where-Object { $_.GetCommandName() -eq 'Remove-SosTestDirectory' })
        $kind = if ($removals.Count -and @($removals | Where-Object { $_.Extent.Text -notmatch '-AllowSubdirectories' }).Count) { 'owned, object folders registered' }
                elseif ($removals.Count) { 'owned, any subfolder' }
                elseif (@($calls | Where-Object { $_.GetCommandName() -eq 'Remove-Item' -and $_.Extent.Text -match '-Recurse' }).Count) { 'own folder, recursive removal' }
                elseif ([IO.File]::ReadAllText($file.FullName) -notmatch 'Invoke-ClangBuild') { 'shared runner' }
                else { 'unclassified' }
        $cleanups[$file.Name] = $kind
    }
    $registeredOnly = @($cleanups.Keys | Where-Object { $cleanups[$_] -eq 'owned, object folders registered' })
    Check (@($cleanups.Keys | Where-Object { $cleanups[$_] -eq 'unclassified' }).Count -eq 0) "every inventoried harness removes what it builds in a way the cleanup contract knows ($((@($cleanups.Keys | Where-Object { $cleanups[$_] -eq 'unclassified' })) -join ', '))"
    $clangSource = [IO.File]::ReadAllText((Join-Path $toolsRoot '_clang_build.ps1'))
    Check ($registeredOnly.Count -eq 0 -or $clangSource -match 'Register-SosTestArtifactDirectory \$work') 'a harness that removes its folder without -AllowSubdirectories gets its object folders registered by the shared helper'
    Check ([IO.File]::ReadAllText((Join-Path $toolsRoot '_mutation.ps1')) -match "_clang_build\.ps1") 'the compile helper is loaded with the mutation helpers every migrated harness loads'

    # An owned directory that is gone is no error, once; a path this run never owned, or one whose parent cannot be read, is refused.
    $gone = New-SosTestDirectory 'gone'
    [IO.Directory]::Delete($gone)
    Remove-SosTestDirectory $gone -AllowSubdirectories
    Remove-SosTestDirectory $gone -AllowSubdirectories
    Check (-not (Test-Path -LiteralPath $gone)) 'an owned directory that is gone is removed from the registry without error, also a second time'
    $ghost = Join-Path $owned ('sos_ghost_test_' + [guid]::NewGuid().ToString('N'))
    Check (Refused { Remove-SosTestDirectory $ghost -AllowSubdirectories }) 'a missing directory this run never owned is refused'
    $orphan = Join-Path (Join-Path $owned 'no_such_parent') ('sos_orphan_test_' + [guid]::NewGuid().ToString('N'))
    $script:SosTestDirectories[$orphan] = $owned
    Check (Refused { Remove-SosTestDirectory $orphan -AllowSubdirectories }) 'a registered path whose parent cannot be resolved is refused, not taken for absent'
    [void]$script:SosTestDirectories.Remove($orphan)
    $elsewhere = New-SosTestDirectory 'elsewhere'
    $moved = Join-Path $elsewhere ('sos_moved_test_' + [guid]::NewGuid().ToString('N'))
    $script:SosTestDirectories[$moved] = $owned
    Check (Refused { Remove-SosTestDirectory $moved -AllowSubdirectories }) 'a registered path outside its recorded base is refused'
    [void]$script:SosTestDirectories.Remove($moved)
    Remove-SosTestDirectory $elsewhere
    foreach ($bad in '', 'relative\path', '.', '..', (Join-Path $owned '..'), [IO.Path]::GetPathRoot($owned)) {
        Check (Refused { Remove-SosTestDirectory $bad -AllowSubdirectories }) "a missing or unsafe path is refused: '$bad'"
    }

    # A directory another process of this run created for a worker: taken over only when empty, in this base, with the test name.
    $handed = Join-Path $owned ('sos_handed_test_' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $handed | Out-Null
    Set-Content -LiteralPath (Join-Path $handed 'a.txt') -Value 'x'
    Check ((Refused { Use-SosTestDirectory $handed }) -and -not $script:SosTestDirectories.ContainsKey($handed)) 'a directory with contents is not taken over'
    Remove-Item -LiteralPath (Join-Path $handed 'a.txt')
    Check ((Refused { Use-SosTestDirectory (Join-Path $owned 'plain') }) -and (Refused { Use-SosTestDirectory $owned }) -and (Refused { Use-SosTestDirectory $script:RepoRoot })) 'a missing, wrongly named or foreign directory is not taken over'
    $taken = Use-SosTestDirectory $handed
    Check ($script:SosTestDirectories.ContainsKey($taken)) 'an empty directory of this base with the test name is taken over'
    Remove-SosTestDirectory $taken
    $existing = Join-Path $owned ('sos_existing_test_' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $existing | Out-Null
    Invoke-SosIsolatedTemp 'unused' { param($inner) $script:handedSeen = $inner; Set-Content -LiteralPath (Join-Path $inner 'x.txt') -Value 'x'; Remove-SosTestDirectory $script:SosIsolatedTempCurrent -AllowSubdirectories -ClearReadOnly } $existing
    Check ($script:handedSeen -ieq $existing -and -not (Test-Path -LiteralPath $existing)) 'an isolated temp can run in a handed-over directory, and a body that already emptied and removed it (a cancel) leaves nothing and no error'

    [IO.File]::Delete((Join-Path $siblingOther 'session.txt'))
    [IO.Directory]::Delete($siblingOther)
    Remove-SosTestDirectory $parentOwned -AllowSubdirectories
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
