# Object reuse of the mutation harnesses (tools\_mutation.ps1): a mutation build keeps the baseline object of a unit only when
# the unit's dependency file exists and does not list the mutated file; anything unknown is recompiled. Synthetic dependency
# files in an isolated folder, plus the source contracts of the two harnesses that use it. Nothing is compiled.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $root 'tools\_common.ps1')
. (Join-Path $root 'tools\_test_links.ps1')
. (Join-Path $root 'tools\_mutation.ps1')
$failures = 0
$checks = 0
function Check([bool]$Ok, [string]$What) {
    $script:checks++
    if (-not $Ok) { $script:failures++; Write-Output "FAIL $What" }
}

$temp = New-SosTestDirectory 'mutation_reuse'
try {
    $object = Join-Path $temp 'patch.o'
    [IO.File]::WriteAllText($object, 'object')
    [IO.File]::WriteAllText("$object.d", "S:/repo/build/patch.o: S:/repo/src/sos_cheat_patch.c \`n  S:/repo/src/sos_cheat_patch.h S:/repo/src/sos_cheats.h \`n  C:/Program\ Files/llvm/include/stdio.h\`n")
    $names = Get-DependencyNames "$object.d"
    Check ($names.Contains('sos_cheat_patch.c') -and $names.Contains('sos_cheats.h') -and $names.Contains('stdio.h')) 'file names are read from a dependency file with continuations and escaped spaces'
    Check (-not $names.Contains('patch.o:') -and -not $names.Contains('patch.o')) 'the target of the rule is not a dependency'
    Check (Test-ObjectDependsOn $object 'sos_cheat_patch.h') 'a listed header makes the object depend on it'
    Check (Test-ObjectDependsOn $object 'SOS_CHEATS.H') 'file names compare without case'
    Check (-not (Test-ObjectDependsOn $object 'runtime_cheats.cpp')) 'a file the unit never reads leaves its object reusable'
    Check (Test-ObjectDependsOn (Join-Path $temp 'missing.o') 'x.h') 'an object that does not exist is not reused'
    $bare = Join-Path $temp 'bare.o'
    [IO.File]::WriteAllText($bare, 'object')
    Check (Test-ObjectDependsOn $bare 'x.h') 'an object without a dependency file is rebuilt'
    $windows = Join-Path $temp 'win.o'
    [IO.File]::WriteAllText($windows, 'object')
    [IO.File]::WriteAllText("$windows.d", "win.o: C:\repo\launcher\icon_common.h C:\repo\launcher\controller_icons.cpp`n")
    Check ((Test-ObjectDependsOn $windows 'icon_common.h') -and -not (Test-ObjectDependsOn $windows 'icon_bundle.cpp')) 'backslash paths are read too'
    [IO.File]::WriteAllText("$windows.d", '')
    Check (Test-ObjectDependsOn $windows 'icon_common.h') 'an empty dependency file means everything'
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}

foreach ($name in 'test_cheats.ps1', 'test_controller_icons.ps1') {
    $text = [IO.File]::ReadAllText((Join-Path $root "tools\$name"))
    Check ($text -match 'Test-ObjectDependsOn' -and $text -match "'-MD' '-MF'") "$name keeps dependency files and reuses baseline objects"
    Check ($text -match "'-Werror'") "$name still compiles with -Werror"
    Check ($text -notmatch '(?m)^\s*\$parent\s*=\s*''[A-Za-z]:') "$name has no fixed folder"
}
$icons = [IO.File]::ReadAllText((Join-Path $root 'tools\test_controller_icons.ps1'))
Check ($icons -match '\[time\] baseline build' -and $icons -match '\[time\] mutations') 'controller-icons reports where its time goes'

# Harnesses that moved from a fixed folder to the shared isolation: the folder is registered right before the try that removes it,
# programs and mutants run with TEMP inside it, and no fixed folder is named.
$isolated = @(
    @{ File = 'test_controller_icons.ps1'; Variable = 'temp'; Scratch = $true },
    @{ File = 'test_controller_prompts.ps1'; Variable = 'temp'; Scratch = $true },
    @{ File = 'test_runtime_settings.ps1'; Variable = 'temp'; Scratch = $true },
    @{ File = 'test_crash_report.ps1'; Variable = 'temp'; Scratch = $true },
    @{ File = 'test_cpu_compat.ps1'; Variable = 'temp'; Scratch = $false },
    @{ File = 'test_thread_runtime.ps1'; Variable = 'temp'; Scratch = $false },
    @{ File = 'test_runtime_log.ps1'; Variable = 'temp'; Scratch = $false },
    @{ File = 'test_android_parity.ps1'; Variable = 'build'; Scratch = $false })
foreach ($entry in $isolated) {
    $text = [IO.File]::ReadAllText((Join-Path $root "tools\$($entry.File)")).Replace("`r`n", "`n")
    $var = $entry.Variable
    Check ($text -match "(?m)^\`$$var = New-SosTestDirectory '[a-z_]+'\n\n?(try \{|\`$\w+ = |\`$env:)" -and $text -match "(?s)\} finally \{.*?Remove-SosTestDirectory \`$$var\b") "$($entry.File) registers its folder before the try that removes it"
    Check ($text -notmatch '(?i)[A-Z]:[\\/]+ClaudeTemp|opencode') "$($entry.File) names no fixed temporary folder"
    if ($entry.Scratch) { Check ($text -match "Invoke-SosScratchTemp \`$$var \{") "$($entry.File) runs its programs with TEMP inside its own folder" }
}
foreach ($name in 'controller_icons_tests.cpp', 'controller_prompts_tests.cpp', 'runtime_settings_tests.cpp') {
    $text = [IO.File]::ReadAllText((Join-Path $root "tests\$name"))
    Check ($text -match 'temp_directory_path\(\)' -and $text -notmatch '(?i)[A-Z]:[\\/]+ClaudeTemp|opencode') "$name writes only under the process temporary folder"
}

$savedTmp = [Environment]::GetEnvironmentVariable('TMP', 'Process')
$savedTempVar = [Environment]::GetEnvironmentVariable('TEMP', 'Process')
$savedExit = if (Test-Path variable:global:LASTEXITCODE) { $global:LASTEXITCODE } else { 0 }
$scratchOwner = New-SosTestDirectory 'scratch_contract'
$outsideDir = $null
try {
    $outsideDir = New-SosTestDirectory 'scratch_outside'
    [IO.File]::WriteAllText((Join-Path $outsideDir 'keep.txt'), 'keep')
    $seen = $null
    $returned = Invoke-SosScratchTemp $scratchOwner { param($dir) $script:seen = @{ Tmp = $env:TMP; Temp = $env:TEMP; Dir = $dir }; [IO.File]::WriteAllText((Join-Path $env:TEMP 'probe.txt'), 'x'); $global:LASTEXITCODE = 7; 'body-result' }
    Check ($returned -eq 'body-result' -and $global:LASTEXITCODE -eq 7) 'the scratch folder returns the result and keeps the exit code of the body'
    Check ($seen.Tmp -eq $seen.Dir -and $seen.Temp -eq $seen.Dir -and $seen.Dir.StartsWith((Get-SosCanonicalDirectory $scratchOwner).FullName, [StringComparison]::OrdinalIgnoreCase)) 'TEMP and TMP point into the owned folder while the body runs'
    Check ([Environment]::GetEnvironmentVariable('TMP', 'Process') -eq $savedTmp -and [Environment]::GetEnvironmentVariable('TEMP', 'Process') -eq $savedTempVar) 'TEMP and TMP are restored after a body that succeeds'
    $second = $null
    Invoke-SosScratchTemp $scratchOwner { param($dir) $script:second = $dir } | Out-Null
    Check ($second -ne $seen.Dir) 'every call gets its own scratch folder'
    $thrown = $false
    try { Invoke-SosScratchTemp $scratchOwner { throw 'simulated build failure' } } catch { $thrown = $_.Exception.Message -eq 'simulated build failure' }
    Check ($thrown -and [Environment]::GetEnvironmentVariable('TMP', 'Process') -eq $savedTmp -and [Environment]::GetEnvironmentVariable('TEMP', 'Process') -eq $savedTempVar) 'an exception in the body propagates and TEMP and TMP are still restored'
    $rejected = 0
    foreach ($foreign in $PSScriptRoot, (Join-Path $scratchOwner 'scratch_missing'), $env:SystemRoot) {
        try { Invoke-SosScratchTemp $foreign { 'ran' } | Out-Null } catch { if ($_.Exception.Message -match 'not a test directory of this run|cannot resolve test directory') { $rejected++ } }
    }
    Check ($rejected -eq 3) 'a folder this run did not register is refused before anything runs'
    Check ([Environment]::GetEnvironmentVariable('TMP', 'Process') -eq $savedTmp -and (Get-ChildItem -LiteralPath $outsideDir -Force | Measure-Object).Count -eq 1) 'a refused call changes neither TEMP nor the other folder'
} finally {
    [Environment]::SetEnvironmentVariable('TMP', $savedTmp, 'Process')
    [Environment]::SetEnvironmentVariable('TEMP', $savedTempVar, 'Process')
    $global:LASTEXITCODE = $savedExit
    Remove-SosTestDirectory $scratchOwner -AllowSubdirectories
    Check (-not (Test-Path -LiteralPath $scratchOwner)) 'removing the owner removes its scratch folders'
    Check ((Test-Path -LiteralPath (Join-Path $outsideDir 'keep.txt'))) 'removing the owner leaves a folder of another owner alone'
    if ($outsideDir) { Remove-SosTestDirectory $outsideDir -AllowSubdirectories }
}


# --- Persistent cache of test results and compiled programs (tools\_test_cache.ps1, tools\_host_test.ps1, Invoke-CompilerJobs) ---
. (Join-Path $root 'tools\_test_runner.ps1')
. (Join-Path $root 'tools\_harness_audit.ps1')
. (Join-Path $root 'tools\_test_cache.ps1')
. (Join-Path $root 'tools\_host_test.ps1')
$shellPath = (Get-Process -Id $PID).Path
$saved = @{}
foreach ($name in 'SOS_TEST_CACHE', 'SOS_TEST_CACHE_MODE', 'SOS_TEST_SESSION', 'SOS_COMPILE_SLOTS') { $saved[$name] = [Environment]::GetEnvironmentVariable($name) }
$cacheTemp = New-SosTestDirectory 'test_cache'
try {
    $env:SOS_TEST_CACHE = Join-Path $cacheTemp 'cache'
    Remove-Item Env:SOS_TEST_CACHE_MODE -ErrorAction SilentlyContinue
    $env:SOS_TEST_SESSION = 'sessionA'
    $cacheRoot = Get-TestCacheRoot

    # The real repository first: the policy tables and the closure of the groups that test the infrastructure itself.
    $ast = [System.Management.Automation.Language.Parser]::ParseFile((Join-Path $root 'tools\test.ps1'), [ref]$null, [ref]$null)
    $tables = @($ast.FindAll({ param($n) $n -is [System.Management.Automation.Language.HashtableAst] -and @($n.KeyValuePairs | Where-Object { $_.Item1.Extent.Text -eq 'Block' }).Count -and @($n.KeyValuePairs | Where-Object { $_.Item1.Extent.Text -eq 'Name' }).Count }, $true))
    $groupNames = @($tables | ForEach-Object { ($_.KeyValuePairs | Where-Object { $_.Item1.Extent.Text -eq 'Name' }).Item2.Extent.Text.Trim("'") })
    Check ($groupNames.Count -gt 100) 'the groups of test.ps1 are read from its syntax tree'
    Check (@(@($script:RerunGroups.Keys) + $script:InfraGroups | Where-Object { $groupNames -notcontains $_ }).Count -eq 0) 'every group the cache policy names exists in test.ps1'
    $digestNames = [regex]::Match([IO.File]::ReadAllText((Join-Path $root 'tools\test.ps1')), '\$runnerFunctions = @\(([^)]+)\)').Groups[1].Value
    $digestFunctions = @([regex]::Matches($digestNames, "'([A-Za-z-]+)'") | ForEach-Object { $_.Groups[1].Value })
    $defined = @($ast.FindAll({ param($n) $n -is [System.Management.Automation.Language.FunctionDefinitionAst] }, $true) | ForEach-Object { $_.Name })
    Check ([IO.File]::ReadAllText((Join-Path $root 'tools\test.ps1')).Split("`n").Where({ $_ -match 'Get-RunnerDigest \$PSCommandPath' -and $_ -notmatch 'runnerFunctions' }).Count -eq 0) 'every runner digest is made from the one list of functions'
    Check ($digestFunctions.Count -ge 10 -and @($digestFunctions | Where-Object { $defined -notcontains $_ }).Count -eq 0) 'the functions that decide a group result are all part of the runner digest'
    $realManifest = Get-TreeManifest $root -Refresh
    Check (-not $realManifest.Problem -and $realManifest.Digest.Length -eq 64 -and $realManifest.Neutral.ContainsKey('tools/test.ps1')) 'the working tree of this repository is fingerprinted, with the runner kept apart'
    $infraOk = $true
    foreach ($table in $tables) {
        $name = ($table.KeyValuePairs | Where-Object { $_.Item1.Extent.Text -eq 'Name' }).Item2.Extent.Text.Trim("'")
        $block = ($table.KeyValuePairs | Where-Object { $_.Item1.Extent.Text -eq 'Block' }).Item2.Extent.Text
        $named = @([regex]::Matches($block, "'\.\.[\\/]tests[\\/]([A-Za-z0-9_.-]+\.ps1)'") | ForEach-Object { 'tests/' + $_.Groups[1].Value })
        $closure = @(Get-GroupNeutralFiles $realManifest @() $false $block)
        $seeds = @([regex]::Matches($block, "'([A-Za-z0-9_.-]+\.ps1)'") | ForEach-Object { Join-Path $root ('tools\' + $_.Groups[1].Value) } | Where-Object { Test-Path -LiteralPath $_ })
        $closure = @(Get-GroupNeutralFiles $realManifest $seeds $false $block)
        foreach ($test in $named) { if ($realManifest.Neutral.ContainsKey($test) -and $closure -notcontains $test) { $infraOk = $false; Write-Output "  $name misses $test" } }
    }
    Check $infraOk 'a group that runs a test of tests\ depends on that test file'
    $libraryProblems = @()
    foreach ($library in $script:UnexpandedFiles) {
        $tree = [System.Management.Automation.Language.Parser]::ParseFile((Join-Path $root $library), [ref]$null, [ref]$null)
        $loaded = @($tree.FindAll({ param($n) $n -is [System.Management.Automation.Language.CommandAst] -and $n.InvocationOperator -eq 'Dot' }, $true) |
            ForEach-Object { [regex]::Matches($_.Extent.Text, '[A-Za-z0-9_.-]+\.ps1') } | ForEach-Object { 'tools/' + $_.Value })
        $closure = @(Get-GroupNeutralFiles $realManifest @((Join-Path $root $library)) $false)
        foreach ($needed in @($library) + $loaded) { if ($closure -notcontains $needed) { $libraryProblems += "$library misses $needed" } }
        if ($closure.Count -eq $realManifest.Neutral.Count -or @($closure | Where-Object { $_ -match '^tests/|^tools/test_' }).Count) { $libraryProblems += "$library takes scripts it only names" }
    }
    Check ($libraryProblems.Count -eq 0) "a library adds itself and what it loads to a group, never the scripts it names ($($libraryProblems -join '; '))"
    $updaterFiles = @(Get-GroupNeutralFiles $realManifest @((Join-Path $root 'tools\test_updater.ps1')) $false)
    Check (@('tools/test_updater.ps1', 'tools/updater_mutations.ps1', 'tools/_mutation.ps1', 'tools/_clang_build.ps1', 'tools/_test_cache.ps1', 'tools/_common.ps1' |
        Where-Object { $realManifest.Neutral.ContainsKey($_) -and $updaterFiles -notcontains $_ }).Count -eq 0 -and $updaterFiles -notcontains 'tests/harness_audit_tests.ps1') 'a group with mutations follows its own scripts and libraries, not the tests of the runner'
    $none = [pscustomobject]@{ Resources = @(); Alone = $false }
    $policy = Get-GroupCachePolicy 'cheats' 'build' $none "Invoke-Helper 'test_cheats.ps1' 'build'" @('x')
    Check ($policy.Evidence -and -not $policy.Rerun -and -not $policy.TimingSensitive -and $policy.Env -contains 'python') 'a build group depends on the local game data and is not timing-sensitive'
    $policy = Get-GroupCachePolicy 'umtx' 'host' ([pscustomobject]@{ Resources = @('wsl'); Alone = $true }) "Invoke-Helper 'test_umtx.ps1' 'host'" @('wsl.exe --exec')
    Check ($policy.TimingSensitive -and $policy.Env -contains 'cpu' -and $policy.Env -contains 'wsl') 'a group that measures time depends on the CPU and is never reused from an earlier run'
    $policy = Get-GroupCachePolicy 'gpu-x' 'host' ([pscustomobject]@{ Resources = @('gpu'); Alone = $false }) 'Invoke-Helper' @('')
    Check ($policy.Env -contains 'gpu') 'a GPU group depends on the adapter and driver'
    $policy = Get-GroupCachePolicy 'android-fex' 'host' ([pscustomobject]@{ Resources = @('device'); Alone = $false }) 'Invoke-Helper' @('adb')
    Check ($policy.Rerun -and $policy.Env -contains 'device' -and $policy.Env -contains 'android') 'the device group always runs and is tied to the Android device and SDK'
    foreach ($always in 'git-whitespace', 'build-graph', 'gpu-production-link') {
        Check ((Get-GroupCachePolicy $always 'host' $none 'x' @('')).Rerun) "$always always runs"
    }
    Check ((Get-GroupCachePolicy 'validation' 'host' $none "Invoke-Helper '..\tests\validation_tests.ps1'" @('')).Infra) 'a group that tests the runner depends on all its files'

    # Digests and entries.
    Check ((Get-TextDigest 'abc') -eq 'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad') 'SHA-256 of a text'
    Check ((Get-PartsDigest @('a', 'b')) -ne (Get-PartsDigest @('ab'))) 'the parts of a digest are separated'
    $sample = Join-Path $cacheTemp 'sample.txt'
    [IO.File]::WriteAllText($sample, 'one')
    $first = Get-FileDigest $sample
    Check ($first -eq (Get-FileHash -LiteralPath $sample -Algorithm SHA256).Hash.ToLowerInvariant()) 'the digest of a file is its SHA-256'
    [IO.File]::WriteAllText($sample, 'two!')
    Check ((Get-FileDigest $sample) -ne $first) 'a changed file has another digest even in the same process'
    Check ((Get-FileDigest (Join-Path $cacheTemp 'absent.txt')) -eq 'missing') 'a missing file has the digest missing'
    Check ((Get-TestCacheRoot) -eq ([IO.Path]::GetFullPath($env:SOS_TEST_CACHE).TrimEnd('\')) -and (Get-TestCacheMode) -eq 'use') 'the cache root and mode come from the environment'

    Check (Write-CacheEntry 'groups' 'entry-one' ([ordered]@{ x = 1; lines = @('a', 'b') })) 'an entry is written'
    $entry = Read-CacheEntry 'groups' 'entry-one'
    Check ($entry -and $entry.body.x -eq 1 -and @($entry.body.lines).Count -eq 2) 'an entry is read back whole'
    Check (@(Get-ChildItem -LiteralPath $cacheRoot -Recurse -File -Filter '*.tmp').Count -eq 0) 'an atomic write leaves no partial file'
    $file = Get-CacheEntryPath 'groups' 'entry-one'
    $text = [IO.File]::ReadAllText($file)
    [IO.File]::WriteAllText($file, $text.Substring(0, 80))
    Check ($null -eq (Read-CacheEntry 'groups' 'entry-one') -and -not (Test-Path -LiteralPath $file)) 'a truncated entry is a miss and is removed'
    $null = Write-CacheEntry 'groups' 'entry-one' ([ordered]@{ x = 1 })
    [IO.File]::WriteAllText($file, ([IO.File]::ReadAllText($file)).Replace('"x":1', '"x":2'))
    Check ($null -eq (Read-CacheEntry 'groups' 'entry-one')) 'an entry changed by hand fails its digest'
    $null = Write-CacheEntry 'groups' 'entry-one' ([ordered]@{ x = 1 })
    $epoch = $script:TestCacheEpoch
    $script:TestCacheEpoch = $epoch + 1
    Check ($null -eq (Read-CacheEntry 'groups' 'entry-one')) 'an entry of another epoch is a miss'
    $script:TestCacheEpoch = $epoch
    $null = Write-CacheEntry 'groups' 'entry-one' ([ordered]@{ x = 1 })
    Check ($null -eq (Read-CacheEntry 'other' 'entry-one')) 'an entry is found only under its kind'
    $env:SOS_TEST_CACHE_MODE = 'off'
    Check (-not (Write-CacheEntry 'groups' 'entry-off' @{ x = 1 }) -and $null -eq (Read-CacheEntry 'groups' 'entry-one')) 'with the cache off nothing is read or written'
    Remove-Item Env:SOS_TEST_CACHE_MODE

    Check (-not (Test-CachePath $cacheRoot) -and (Test-CachePath (Join-Path $cacheRoot 'groups\x.json')) -and -not (Test-CachePath (Split-Path $cacheRoot -Parent)) -and -not (Test-CachePath '') -and -not (Test-CachePath (Join-Path $cacheRoot '..\escape'))) 'only a path inside the cache, never the cache itself, may be deleted'
    $outside = Join-Path $cacheTemp 'outside'
    New-Item -ItemType Directory -Path $outside | Out-Null
    [IO.File]::WriteAllText((Join-Path $outside 'keep.txt'), 'keep')
    $junction = Join-Path $cacheRoot 'junction'
    Use-SosTestJunction $junction $outside {
        Check (-not (Test-CachePath (Join-Path $junction 'keep.txt'))) 'a path through a junction is not inside the cache'
        Remove-CacheFile (Join-Path $junction 'keep.txt')
        Remove-CacheDirectory $junction
        Check (Test-Path -LiteralPath (Join-Path $outside 'keep.txt')) 'removing through a junction or outside the cache deletes nothing'
    }

    $writers = @(1..4 | ForEach-Object {
            Start-Job -ArgumentList $root, $_ -ScriptBlock {
                param($repoRoot, $n)
                . (Join-Path $repoRoot 'tools\_test_runner.ps1'); . (Join-Path $repoRoot 'tools\_test_cache.ps1')
                $env:SOS_TEST_SESSION = 'jobs'
                foreach ($i in 1..12) { $null = Write-CacheEntry 'groups' 'contended' ([ordered]@{ writer = $n; i = $i; pad = ('x' * 4000) }) }
            }
        })
    $null = $writers | Wait-Job -Timeout 120
    $null = $writers | Remove-Job -Force
    $contended = Read-CacheEntry 'groups' 'contended'
    Check ($contended -and $contended.body.i -ge 1 -and @(Get-ChildItem -LiteralPath $cacheRoot -Recurse -File -Filter '*.tmp').Count -eq 0) 'four processes writing one entry leave one whole entry and no partial file'

    $program = Join-Path $cacheTemp 'program.exe'
    [IO.File]::WriteAllBytes($program, [byte[]](1..200))
    $meta = Save-CacheArtifact 'artifact-one' $program
    $restored = Join-Path $cacheTemp 'restored\program.exe'
    Check ($meta -and (Restore-CacheArtifact 'artifact-one' $meta $restored) -and (Get-FileDigest $restored) -eq (Get-FileDigest $program)) 'a compiled program is stored and restored by its digest'
    $stored = (Get-CacheEntryPath 'artifacts' 'artifact-one') -replace '\.json$', '.bin'
    [IO.File]::WriteAllBytes($stored, [byte[]](9..99))
    Check (-not (Restore-CacheArtifact 'artifact-one' $meta (Join-Path $cacheTemp 'bad.exe')) -and -not (Test-Path -LiteralPath $stored)) 'a damaged stored program is not handed out and is removed'
    foreach ($index in 1..3) {
        $copy = Join-Path $cacheTemp "p$index.exe"
        [IO.File]::WriteAllBytes($copy, [byte[]](1..1000 | ForEach-Object { ($_ + $index) % 250 }))
        $null = Save-CacheArtifact "prune-$index" $copy
        (Get-Item -LiteralPath ((Get-CacheEntryPath 'artifacts' "prune-$index") -replace '\.json$', '.bin')).LastWriteTimeUtc = [DateTime]::UtcNow.AddHours(-(12 - 3 * $index))
    }
    $null = Invoke-TestCachePrune 2300
    $left = @(1..3 | Where-Object { Test-Path -LiteralPath ((Get-CacheEntryPath 'artifacts' "prune-$_") -replace '\.json$', '.bin') })
    Check ($left.Count -eq 2 -and $left -notcontains 1) 'pruning removes the least recently used program first'
    $null = Save-CacheArtifact 'prune-recent' $program
    $null = Invoke-TestCachePrune 1
    Check ((Test-Path -LiteralPath ((Get-CacheEntryPath 'artifacts' 'prune-recent') -replace '\.json$', '.bin')) -and -not (Test-Path -LiteralPath ((Get-CacheEntryPath 'artifacts' 'prune-3') -replace '\.json$', '.bin'))) 'pruning keeps what was used in the last two hours and removes the older programs'

    $holder = Start-Job -ArgumentList $root, (Join-Path $cacheTemp 'held') -ScriptBlock {
        param($repoRoot, $marker)
        . (Join-Path $repoRoot 'tools\_test_runner.ps1'); . (Join-Path $repoRoot 'tools\_test_cache.ps1')
        $lock = Enter-CacheLock 'shared-name' 5
        [IO.File]::WriteAllText($marker, 'held')
        Start-Sleep -Seconds 4
        Exit-CacheLock $lock
    }
    $waited = [Diagnostics.Stopwatch]::StartNew()
    while (-not (Test-Path -LiteralPath (Join-Path $cacheTemp 'held')) -and $waited.Elapsed.TotalSeconds -lt 30) { Start-Sleep -Milliseconds 100 }
    Check ($null -eq (Enter-CacheLock 'shared-name' 1)) 'a lock held by another process is not taken within its time limit'
    $null = $holder | Wait-Job -Timeout 60
    $holder | Remove-Job -Force
    $lock = Enter-CacheLock 'shared-name' 5
    Check ($null -ne $lock) 'a lock is free once its holder ended'
    Exit-CacheLock $lock

    # The fingerprint of a group on a synthetic working tree (the answers of git are synthetic).
    $fixture = Join-Path $cacheTemp 'repo'
    $files = [ordered]@{
        'src/a.cpp' = 'int a;'; 'include/a.h' = '#define A 1'; 'tools/test_one.ps1' = ". (Join-Path `$PSScriptRoot '_common.ps1')`n'one'"
        'tools/test_two.ps1' = "'two'"; 'tools/_common.ps1' = '# common'; 'tools/test.ps1' = '# runner'; 'tools/_progress.ps1' = '# progress'
        'tools/test_dyn.ps1' = "& (Join-Path `$PSScriptRoot `"test_`$Part.ps1`")"; 'tools/test_rd.ps1' = 'python scripts/reader.py'; 'scripts/reader.py' = 'open("tools/test_one.ps1")'
        'tests/runner_tests.ps1' = '# tests'; 'tests/x.cpp' = 'int x;'; 'src/unrelated.cpp' = 'int u;'
        'tools/test_unit.ps1' = "compile 'tests/used_tests.cpp'"; 'tests/used_tests.cpp' = '#include "helper_tests.cpp"'; 'tests/helper_tests.cpp' = 'int h;'
        'tests/other_tests.cpp' = 'int o;'; 'tests/shared_tests.cpp' = 'int s;'; 'tests/shared.h' = '#include "shared_tests.cpp"'
        'tools/test_all.ps1' = "Get-ChildItem (Join-Path `$root 'tests')"; 'tools/test_built.ps1' = "compile `"tests\`$name.cpp`""
        'tools/test_walk.ps1' = "compile 'tests/walk_tests.cpp'"; 'tests/walk_tests.cpp' = 'for (auto& f : fs::recursive_directory_iterator(root / "tests")) {}'
        'tools/test_sc.ps1' = ". (Join-Path `$PSScriptRoot '_host_test.ps1')`n`$root = (Resolve-Path (Join-Path `$PSScriptRoot '..')).Path`nInvoke-HostMutationTest -Name sc -Root `$root -Test 'tests/x.cpp' -Copy @('src/a.cpp')"
    }
    foreach ($relative in $files.Keys) {
        New-Item -ItemType Directory -Force -Path (Split-Path (Join-Path $fixture $relative) -Parent) | Out-Null
        [IO.File]::WriteAllText((Join-Path $fixture $relative), $files[$relative])
    }
    $script:Tracked = @{}
    foreach ($relative in $files.Keys) { $script:Tracked[$relative] = (Get-TextDigest $files[$relative]).Substring(0, 40) }
    $script:Modified = @()
    $script:Untracked = @()
    $script:GitFails = $false
    function Invoke-GitText([string]$Root, [string[]]$Arguments) {
        if ($script:GitFails) { throw 'git is not available' }
        $nul = [string][char]0
        if ($Arguments -contains '-s') { return (($script:Tracked.Keys | Sort-Object | ForEach-Object { "100644 $($script:Tracked[$_]) 0`t$_" }) -join $nul) + $nul }
        return (($script:Untracked) -join $nul) + $nul
    }
    $script:Tool = 't1'
    $script:Evidence = 'e1'
    function New-Print([string]$Group = 'one', [string]$Block = "Invoke-Helper 'test_one.ps1' 'host'", [string]$Seed = 'tools/test_one.ps1', [string]$Platform = 'host', [string]$Scope = 'host', [string]$Runner = 'r1') {
        Reset-CacheMemo
        $script:EnvironmentMemo = @{ host = 'h1'; toolchain = $script:Tool; python = 'p1'; dependencies = 'd1'; evidence = $script:Evidence; wsl = 'w1'; gpu = 'g1'; cpu = 'c1' }
        $seeds = @(if ($Seed) { Join-Path $fixture $Seed })
        $texts = @($seeds | ForEach-Object { [IO.File]::ReadAllText($_) })
        $policy = Get-GroupCachePolicy $Group $Scope $none $Block $texts
        return Get-GroupFingerprint $fixture $Group $Platform $Block $seeds $policy $Runner
    }
    function Set-TreeFile([string]$Relative, [string]$Text, [switch]$Untracked) {
        [IO.File]::WriteAllText((Join-Path $fixture $Relative), $Text)
        if ($Untracked) { $script:Untracked = @($script:Untracked + $Relative) } elseif ($script:Modified -notcontains $Relative) { $script:Modified = @($script:Modified + $Relative) }
    }
    function Remove-TreeFile([string]$Relative) { [IO.File]::Delete((Join-Path $fixture $Relative)) }
    function Restore-TreeFile([string]$Relative) {
        [IO.File]::WriteAllText((Join-Path $fixture $Relative), $files[$Relative])
        $script:Modified = @($script:Modified | Where-Object { $_ -ne $Relative })
    }
    $base = New-Print
    Check ($base.Key -and $base.Key.Length -eq 64 -and (New-Print).Key -eq $base.Key) 'the same inputs give the same key'
    Set-TreeFile 'src/a.cpp' 'int a = 2;'
    $afterSource = New-Print
    $baseRecord = [pscustomobject]@{ parts = ($base.Parts | ConvertTo-Json | ConvertFrom-Json) }
    Check ($afterSource.Key -ne $base.Key -and (Get-FingerprintChange $baseRecord $afterSource.Parts) -match 'tree') 'a changed, uncommitted source changes the key and the report names the tree'
    Restore-TreeFile 'src/a.cpp'
    Check ((New-Print).Key -eq $base.Key) 'the working tree back to the committed content gives the first key'
    Set-TreeFile 'include/a.h' '#define A 2'
    Check ((New-Print).Key -ne $base.Key) 'a changed header changes the key'
    Restore-TreeFile 'include/a.h'
    Set-TreeFile 'src/new.cpp' 'int b;' -Untracked
    Check ((New-Print).Key -ne $base.Key) 'a new untracked file changes the key'
    $script:Untracked = @()
    Remove-TreeFile 'src/a.cpp'
    Check ((New-Print).Key -ne $base.Key) 'a deleted file changes the key'
    Restore-TreeFile 'src/a.cpp'
    $script:Tracked['src/a.cpp'] = 'f' * 40
    Check ((New-Print).Key -eq $base.Key) 'what git last recorded about a file does not stand for its content'
    $script:Tracked['src/a.cpp'] = (Get-TextDigest $files['src/a.cpp']).Substring(0, 40)
    [IO.File]::WriteAllText((Join-Path $fixture 'src/a.cpp'), 'int b;')
    Check ((New-Print).Key -ne $base.Key) 'a change git does not list as one changes the key'
    Restore-TreeFile 'src/a.cpp'
    Check ((New-Print).Key -eq $base.Key) 'the tree is back to the first key'

    Set-TreeFile 'tools/test_one.ps1' ($files['tools/test_one.ps1'] + "`n'changed'")
    Check ((New-Print).Key -ne $base.Key) 'a changed test script changes the key of its group'
    Restore-TreeFile 'tools/test_one.ps1'
    Set-TreeFile 'tools/test_two.ps1' "'two changed'"
    Check ((New-Print).Key -eq $base.Key) 'a test script the group never loads leaves its key alone'
    Restore-TreeFile 'tools/test_two.ps1'
    Set-TreeFile 'tools/test.ps1' '# runner changed'
    Set-TreeFile 'tools/_progress.ps1' '# progress changed'
    $infraBlock = "Invoke-Helper '..\tests\runner_tests.ps1' 'host'"
    Check ((New-Print).Key -eq $base.Key) 'the runner and its reports do not change the key of an ordinary group'
    $infraChanged = (New-Print 'validation' $infraBlock 'tests/runner_tests.ps1').Key
    Restore-TreeFile 'tools/test.ps1'
    Restore-TreeFile 'tools/_progress.ps1'
    Check ((New-Print 'validation' $infraBlock 'tests/runner_tests.ps1').Key -ne $infraChanged) 'the runner changes the key of a group that tests it'
    Set-TreeFile 'tools/_common.ps1' '# common changed'
    Check ((New-Print).Key -ne $base.Key) 'a helper library the script loads changes the key'
    Restore-TreeFile 'tools/_common.ps1'
    $dynamicBlock = "Invoke-Helper 'test_dyn.ps1' 'host'"
    $dynamic = New-Print 'dyn' $dynamicBlock 'tools/test_dyn.ps1'
    Set-TreeFile 'tools/test_two.ps1' "'two again'"
    Check ((New-Print 'dyn' $dynamicBlock 'tools/test_dyn.ps1').Key -ne $dynamic.Key) 'a script that builds the name of another one depends on all of them'
    Restore-TreeFile 'tools/test_two.ps1'
    $readerBlock = "Invoke-Helper 'test_rd.ps1' 'host'"
    $reader = New-Print 'rd' $readerBlock 'tools/test_rd.ps1'
    Set-TreeFile 'tools/test_two.ps1' "'two third'"
    Check ((New-Print 'rd' $readerBlock 'tools/test_rd.ps1').Key -ne $reader.Key) 'a script that runs a program reading the test scripts depends on all of them'
    Restore-TreeFile 'tools/test_two.ps1'

    # A test program reaches only the groups that can read it.
    function New-UnitPrint([string]$Script) { return New-Print $Script "Invoke-Helper 'test_$Script.ps1' 'host'" "tools/test_$Script.ps1" }
    $unit = New-UnitPrint 'unit'
    $one = New-Print
    Set-TreeFile 'tests/other_tests.cpp' 'int o = 2;'
    $changed = New-UnitPrint 'unit'
    Check ($changed.Key -eq $unit.Key -and (New-Print).Key -eq $one.Key) 'a change to a test program leaves the groups that do not name it alone'
    foreach ($script in 'all', 'built', 'walk') {
        Restore-TreeFile 'tests/other_tests.cpp'
        $before = New-UnitPrint $script
        Set-TreeFile 'tests/other_tests.cpp' 'int o = 2;'
        $after = New-UnitPrint $script
        Check ($after.Key -ne $before.Key -and (Get-FingerprintChange ([pscustomobject]@{ parts = ($before.Parts | ConvertTo-Json | ConvertFrom-Json) }) $after.Parts) -eq 'changed: test-sources') "a group that can read every test program depends on each one ($script), and the report says so"
    }
    Restore-TreeFile 'tests/other_tests.cpp'
    function Test-UnitInput([string]$File) {
        Set-TreeFile $File 'int changed;'
        Check ((New-UnitPrint 'unit').Key -ne $unit.Key) "a test program a group names, or one that program names, changes its key ($File)"
        Restore-TreeFile $File
    }
    Test-UnitInput 'tests/used_tests.cpp'
    Test-UnitInput 'tests/helper_tests.cpp'
    Set-TreeFile 'tests/shared_tests.cpp' 'int s = 2;'
    Check ((New-Print).Key -ne $one.Key) 'a test program a header names stays an input of every group'
    Restore-TreeFile 'tests/shared_tests.cpp'
    Set-TreeFile 'tests/added_tests.cpp' 'int n;' -Untracked
    Check ((New-Print).Key -ne $one.Key) 'a new test program changes every key'
    $script:Untracked = @()
    Remove-TreeFile 'tests/other_tests.cpp'
    Check ((New-Print).Key -ne $one.Key) 'a removed test program changes every key'
    Restore-TreeFile 'tests/other_tests.cpp'

    # A commit of unchanged content keeps every key.
    Set-TreeFile 'src/a.cpp' 'int a = 3;'
    $uncommitted = New-Print
    $script:Tracked['src/a.cpp'] = Get-GitBlobId (Join-Path $fixture 'src/a.cpp')
    $script:Modified = @()
    Check ((New-Print).Key -eq $uncommitted.Key) 'committing a file without changing it keeps the key'
    $script:Tracked['src/a.cpp'] = (Get-TextDigest $files['src/a.cpp']).Substring(0, 40)
    Restore-TreeFile 'src/a.cpp'
    $blob = Join-Path $cacheTemp 'blob.txt'
    [IO.File]::WriteAllText($blob, "hello`n")
    Check ((Get-GitBlobId $blob) -eq 'ce013625030ba8dba906f756967f9e9ca394464a') 'the content identity is the blob id of git'

    Check ((New-Print -Block "Invoke-Helper 'test_one.ps1' 'other'").Key -ne $base.Key) 'the block of a group is part of the key'
    Check ((New-Print -Block "Invoke-Helper  'test_one.ps1'`n    'host'").Key -eq $base.Key) 'the whitespace of the block is not'
    Check ((New-Print -Platform 'android').Key -ne $base.Key) 'the platform is part of the key'
    $env:SOS_FEX_ONLY = 'hooks'
    Check ((New-Print).Key -ne $base.Key) 'the programs a device group was asked to run are part of the key'
    Remove-Item Env:SOS_FEX_ONLY
    $env:SOS_TEST_SESSION = 'another-session'
    Check ((New-Print).Key -eq $base.Key) 'the session id steers the cache and is not part of the key'
    $env:SOS_TEST_SESSION = 'sessionA'
    Check ((New-Print -Runner 'r2').Key -ne $base.Key) 'the runner digest is part of the key'
    $script:Tool = 't2'
    Check ((New-Print).Key -ne $base.Key) 'the toolchain is part of the key'
    $script:Tool = 't1'
    $buildBefore = (New-Print -Scope 'build').Key
    $script:Evidence = 'e2'
    Check ((New-Print).Key -eq $base.Key -and (New-Print -Scope 'build').Key -ne $buildBefore) 'the local game data matters to a build group and to no other'
    $script:Evidence = 'e1'
    $script:GitFails = $true
    $broken = New-Print
    Check (-not $broken.Key -and $broken.Why -match 'working tree') 'a tree that cannot be read gives no key and nothing is cached'
    Check ($broken.PSObject.Properties.Name -contains 'ScopeKey' -and -not $broken.ScopeKey) 'and it still has the scope key the runner reads'
    $script:GitFails = $false
    Reset-CacheMemo
    $script:EnvironmentMemo = @{ host = 'h1'; toolchain = $null }
    $noTool = Get-GroupFingerprint $fixture 'one' 'host' 'x' @() (Get-GroupCachePolicy 'one' 'host' $none 'x' @()) 'r'
    Check (-not $noTool.Key -and $noTool.Why -match 'toolchain') 'an identity that cannot be told gives no key'
    Check ($noTool.PSObject.Properties.Name -contains 'ScopeKey' -and -not $noTool.ScopeKey) 'and it still has the scope key the runner reads'

    # Which result a group may reuse.
    $print = New-Print
    $policyOne = Get-GroupCachePolicy 'one' 'host' $none 'x' @()
    $missing = Find-GroupResult 'one' $print.Key $policyOne $print.Parts
    Check (-not $missing.Kind -and $missing.Reason -match 'no earlier') 'a group never run before runs'
    function New-Stored([string]$Key, $Parts, [string]$Session) {
        return [ordered]@{ key = $Key; parts = $Parts; group = 'one'; session = $Session; run = 'run_001'; created = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds(); createdText = '2026-01-01 00:00 UTC'; display = @('x'); lines = @('x'); evidence = @(); coverage = @() }
    }
    Check (Save-GroupRecord 'one' (New-Stored $print.Key $print.Parts 'sessionA')) 'a passing group is stored'
    Check ((Find-GroupResult 'one' $print.Key $policyOne $print.Parts).Kind -eq 'session') 'a result of this validation run is reused as a PASS'
    $env:SOS_TEST_SESSION = 'sessionB'
    Check ((Find-GroupResult 'one' $print.Key $policyOne $print.Parts).Kind -eq 'cached') 'a result of an earlier run is a CACHED PASS (resume after an interruption works the same way)'
    $env:SOS_TEST_CACHE_MODE = 'rerun'
    Check (-not (Find-GroupResult 'one' $print.Key $policyOne $print.Parts).Kind) '-Fresh runs a group whose earlier result is valid'
    $env:SOS_TEST_SESSION = 'sessionA'
    Check ((Find-GroupResult 'one' $print.Key $policyOne $print.Parts).Kind -eq 'session') '-Fresh still reuses what this validation run itself ran'
    Remove-Item Env:SOS_TEST_CACHE_MODE
    $env:SOS_TEST_SESSION = 'sessionB'
    $rerunPolicy = Get-GroupCachePolicy 'android-fex' 'host' $none 'x' @()
    Check (-not (Find-GroupResult 'one' $print.Key $rerunPolicy $print.Parts).Kind) 'a group that always runs is never reused from earlier runs'
    $timing = [pscustomobject]@{ Rerun = $false; Why = ''; Infra = $false; Env = @(); Evidence = $false; TimingSensitive = $true }
    $stale = Find-GroupResult 'one' $print.Key $timing $print.Parts
    Check (-not $stale.Kind -and $stale.Reason -match 'measures time') 'a timing-sensitive group is run again however recent its earlier result is, and says why'
    $env:SOS_TEST_SESSION = 'sessionA'
    Check ((Find-GroupResult 'one' $print.Key $timing $print.Parts).Kind -eq 'session') 'a timing-sensitive group is reused inside the validation run that ran it'
    $env:SOS_TEST_SESSION = 'sessionB'
    Set-TreeFile 'src/a.cpp' 'int changed;'
    $moved = New-Print
    $miss = Find-GroupResult 'one' $moved.Key $policyOne $moved.Parts
    Check (-not $miss.Kind -and $miss.Reason -match 'changed: .*tree') 'a group whose inputs changed runs and the reason names the input'
    Restore-TreeFile 'src/a.cpp'
    foreach ($index in 1..6) { $null = Save-GroupRecord 'one' (New-Stored "k$index" $print.Parts 'sessionA') }
    Check (@(Read-GroupRecords 'one').Count -eq 4) 'a group keeps its last four results'
    Check (Test-RecordableResult 'PASS' 'passed' @() @() $false $null) 'a clean pass is evidence'
    Check (-not (Test-RecordableResult 'FAIL' 'failed' @() @() $false $null) -and -not (Test-RecordableResult 'FAIL' 'crashed' @() @() $false $null) -and -not (Test-RecordableResult 'FAIL' 'timeout' @() @() $false $null)) 'a failure, a crash and a timeout are never evidence'
    Check (-not (Test-RecordableResult 'PASS' 'interrupted' @() @() $false $null) -and -not (Test-RecordableResult 'SKIPPED' 'skipped' @() @() $false $null)) 'an interrupted or skipped group is never evidence'
    Check (-not (Test-RecordableResult 'PASS' 'passed' @('x: [skip] a part') @() $false $null) -and -not (Test-RecordableResult 'PASS' 'passed' @() @('x: [data] none') $false $null)) 'a pass with a skipped part or unavailable data is never evidence'
    Check (-not (Test-RecordableResult 'PASS' 'passed' @() @() $true $null) -and -not (Test-RecordableResult 'PASS' 'passed' @() @() $false 'residue')) 'a pass that left residue or failed cleanup is never evidence'
    $runnerPath = Join-Path $root 'tools\test.ps1'
    Check ((Get-RunnerDigest $runnerPath @('Result')) -eq (Get-RunnerDigest $runnerPath @('Result')) -and (Get-RunnerDigest $runnerPath @('Result')) -ne (Get-RunnerDigest $runnerPath @('Get-GroupResult'))) 'the runner digest follows the functions it names'
    $mini = Join-Path $cacheTemp 'mini.ps1'
    [IO.File]::WriteAllText($mini, "function Judge { 'pass' }`n")
    $miniDigest = Get-RunnerDigest $mini @('Judge')
    [IO.File]::WriteAllText($mini, "function Judge { 'fail' }`n")
    Check ($miniDigest -ne (Get-RunnerDigest $mini @('Judge'))) 'a change to a function that judges a group is a new epoch of results'

    # Scoped fingerprints: a group that only calls the host runner depends on what the runner read, not on the whole tree.
    $hostScript = $files['tools/test_sc.ps1']
    $scBlock = "Invoke-Helper 'test_sc.ps1' 'host'"
    Check (Test-ScopedScript $hostScript) 'a script that only calls the host runner has a provable dependency set'
    Check (-not (Test-ScopedScript "'a plain script'")) 'a script that does not use the host runner keeps the whole tree'
    foreach ($hazard in 'git status', 'python x.py', 'wsl.exe -d x', 'Get-ChildItem .', 'Test-Path x', '& clang a.c', 'Copy-ToWorkspace a b c', 'Get-Content x', '$env:SOS_X', 'Invoke-Helper y.ps1') {
        Check (-not (Test-ScopedScript "$hostScript`n$hazard")) "a script that uses '$hazard' keeps the whole tree"
    }
    Check (Test-ScopedGroup $scBlock @($hostScript)) 'a group that only runs such a script is scoped'
    Check (-not (Test-ScopedGroup "$scBlock; Invoke-PythonCheck x" @($hostScript)) -and -not (Test-ScopedGroup "Invoke-Helper 'test_sc.ps1' 'build'" @($hostScript)) -and -not (Test-ScopedGroup $scBlock @($hostScript, $hostScript))) 'a group that does more, runs on game data, or loads two scripts is not'
    $scopedReal = New-Object System.Collections.Generic.List[string]
    foreach ($table in $tables) {
        $groupName = ($table.KeyValuePairs | Where-Object { $_.Item1.Extent.Text -eq 'Name' }).Item2.Extent.Text.Trim("'")
        $groupBlock = ($table.KeyValuePairs | Where-Object { $_.Item1.Extent.Text -eq 'Block' }).Item2.Extent.Text.Trim().TrimStart('{').TrimEnd('}')
        $leaf = [regex]::Match($groupBlock, "Invoke-Helper\s+'([A-Za-z0-9_.-]+\.ps1)'")
        if (-not $leaf.Success -or -not (Test-Path -LiteralPath (Join-Path $root "tools\$($leaf.Groups[1].Value)"))) { continue }
        if (Test-ScopedGroup $groupBlock @([IO.File]::ReadAllText((Join-Path $root "tools\$($leaf.Groups[1].Value)")))) { $scopedReal.Add($groupName) }
    }
    Check ($scopedReal.Count -ge 8 -and $scopedReal -contains 'buffer-arena' -and $scopedReal -notcontains 'cheats' -and $scopedReal -notcontains 'validation') ("the real groups that only call the host runner are scoped ({0}: {1})" -f $scopedReal.Count, ($scopedReal -join ', '))

    $depsFile = Join-Path $cacheTemp 'deps\sc.txt'
    $env:SOS_DEPS_FILE = $depsFile
    Add-ScopedDependencies $fixture @('tests/x.cpp', 'src/a.cpp', (Join-Path $fixture 'include\a.h')) @('include') $true
    Remove-Item Env:SOS_DEPS_FILE
    $scPrint = New-Print 'sc' $scBlock 'tools/test_sc.ps1'
    $deps = Read-ScopedDependencies $depsFile $fixture (Get-TreeManifest $fixture)
    Check (@($deps.files).Count -eq 3 -and @($deps.dirs).Count -eq 1 -and $deps.files[0].p -eq 'tests/x.cpp') 'the dependency set the host runner writes is read back with the digests of the tree'
    Check ($scPrint.ScopeKey -and $scPrint.ScopeKey -ne $scPrint.Key) 'a fingerprint has a scope key beside its key'
    $scPolicy = Get-GroupCachePolicy 'sc' 'host' $none $scBlock @($hostScript)
    Check ($scPolicy.Scoped) 'the policy of the group is scoped'
    $env:SOS_TEST_SESSION = 'sessionA'
    $stored = New-Stored $scPrint.Key $scPrint.Parts 'sessionA'
    $stored['group'] = 'sc'; $stored['scopeKey'] = $scPrint.ScopeKey; $stored['deps'] = $deps
    Check (Save-GroupRecord 'sc' $stored) 'a scoped result is stored with its dependency set'
    $env:SOS_TEST_SESSION = 'sessionB'
    function Find-Scoped($Print, $Policy = $scPolicy) {
        $scope = [pscustomobject]@{ Key = $Print.ScopeKey; Root = $fixture; Manifest = (Get-TreeManifest $fixture) }
        return Find-GroupResult 'sc' $Print.Key $Policy $Print.Parts $scope
    }
    Set-TreeFile 'src/unrelated.cpp' 'int u2;'
    $moved = New-Print 'sc' $scBlock 'tools/test_sc.ps1'
    $hit = Find-Scoped $moved
    Check ($moved.Key -ne $scPrint.Key -and $moved.ScopeKey -eq $scPrint.ScopeKey -and $hit.Kind -eq 'cached' -and $hit.Scoped) 'a change to a file the group never read does not invalidate it (CACHED PASS through its dependency set)'
    Check (-not (Find-Scoped $moved ([pscustomobject]@{ Rerun = $false; Why = ''; Infra = $false; Env = @(); Evidence = $false; Scoped = $false; TimingSensitive = $false })).Kind) 'a group that is not scoped keeps the whole tree'
    Set-TreeFile 'src/a.cpp' 'int a = 3;'
    $moved = New-Print 'sc' $scBlock 'tools/test_sc.ps1'
    $miss = Find-Scoped $moved
    Check (-not $miss.Kind) 'a change to a file the group read invalidates it'
    Restore-TreeFile 'src/a.cpp'
    Set-TreeFile 'include/new.h' '#define N 1' -Untracked
    $moved = New-Print 'sc' $scBlock 'tools/test_sc.ps1'
    Check (-not (Find-Scoped $moved).Kind) 'a new file in an include folder the group searched invalidates it'
    $script:Untracked = @()
    Set-TreeFile 'tools/test_sc.ps1' ($hostScript + "`n# edited")
    $moved = New-Print 'sc' $scBlock 'tools/test_sc.ps1'
    Check (-not (Find-Scoped $moved).Kind) 'a change to the group script invalidates it whatever the dependency set says'
    Restore-TreeFile 'tools/test_sc.ps1'
    $env:SOS_SCOPE_PROBE = '1'
    $moved = New-Print 'sc' $scBlock 'tools/test_sc.ps1'
    Check (-not (Find-Scoped $moved).Kind) 'a changed SOS_ setting invalidates it'
    Remove-Item Env:SOS_SCOPE_PROBE
    $script:Tool = 't2'
    $moved = New-Print 'sc' $scBlock 'tools/test_sc.ps1'
    Check (-not (Find-Scoped $moved).Kind) 'a changed toolchain invalidates it'
    $script:Tool = 't1'
    Restore-TreeFile 'src/unrelated.cpp'
    $env:SOS_TEST_CACHE_MODE = 'rerun'
    $moved = New-Print 'sc' $scBlock 'tools/test_sc.ps1'
    Check (-not (Find-Scoped $moved).Kind) '-Fresh ignores the dependency set too'
    Remove-Item Env:SOS_TEST_CACHE_MODE
    $env:SOS_DEPS_FILE = Join-Path $cacheTemp 'deps\unknown.txt'
    Add-ScopedDependencies $fixture @('tests/x.cpp', 'C:\somewhere\else.h') @() $true
    Remove-Item Env:SOS_DEPS_FILE
    Check ($null -eq (Read-ScopedDependencies (Join-Path $cacheTemp 'deps\unknown.txt') $fixture (Get-TreeManifest $fixture))) 'a dependency set that names a file outside the repository, or says unknown, is not used'
    Check ($null -eq (Read-ScopedDependencies (Join-Path $cacheTemp 'deps\none.txt') $fixture (Get-TreeManifest $fixture))) 'no dependency set, no scope'
    $scopeText = [IO.File]::ReadAllText((Join-Path $root 'tools\_host_test.ps1'))
    Check ($scopeText -match 'Add-ScopedDependencies \$Root') 'the host runner writes the dependency set of its group'

    # Compile jobs: the slots of the run, a failing compiler, a stuck slot.
    $env:SOS_TEST_SESSION = 'slots' + [guid]::NewGuid().ToString('N').Substring(0, 8)
    $probe = Join-Path $cacheTemp 'probe'
    New-Item -ItemType Directory -Path $probe | Out-Null
    $compilerScript = Join-Path $cacheTemp 'compiler.ps1'
    [IO.File]::WriteAllText($compilerScript, '$d = $args[0]; $i = $args[1]; $f = Join-Path $d "run_$i"; Set-Content $f 1; $n = @(Get-ChildItem $d -Filter run_*).Count; Set-Content (Join-Path $d "max_$i") $n; Start-Sleep -Milliseconds 700; Remove-Item $f; exit ([int]$args[2])')
    function New-Jobs([int]$Count, [int]$Exit = 0) { @(1..$Count | ForEach-Object { @{ Exe = $shellPath; Arguments = @('-NoProfile', '-File', $compilerScript, $probe, "$_", "$Exit"); What = "unit$_" } }) }
    function Get-Peak { (@(Get-ChildItem $probe -Filter 'max_*' | ForEach-Object { [int](Get-Content $_.FullName) }) | Measure-Object -Maximum).Maximum }
    $env:SOS_COMPILE_SLOTS = '2'
    $failedJobs = @(Invoke-CompilerJobs (New-Jobs 6) 4)
    $peak = Get-Peak
    Check ($failedJobs.Count -eq 0 -and $peak -ge 1 -and $peak -le 2) "never more compiles than the slots of the run (peak $peak of 2)"
    Get-ChildItem $probe | Remove-Item -Force
    $env:SOS_COMPILE_SLOTS = '1'
    $null = Invoke-CompilerJobs (New-Jobs 3) 4
    Check ((Get-Peak) -eq 1) 'one slot runs the compiles one after the other'
    Get-ChildItem $probe | Remove-Item -Force
    $failedOnes = @(Invoke-CompilerJobs (New-Jobs 2 3) 2)
    Check ($failedOnes.Count -eq 2 -and $failedOnes[0] -match '^unit\d: exit 3') 'a failing compiler is reported with its unit and exit code'
    Get-ChildItem $probe | Remove-Item -Force
    $created = $false
    $hold = New-Object System.Threading.Semaphore -ArgumentList 1, 1, "Local\sos-compile-$($env:SOS_TEST_SESSION)", ([ref]$created)
    $null = $hold.WaitOne(0)
    $stuck = [Diagnostics.Stopwatch]::StartNew()
    $stuckFailed = @(Invoke-CompilerJobs (New-Jobs 1) 2 60 1)
    Check ($stuckFailed.Count -eq 0 -and $stuck.Elapsed.TotalSeconds -lt 40) 'a slot nobody releases is not waited for forever'
    $null = $hold.Release()
    $hold.Dispose()
    Remove-Item Env:SOS_COMPILE_SLOTS

    # The budget of a whole run: no setting raises the slots above 4, and workers of the same run share them, so groups running beside
    # each other and the builds inside them never multiply the compilers.
    foreach ($setting in '99', '0', '-3', 'many') {
        $env:SOS_TEST_SESSION = 'budget' + [guid]::NewGuid().ToString('N').Substring(0, 8)
        $env:SOS_COMPILE_SLOTS = $setting
        $pool = Get-CompileSlots
        $taken = 0
        while ($taken -lt 8 -and $pool.WaitOne(0)) { $taken++ }
        Check ($taken -eq 4) "SOS_COMPILE_SLOTS=$setting leaves the slots at 4 (took $taken)"
        for ($i = 0; $i -lt $taken; $i++) { $null = $pool.Release() }
        $pool.Dispose()
    }
    $env:SOS_TEST_SESSION = 'budget' + [guid]::NewGuid().ToString('N').Substring(0, 8)
    $env:SOS_COMPILE_SLOTS = '2'
    Get-ChildItem $probe | Remove-Item -Force
    $workers = @(1..3 | ForEach-Object {
        Start-Job -ArgumentList $root, $shellPath, $compilerScript, $probe, ($_ * 10), $env:SOS_TEST_SESSION -ScriptBlock {
            param($Root, $Shell, $Script, $Probe, $Base, $Session)
            $env:SOS_TEST_SESSION = $Session; $env:SOS_COMPILE_SLOTS = '2'
            . (Join-Path $Root 'tools\_common.ps1'); . (Join-Path $Root 'tools\_mutation.ps1')
            $commands = @(1..3 | ForEach-Object { @{ Exe = $Shell; Arguments = @('-NoProfile', '-File', $Script, $Probe, "$($Base + $_)", '0'); What = "u$($Base + $_)" } })
            @(Invoke-CompilerJobs $commands 4).Count
        }
    })
    $outcomes = @($workers | Wait-Job -Timeout 240 | Receive-Job)
    $workers | Remove-Job -Force -ErrorAction SilentlyContinue
    $ran = @(Get-ChildItem $probe -Filter 'max_*').Count
    Check ($outcomes.Count -eq 3 -and @($outcomes | Where-Object { $_ -ne 0 }).Count -eq 0 -and $ran -eq 9) "three workers of one run finish all 9 compiles with no failure and no deadlock ($ran ran)"
    $peakShared = Get-Peak
    Check ($peakShared -ge 1 -and $peakShared -le 2) "and together they never run more compilers than the 2 slots of the run (peak $peakShared)"
    Get-ChildItem $probe | Remove-Item -Force
    Remove-Item Env:SOS_COMPILE_SLOTS

    # The host mutation runner: its dependency list and its source contract.
    $dep = Join-Path $cacheTemp 'deps.d'
    $header = Join-Path $fixture 'include\a.h'
    [IO.File]::WriteAllText($dep, "deps.d: $($header.Replace('\', '/')) \`n  C:/msys64/clang64/include/stdio.h $($cacheTemp.Replace('\', '/'))/work/inner.h`n")
    $found = @(Get-HostExternals $dep @('C:\msys64\clang64\', ($cacheTemp + '\work\')))
    Check ($found.Count -eq 1 -and $found[0] -eq [IO.Path]::GetFullPath($header)) 'the repository headers a test reads are told from the workspace and the toolchain'
    $externals = Get-HostExternalsDigest $found
    [IO.File]::WriteAllText($header, '#define A 3')
    Check ((Get-HostExternalsDigest $found) -ne $externals) 'a changed header changes the digest of what a test program was built from'
    Check ($null -eq (Get-HostExternals (Join-Path $cacheTemp 'none.d') @())) 'an unreadable dependency list is no list'
    Check ($null -eq (Read-HostReady (Join-Path $cacheTemp 'nowhere'))) 'a program without a ready mark is rebuilt'
    $stamped = Join-Path $cacheTemp 'stamped'
    New-Item -ItemType Directory -Path (Join-Path $stamped 'gpu') | Out-Null
    [IO.File]::WriteAllText((Join-Path $stamped 'gpu\copy.h'), 'copy')
    $stamp = Get-HostWorkspaceStamp $stamped
    [IO.File]::WriteAllText((Join-Path $stamped 'test.exe'), 'program')
    [IO.File]::WriteAllText((Join-Path $stamped '.ready'), '{}')
    Check ((Get-HostWorkspaceStamp $stamped) -eq $stamp) 'the program and its ready mark are not part of the workspace stamp'
    [IO.File]::WriteAllText((Join-Path $stamped 'result.txt'), 'written by the test')
    Check ((Get-HostWorkspaceStamp $stamped) -ne $stamp) 'a file a test wrote into its workspace makes the kept program unusable'
    Remove-Item -LiteralPath (Join-Path $stamped 'result.txt')
    Check ((Get-HostWorkspaceStamp $stamped) -eq $stamp) 'the stamp is back once the workspace is'
    [IO.File]::WriteAllText((Join-Path $stamped 'gpu\copy.h'), 'copy changed')
    Check ((Get-HostWorkspaceStamp $stamped) -ne $stamp) 'a changed copy changes the stamp'

    # --- The shared compile helper of the bespoke harnesses (tools\_clang_build.ps1), on a stand-in compiler written in PowerShell ---
    $split = Split-ClangArguments @('--target=x', '-std=c11', '-I', 'inc', '-Ifoo', '-DA=1', 'a.c', 'b.cpp', 'x.o', '-L', 'lib', '-lm', '-Wl,-x', '-pthread', '-o', 'out.exe')
    Check ($split.Ok -and $split.Sources.Count -eq 2 -and $split.Inputs.Count -eq 1 -and $split.Output -eq 'out.exe' -and -not $split.CompileOnly) 'a compile and link call is split into sources, inputs and output'
    Check (($split.Compile -join ' ') -eq '--target=x -std=c11 -I inc -Ifoo -DA=1 -pthread' -and ($split.Link -join ' ') -eq '-L lib -lm -Wl,-x') 'library and linker flags only go to the link, the rest to every compile'
    $objectCall = Split-ClangArguments @('-O1', '-c', 'a.c', '-o', 'a.o')
    Check ($objectCall.Ok -and $objectCall.CompileOnly -and $objectCall.Sources.Count -eq 1) 'a call that makes one object is understood'
    foreach ($refused in @(@('-x', 'c++', 'a.c', '-o', 'o'), @('@resp.rsp', '-o', 'o'), @('-MD', 'a.c', '-o', 'o'), @('-E', 'a.c', '-o', 'o'), @('a.c'), @('-o', 'o'), @('-c', 'a.c', 'b.c', '-o', 'o'), @('a.txt', '-o', 'o'), @('-flto', 'a.c', '-o', 'o'))) {
        Check (-not (Split-ClangArguments $refused).Ok) "a call the helper cannot prove it understands is built as written: $($refused -join ' ')"
    }
    $rooted = ConvertTo-RootedText 'C:\ws\one\src\a.c -IC:/ws/one/inc' @('C:\ws\one')
    Check ($rooted[1] -and $rooted[0] -eq '<R0>\src\a.c -I<R0>/inc') 'a workspace folder is written as a place holder in either slash form'

    $fakeBin = Join-Path $cacheTemp 'fakecc\bin'
    New-Item -ItemType Directory -Force -Path $fakeBin | Out-Null
    $fakeScript = Join-Path $fakeBin 'fakecc.ps1'
    [IO.File]::WriteAllText($fakeScript, @'
$all = $args
$log = $env:FAKE_CC_LOG + '.' + $PID
$compileOnly = $false; $out = $null; $dep = $null; $sources = @(); $objects = @(); $includes = @(); $flags = @(); $libs = @()
for ($i = 0; $i -lt $all.Count; $i++) {
    $a = [string]$all[$i]
    if ($a -eq '-c') { $compileOnly = $true } elseif ($a -eq '-o') { $out = $all[++$i] } elseif ($a -eq '-MF') { $dep = $all[++$i] } elseif ($a -eq '-MD') { }
    elseif ($a -eq '-I') { $includes += $all[++$i] } elseif ($a -eq '-L') { $libs += $all[++$i] } elseif ($a -match '^-l') { $libs += $a }
    elseif ($a -match '\.(c|cpp)$') { $sources += $a } elseif ($a -match '\.o$') { $objects += $a } else { $flags += $a }
}
function Get-Headers([string]$Source, [System.Collections.Generic.HashSet[string]]$Seen) {
    foreach ($m in [regex]::Matches([IO.File]::ReadAllText($Source), '#include "([^"]+)"')) {
        foreach ($dir in @((Split-Path $Source -Parent)) + @($includes)) {
            $candidate = Join-Path $dir $m.Groups[1].Value
            if (Test-Path -LiteralPath $candidate) { if ($Seen.Add((Resolve-Path $candidate).Path)) { Get-Headers (Resolve-Path $candidate).Path $Seen }; break }
        }
    }
}
function New-Object1([string]$Source, [string]$Object, [string]$DepFile) {
    $text = [IO.File]::ReadAllText($Source)
    if ($text.Contains('#error')) { [Console]::Error.WriteLine('error: forced failure'); exit 1 }
    if ($text.Contains('#warning')) { [Console]::Error.WriteLine('warning: forced warning') }
    $seen = New-Object 'System.Collections.Generic.HashSet[string]'
    Get-Headers $Source $seen
    $body = $text + (($seen | Sort-Object | ForEach-Object { [IO.File]::ReadAllText($_) }) -join '') + ($flags -join ' ')
    [IO.File]::WriteAllText($Object, "OBJ[$body]")
    if ($DepFile) { [IO.File]::WriteAllText($DepFile, ("{0}: {1} {2}`n" -f $Object.Replace('\', '/'), $Source.Replace('\', '/'), (($seen | ForEach-Object { $_.Replace('\', '/') }) -join ' '))) }
    Add-Content -LiteralPath $log -Value ('compile|' + (Split-Path $Source -Leaf) + '|' + ($all -join '~'))
}
if ($compileOnly) { New-Object1 $sources[0] $out $dep; exit 0 }
$linked = @($objects)
foreach ($s in $sources) { $o = Join-Path (Split-Path $out -Parent) ((Split-Path $s -Leaf) + '.direct.o'); New-Object1 $s $o $null; $linked += $o }
[IO.File]::WriteAllText($out, (($linked | ForEach-Object { [IO.File]::ReadAllText($_) }) -join '|') + ($libs -join ','))
Add-Content -LiteralPath $log -Value ('link|' + (Split-Path $out -Leaf))
exit 0
'@)
    $fakeCc = Join-Path $fakeBin 'fakecc.cmd'
    [IO.File]::WriteAllText($fakeCc, "@`"$shellPath`" -NoProfile -ExecutionPolicy Bypass -File `"$fakeScript`" %*`r`n")
    $env:FAKE_CC_LOG = Join-Path $cacheTemp 'fakecc.log'
    $script:EnvironmentMemo['toolchain'] = 'fake-toolchain-1'
    function Get-FakeLog { return @(Get-ChildItem -Path ($env:FAKE_CC_LOG + '.*') -File -ErrorAction SilentlyContinue | ForEach-Object { Get-Content -LiteralPath $_.FullName }) }
    function Reset-FakeLog { Remove-Item -Path ($env:FAKE_CC_LOG + '.*') -Force -ErrorAction SilentlyContinue }
    function New-FakeWorkspace([string]$Name, [hashtable]$Files) {
        $dir = Join-Path $cacheTemp "ws\$Name"
        if (Test-Path -LiteralPath $dir) { Remove-Item -LiteralPath $dir -Recurse -Force }
        foreach ($relative in $Files.Keys) {
            $path = Join-Path $dir $relative
            New-Item -ItemType Directory -Force -Path (Split-Path $path -Parent) | Out-Null
            [IO.File]::WriteAllText($path, $Files[$relative])
        }
        return $dir
    }
    $base = @{ 'a.c' = '#include "shared.h"' + "`nint a;"; 'b.c' = "int b;"; 'c.c' = '#include "own.h"' + "`nint c;"; 'shared.h' = '#define S 1'; 'own.h' = '#define O 1'; 'macro.c' = "const char *dir = SOS_SOURCE_DIR;"; 'macro_h.c' = '#include "needs.h"' + "`nint m;"; 'needs.h' = "#define X SOS_SOURCE_DIR" }
    function Build-Fake([string]$Dir, [string[]]$Units, [string]$Out = 'out.exe', [string[]]$Extra = @(), [string[]]$Define = @()) {
        $arguments = @('-O1', '-I', $Dir) + @($Extra) + @($Define) + @($Units | ForEach-Object { Join-Path $Dir $_ }) + @('-lz', '-o', (Join-Path $Dir $Out))
        $null = Invoke-ClangBuild $fakeCc $arguments @($Dir) 6>$null
        return $global:LASTEXITCODE
    }
    $compiles = { @(Get-FakeLog | Where-Object { $_ -like 'compile|*' } | ForEach-Object { ($_ -split '\|')[1] }) }

    Reset-FakeLog
    $one = New-FakeWorkspace 'one' $base
    $verdict = ((Build-Fake $one @('a.c', 'b.c', 'c.c')) -eq 0 -and (Test-Path -LiteralPath (Join-Path $one 'out.exe')))
    Check $verdict 'the first build compiles and links'
    $linkLines = @(Get-FakeLog | Where-Object { $_ -like 'link|*' })
    $compiledOnce = (@(& $compiles).Count -eq 3) -and ($linkLines.Count -eq 1)
    Check $compiledOnce 'every unit is compiled once on its own and linked once'
    Check ([IO.File]::ReadAllText((Join-Path $one 'out.exe')) -match 'OBJ\[#include "shared.h"[\s\S]*#define S 1' -and [IO.File]::ReadAllText((Join-Path $one 'out.exe')) -match '-lz$') 'the objects and the library flags reach the link'
    Reset-FakeLog
    $two = New-FakeWorkspace 'two' $base
    $verdict = ((Build-Fake $two @('a.c', 'b.c', 'c.c')) -eq 0 -and @(& $compiles).Count -eq 0)
    Check $verdict 'the same sources in another workspace compile nothing'
    Check ([IO.File]::ReadAllText((Join-Path $two 'out.exe')) -eq [IO.File]::ReadAllText((Join-Path $one 'out.exe'))) 'and the program is the same'
    Reset-FakeLog
    $changed = $base.Clone(); $changed['b.c'] = 'int b2;'
    $three = New-FakeWorkspace 'three' $changed
    $verdict = ((Build-Fake $three @('a.c', 'b.c', 'c.c')) -eq 0 -and ((& $compiles) -join ',') -eq 'b.c')
    Check $verdict 'a mutated source is the only unit that compiles again'
    Reset-FakeLog
    $changed = $base.Clone(); $changed['shared.h'] = '#define S 2'
    $four = New-FakeWorkspace 'four' $changed
    $verdict = ((Build-Fake $four @('a.c', 'b.c', 'c.c')) -eq 0 -and ((& $compiles) -join ',') -eq 'a.c')
    Check $verdict 'a changed header recompiles the units that include it and no other'
    Reset-FakeLog
    $changed = $base.Clone(); $changed['own.h'] = '#define O 2'; $changed['shared.h'] = '#define S 2'
    $five = New-FakeWorkspace 'five' $changed
    $verdict = ((Build-Fake $five @('a.c', 'b.c', 'c.c')) -eq 0 -and (((& $compiles) | Sort-Object) -join ',') -eq 'c.c')
    Check $verdict 'a header whose change was built before is reused, a new one is not'
    Reset-FakeLog
    $six = New-FakeWorkspace 'six' $base
    $verdict = ((Build-Fake $six @('a.c', 'b.c', 'c.c') 'out.exe' @('-O2')) -eq 0 -and @(& $compiles).Count -eq 3)
    Check $verdict 'other flags compile everything again'
    Reset-FakeLog
    $script:EnvironmentMemo['toolchain'] = 'fake-toolchain-2'
    $verdict = ((Build-Fake $six @('a.c', 'b.c', 'c.c')) -eq 0 -and @(& $compiles).Count -eq 3)
    Check $verdict 'another toolchain compiles everything again'
    $script:EnvironmentMemo['toolchain'] = 'fake-toolchain-1'
    Reset-FakeLog
    $rebuilt = Build-Fake $six @('a.c', 'b.c', 'c.c')
    $recompiled = @(& $compiles)
    Check (($rebuilt -eq 0) -and ($recompiled -notcontains 'b.c')) 'the first toolchain is served from the store again (a unit whose header changed in between is the one store slot it overwrote)'

    # A define that carries the workspace path ties a unit to its path only when the unit can see the macro.
    Reset-FakeLog
    $define = { param($Dir) @("-DSOS_SOURCE_DIR=$($Dir.Replace('\', '/'))") }
    $m1 = New-FakeWorkspace 'm1' $base
    $verdict = ((Build-Fake $m1 @('b.c', 'macro.c', 'macro_h.c') 'out.exe' @() (& $define $m1)) -eq 0 -and @(& $compiles).Count -eq 3)
    Check $verdict 'the first build with the workspace define compiles all units'
    Reset-FakeLog
    $m2 = New-FakeWorkspace 'm2' $base
    $verdict = ((Build-Fake $m2 @('b.c', 'macro.c', 'macro_h.c') 'out.exe' @() (& $define $m2)) -eq 0 -and (@(& $compiles).Count -eq 2) -and (@(& $compiles) -contains 'macro.c') -and (@(& $compiles) -contains 'macro_h.c'))
    Check $verdict 'in another workspace only the units that name the macro, in their source or a header, compile again'
    Reset-FakeLog
    $verdict = ((Build-Fake $m2 @('b.c', 'macro.c', 'macro_h.c') 'out2.exe' @() (& $define $m2)) -eq 0 -and @(& $compiles).Count -eq 0)
    Check $verdict 'the same workspace is served entirely from the store'
    Reset-FakeLog
    $string = Get-StringDefine 'LABEL' 'one two/three'
    $m3 = New-FakeWorkspace 'm3' @{ 'q.c' = 'int q;' }
    $null = Build-Fake $m3 @('q.c') 'out.exe' @($string)
    $verdict = ((Get-FakeLog | Where-Object { $_ -like 'compile|q.c|*' }) -match '~-DLABEL="?one two/three"?~')
    Check $verdict 'a string define with a space reaches the compiler as one argument in both PowerShell editions'

    # A unit that does not compile is a failed build, never a stored object.
    Reset-FakeLog
    $bad = $base.Clone(); $bad['b.c'] = "#error stop"
    $seven = New-FakeWorkspace 'seven' $bad
    $verdict = ((Build-Fake $seven @('a.c', 'b.c')) -ne 0 -and -not (Test-Path -LiteralPath (Join-Path $seven 'out.exe')))
    Check $verdict 'a compile error fails the build and leaves no program'
    $detected = Test-MutationDetected 'broken mutation' { $null = Invoke-ClangBuild $fakeCc @('-I', $seven, (Join-Path $seven 'b.c'), '-o', (Join-Path $seven 'out.exe')) @($seven) 6>$null } (Join-Path $seven 'out.exe') 6>$null
    Check (-not $detected) 'a mutation that does not compile is not a detection'
    Reset-FakeLog
    $verdict = ((Build-Fake $seven @('a.c', 'b.c')) -ne 0 -and (@(& $compiles).Count -eq 0))
    Check $verdict 'the failing unit is compiled again (nothing was stored for it) and fails the same way'
    Reset-FakeLog
    $warn = $base.Clone(); $warn['b.c'] = "#warning noisy`nint w;"
    $eight = New-FakeWorkspace 'eight' $warn
    $verdict = ((Build-Fake $eight @('b.c')) -eq 0 -and (Test-Path -LiteralPath (Join-Path $eight 'out.exe')))
    Check $verdict 'a warning on the error output is not a failure'

    # A damaged store is a miss.
    $objectFiles = @(Get-ChildItem -LiteralPath (Join-Path $cacheRoot 'artifacts') -Filter '*.bin' -Recurse | Where-Object { $_.Length -gt 0 })
    Check ($objectFiles.Count -gt 0) 'the objects are kept as artifacts of the store'
    foreach ($file in $objectFiles) { [IO.File]::WriteAllText($file.FullName, 'damaged') }
    Reset-FakeLog
    $nine = New-FakeWorkspace 'nine' $base
    $verdict = ((Build-Fake $nine @('a.c', 'b.c', 'c.c')) -eq 0 -and @(& $compiles).Count -eq 3)
    Check $verdict 'objects that no longer match their record are compiled again'
    Reset-FakeLog
    $verdict = ((Build-Fake (New-FakeWorkspace 'ten' $base) @('a.c', 'b.c', 'c.c')) -eq 0 -and @(& $compiles).Count -eq 0)
    Check $verdict 'and the rebuilt ones are served afterwards'

    # Off: nothing is stored and the call is the caller's own.
    $env:SOS_TEST_CACHE_MODE = 'off'
    Reset-FakeLog
    $off = New-FakeWorkspace 'off' $base
    $verdict = ((Build-Fake $off @('a.c', 'b.c')) -eq 0 -and @(Get-FakeLog | Where-Object { $_ -like 'link|*' }).Count -eq 1 -and @(& $compiles).Count -eq 2)
    Check $verdict 'with the cache off the compiler is called once, as the harness wrote it'
    Remove-Item Env:SOS_TEST_CACHE_MODE

    # Two builds of the same units at once leave a store that serves both.
    $concurrent = @(1..2 | ForEach-Object {
        $folder = New-FakeWorkspace "parallel$_" @{ 'p.c' = '#include "p.h"' + "`nint p;"; 'p.h' = '#define P 9'; 'r.c' = 'int r;' }
        Start-Job -ArgumentList $root, $folder, $fakeCc, $env:SOS_TEST_CACHE, $env:FAKE_CC_LOG -ScriptBlock {
            param($Root, $Folder, $Cc, $Store, $Log)
            $env:SOS_TEST_CACHE = $Store; $env:FAKE_CC_LOG = $Log; $env:SOS_TEST_SESSION = 'parallel'
            . (Join-Path $Root 'tools\_common.ps1'); . (Join-Path $Root 'tools\_mutation.ps1')
            $script:EnvironmentMemo['toolchain'] = 'fake-toolchain-1'
            $null = Invoke-ClangBuild $Cc @('-O1', '-I', $Folder, (Join-Path $Folder 'p.c'), (Join-Path $Folder 'r.c'), '-lz', '-o', (Join-Path $Folder 'out.exe')) @($Folder)
            $LASTEXITCODE
        }
    })
    $codes = @($concurrent | Wait-Job -Timeout 240 | Receive-Job)
    $concurrent | Remove-Job -Force -ErrorAction SilentlyContinue
    Check ($codes.Count -eq 2 -and @($codes | Where-Object { $_ -ne 0 }).Count -eq 0) 'two builds of the same units at once both succeed'
    Reset-FakeLog
    $verdict = ((Build-Fake (New-FakeWorkspace 'after' @{ 'p.c' = '#include "p.h"' + "`nint p;"; 'p.h' = '#define P 9'; 'r.c' = 'int r;' }) @('p.c', 'r.c')) -eq 0 -and @(& $compiles).Count -eq 0)
    Check $verdict 'the store they left serves the next build'
    Check (@(Get-ChildItem -LiteralPath $cacheRoot -Recurse -Filter '*.tmp' -ErrorAction SilentlyContinue).Count -eq 0) 'no half written file is left in the store'

    # How the harnesses use it.
    $migrated = @(Get-ChildItem -LiteralPath (Join-Path $root 'tools') -Filter 'test_*.ps1' | Where-Object { $_.Name -ne 'test_temp_dirs.ps1' -and [IO.File]::ReadAllText($_.FullName) -match 'Invoke-ClangBuild' })
    Check ($migrated.Count -ge 24) ("the bespoke harnesses build through the shared helper ($($migrated.Count) scripts)")
    foreach ($script in $migrated) {
        $text = [IO.File]::ReadAllText($script.FullName)
        Check ($text -match '\$LASTEXITCODE|Test-MutationDetected' -and $text -notmatch '(?m)^\s*&\s+\$clang\w*\s+@flags') "$($script.Name) keeps its exit code checks and has no direct compile left on its flag list"
    }
    $helperText = [IO.File]::ReadAllText((Join-Path $root 'tools\_clang_build.ps1'))
    Check ($helperText -match '-ExitCodeOnly' -and $helperText -match "global:LASTEXITCODE = 1" -and $helperText -notmatch 'Remove-Item[^\r\n]*\$Roots') 'the helper fails the build on a compile error and deletes nothing outside its own work folders'
    $mutationText = [IO.File]::ReadAllText((Join-Path $root 'tools\_mutation.ps1'))
    Check ($mutationText -match "_clang_build\.ps1") 'every harness that loads the mutation helpers has the shared build helper'

    # Records that are missing, foreign, old, truncated or damaged are misses, in both PowerShell editions, with the unsafe accesses put back
    # one at a time (each must be caught), and through the real test.ps1 with a cache that was filled earlier.
    $scenarioScript = Join-Path $root 'tests\cache_robustness_scenarios.ps1'
    $editions = @($shellPath)
    foreach ($candidate in (Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'), (Get-Command pwsh -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Source)) {
        if ($candidate -and (Test-Path -LiteralPath $candidate) -and ($editions -notcontains $candidate)) { $editions += $candidate }
    }
    function Invoke-Scenarios([string]$Shell, [string]$CacheScript, [string]$Tag) {
        $folder = Join-Path $cacheTemp "scenarios_$Tag"
        New-Item -ItemType Directory -Force -Path $folder | Out-Null
        $lines = @(& $Shell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $scenarioScript -CacheScript $CacheScript -Work $folder 2>&1 | ForEach-Object { "$_" })
        return @($lines | Where-Object { $_ -match '^(RESULT|NOTE)\|' })
    }
    $expectedScenarios = @([regex]::Matches([IO.File]::ReadAllText($scenarioScript), "(?m)^Report '([a-z-]+)'") | ForEach-Object { $_.Groups[1].Value })
    Check ($expectedScenarios.Count -ge 20) "the cache robustness scenarios are read from their script ($($expectedScenarios.Count))"
    $editionIndex = 0
    foreach ($edition in $editions) {
        $editionIndex++
        $name = if ($edition -match 'WindowsPowerShell') { 'Windows PowerShell 5.1' } else { 'PowerShell 7' }
        $output = Invoke-Scenarios $edition (Join-Path $root 'tools\_test_cache.ps1') "edition$editionIndex"
        foreach ($scenario in $expectedScenarios) { Check ($output -contains "RESULT|$scenario|True") "${name}: $scenario" }
        foreach ($note in @($output | Where-Object { $_ -like 'NOTE|*' })) { Write-Output "  $note" }
    }
    $cacheSource = [IO.File]::ReadAllText((Join-Path $root 'tools\_test_cache.ps1')).Replace("`r`n", "`n")
    $unsafeAccesses = @(
        @{ Scenario = 'scopeless-record-in-scoped-lookup'; Old = "(Get-RecordField `$_ 'scopeKey') -eq `$Scope.Key -and (Test-GroupRecord `$_ `$Name) -and (Test-ScopedDepsCurrent"; New = "`$_.scopeKey -eq `$Scope.Key -and `$_.deps -and (Test-ScopedDepsCurrent" },
        @{ Scenario = 'invalid-kinds-among-valid-records'; Old = ' | Where-Object { Test-GroupRecord $_ $Name })'; New = ')' },
        @{ Scenario = 'body-without-records'; Old = "if (-not (Test-RecordList `$body 'records')) { return @() }"; New = 'return @($body.records)' },
        @{ Scenario = 'artifact-meta-and-corruption'; Old = '-not (Test-ArtifactMeta $Meta)) { return $false }'; New = '-not $Meta) { return $false }' },
        @{ Scenario = 'unreadable-dependency-is-never-current'; Old = "if (`$current -eq 'unreadable' -or `$current -ne"; New = 'if ($current -ne' },
        @{ Scenario = 'malformed-dependencies-are-stale'; Old = "    if (-not (Test-RecordObject `$Deps) -or -not (Test-RecordList `$Deps 'files') -or -not (Test-RecordList `$Deps 'dirs')) { return `$false }`n"; New = "    return `$true`n" },
        @{ Scenario = 'entry-being-replaced-is-not-removed'; Old = 'Start-Sleep -Milliseconds (25 * ($attempt + 1))'; New = 'Remove-CacheFile $path; return $null' }
    )
    $mutationIndex = 0
    foreach ($mutation in $unsafeAccesses) {
        $mutationIndex++
        $anchored = ([regex]::Matches($cacheSource, [regex]::Escape($mutation.Old))).Count -eq 1
        Check $anchored "unsafe access $($mutation.Scenario) is anchored once in the cache helpers"
        if (-not $anchored) { continue }
        $mutatedScript = Join-Path $cacheTemp "unsafe_cache_$mutationIndex.ps1"
        [IO.File]::WriteAllText($mutatedScript, $cacheSource.Replace($mutation.Old, $mutation.New))
        $output = Invoke-Scenarios $shellPath $mutatedScript "unsafe$mutationIndex"
        Check ($output -notcontains "RESULT|$($mutation.Scenario)|True") "the unsafe access behind $($mutation.Scenario) is caught by its regression"
    }
    $typedCatches = @(foreach ($file in Get-ChildItem -Path (Join-Path $root 'tools\*.ps1'), (Join-Path $root 'tests\*.ps1')) {
            $tree = [Management.Automation.Language.Parser]::ParseFile($file.FullName, [ref]$null, [ref]$null)
            $tree.FindAll({ param($node) $node -is [Management.Automation.Language.TryStatementAst] -and @($node.CatchClauses | Where-Object { -not $_.IsCatchAll }).Count -ge 2 }, $true) | ForEach-Object { "$($file.Name):$($_.Extent.StartLineNumber)" }
        })
    Check ($typedCatches.Count -eq 0) "no try has several typed catches, which Windows PowerShell 5.1 confuses once compiled, received [$($typedCatches -join ', ')]"
    $unsafeContract = @()
    foreach ($leaf in '_test_cache.ps1', '_clang_build.ps1', '_host_test.ps1') {
        $text = [IO.File]::ReadAllText((Join-Path $root "tools\$leaf"))
        foreach ($pattern in '\$_\.(scopeKey|deps|key)\b', '\$entry\.body\.', '\$records?\[0\]\.(scopeKey|deps)', '\$ready\.(exeSha|files|externals|externalPaths)\b(?!.*Test-Record)') {
            if ($leaf -ne '_host_test.ps1' -and $pattern -like '*ready*') { continue }
            if ($leaf -eq '_host_test.ps1' -and $pattern -notlike '*ready*') { continue }
            foreach ($match in [regex]::Matches($text, $pattern)) { $unsafeContract += "$leaf $($match.Value)" }
        }
    }
    Check ($unsafeContract.Count -eq 0 -or @($unsafeContract | Where-Object { $_ -notmatch '_host_test\.ps1 \$ready\.' }).Count -eq 0) "the cache helpers read stored fields only through the record accessors ($($unsafeContract -join '; '))"

    $realFlowScript = Join-Path $cacheTemp 'real_flow_run.ps1'
    $realFlowLogs = Join-Path $root 'build\logs\validation'
    [IO.File]::WriteAllText($realFlowScript, @"
param([string]`$Cache, [switch]`$Fresh)
Remove-Item Env:SOS_VALIDATION_CHILD, Env:SOS_TEST_SCOPE, Env:SOS_TEST_SESSION, Env:SOS_TEST_CACHE_MODE -ErrorAction SilentlyContinue
`$env:SOS_TEST_CACHE = `$Cache
function Get-RunNumbers { @(Get-ChildItem -LiteralPath '$realFlowLogs' -Directory -Filter 'run_*' -ErrorAction SilentlyContinue | ForEach-Object { [int](`$_.Name -replace '\D') }) }
`$extra = @{}
if (`$Fresh) { `$extra['Fresh'] = `$true }
`$before = (Get-RunNumbers | Measure-Object -Maximum).Maximum
& '$(Join-Path $root 'tools\test.ps1')' -Filter recomplauncher-manifest @extra *> `$null
`$code = `$LASTEXITCODE
`$line = ''
foreach (`$number in (Get-RunNumbers | Where-Object { `$_ -gt `$before } | Sort-Object)) {
    `$summary = Join-Path '$realFlowLogs' ('run_{0:D3}\summary.txt' -f `$number)
    `$found = @(Get-Content -LiteralPath `$summary -ErrorAction SilentlyContinue | Where-Object { `$_ -match '^\s+recomplauncher-manifest:' })
    if (`$found.Count) { `$line = `$found[0].Trim() -replace '\(.*?\)', '' -replace ' - .*', ''; break }
}
"FLOW|`$code|`$line"
"@)
    function Invoke-RealFlow([string]$Shell, [string]$Cache, [bool]$Fresh = $false) {
        $arguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $realFlowScript, '-Cache', $Cache)
        if ($Fresh) { $arguments += '-Fresh' }
        $line = @(& $Shell @arguments | Where-Object { "$_" -like 'FLOW|*' } | Select-Object -Last 1)
        return $(if ($line.Count) { "$($line[0])" } else { 'FLOW|none|' })
    }
    function Set-FlowRecords([string]$Cache, [object[]]$Records) {
        $held = $env:SOS_TEST_CACHE
        $env:SOS_TEST_CACHE = $Cache
        try { return (Write-CacheEntry 'groups' (Get-TextDigest 'group|recomplauncher-manifest') ([ordered]@{ group = 'recomplauncher-manifest'; records = $Records })) } finally { $env:SOS_TEST_CACHE = $held }
    }
    function Get-FlowRecords([string]$Cache) {
        $held = $env:SOS_TEST_CACHE
        $env:SOS_TEST_CACHE = $Cache
        try { return @(Read-GroupRecords 'recomplauncher-manifest') } finally { $env:SOS_TEST_CACHE = $held }
    }
    $editionIndex = 0
    foreach ($edition in $editions) {
        $editionIndex++
        $name = if ($edition -match 'WindowsPowerShell') { 'Windows PowerShell 5.1' } else { 'PowerShell 7' }
        $flowCache = Join-Path $cacheTemp "real_flow_cache_$editionIndex"
        $populate = Invoke-RealFlow $edition $flowCache
        Check ($populate -eq 'FLOW|0|recomplauncher-manifest: PASS ') "${name}: the real test.ps1 runs the group and stores it: $populate"
        $good = @(Get-FlowRecords $flowCache)
        Check ($good.Count -eq 1) "${name}: one valid record was stored"
        if ($good.Count -ne 1) { continue }
        $noText = [ordered]@{}; $noDisplay = [ordered]@{}
        foreach ($property in $good[0].PSObject.Properties) {
            if ($property.Name -ne 'createdText') { $noText[$property.Name] = $property.Value }
            if ($property.Name -ne 'display') { $noDisplay[$property.Name] = $property.Value }
        }
        $damaged = @($null, 'junk', 42, @(1, 2), [ordered]@{ key = $good[0].key }, $noText, $noDisplay)
        Check (Set-FlowRecords $flowCache (@($damaged) + @($good[0]))) "${name}: a cache mixing damaged records with the valid one is written"
        $mixed = Invoke-RealFlow $edition $flowCache
        Check ($mixed -eq 'FLOW|0|recomplauncher-manifest: CACHED PASS ') "${name}: the valid record is still reused beside damaged ones: $mixed"
        Check (Set-FlowRecords $flowCache $damaged) "${name}: a cache holding only damaged records is written"
        $onlyDamaged = Invoke-RealFlow $edition $flowCache
        Check ($onlyDamaged -eq 'FLOW|0|recomplauncher-manifest: PASS ') "${name}: damaged records are a miss, the group runs and passes, never CACHED PASS: $onlyDamaged"
        Check (@(Get-FlowRecords $flowCache).Count -eq 1) "${name}: the run replaces the damaged records with its own"
        if ($editionIndex -eq 1) {
            $fresh = Invoke-RealFlow $edition $flowCache $true
            Check ($fresh -eq 'FLOW|0|recomplauncher-manifest: PASS ') "${name}: -Fresh runs the group: $fresh"
            $after = Invoke-RealFlow $edition $flowCache
            Check ($after -eq 'FLOW|0|recomplauncher-manifest: CACHED PASS ') "${name}: the next normal run reuses the result again: $after"
        }
    }

    # Consecutive public invocations in one PowerShell session: each has its own session, -Fresh lasts for that invocation only,
    # and nothing it sets outlives it.
    . (Join-Path $root 'tools\_test_scope.ps1')
    $heldMode = $env:SOS_TEST_CACHE_MODE; $heldSession = $env:SOS_TEST_SESSION; $heldScope = $env:SOS_TEST_SCOPE
    Remove-Item Env:SOS_TEST_CACHE_MODE, Env:SOS_TEST_SESSION, Env:SOS_TEST_SCOPE -ErrorAction SilentlyContinue
    $scopePolicy = Get-GroupCachePolicy 'scopeseq' 'host' $none 'x' @()
    $sessions = @(); $kinds = @(); $modes = @(); $settings = @(); $leaks = 0
    $namesBefore = (@(Get-ChildItem Env: | ForEach-Object Name) | Sort-Object) -join ','
    foreach ($fresh in $false, $false, $true, $false) {
        $scope = Enter-TestScope $fresh $PID
        try {
            $sessions += Get-TestSession
            $modes += Get-TestCacheMode
            $settings += Get-SettingsDigest
            $found = Find-GroupResult 'scopeseq' $print.Key $scopePolicy $print.Parts
            $kinds += "$($found.Kind)"
            if (-not $found.Kind) {
                $stored = New-Stored $print.Key $print.Parts (Get-TestSession)
                $stored.group = 'scopeseq'
                $null = Save-GroupRecord 'scopeseq' $stored
            }
        } finally { Exit-TestScope $scope }
        if ($env:SOS_TEST_SESSION -or $env:SOS_TEST_CACHE_MODE -or $env:SOS_TEST_SCOPE -or ((@(Get-ChildItem Env: | ForEach-Object Name) | Sort-Object) -join ',') -ne $namesBefore) { $leaks++ }
    }
    Check (@($sessions | Select-Object -Unique).Count -eq 4 -and @($sessions | Where-Object { $_ -notmatch '^[0-9a-f]{12}$' }).Count -eq 0) 'every invocation gets a session of its own'
    Check (($kinds -join ',') -eq ',cached,,cached') 'the first run runs, the second is a CACHED PASS, -Fresh runs again and the next run without it is a CACHED PASS again'
    Check (($modes -join ',') -eq 'use,use,rerun,use') '-Fresh sets the rerun mode for its own invocation only'
    Check (@($settings | Select-Object -Unique).Count -eq 1) 'the settings part of a group key is the same in every invocation, so earlier results stay valid'
    Check ($leaks -eq 0) 'no session, mode or scope variable is left in the PowerShell after an invocation'
    $plainSettings = Get-SettingsDigest
    $env:SOS_GROUP_TEMP = 'x'; $env:SOS_CANCEL_FILE = 'y'; $env:SOS_CANCEL_GRACE_SECONDS = '3'
    $withRunner = Get-SettingsDigest
    Remove-Item Env:SOS_GROUP_TEMP, Env:SOS_CANCEL_FILE, Env:SOS_CANCEL_GRACE_SECONDS
    $env:SOS_SOMETHING_ELSE = '1'
    $withOther = Get-SettingsDigest
    Remove-Item Env:SOS_SOMETHING_ELSE
    Check ($withRunner -eq $plainSettings -and $withOther -ne $plainSettings) 'the variables a run uses to stop its workers are not part of a group key, any other SOS_ setting is'
    $stale = [pscustomobject]@{ mode = 'rerun'; session = 'run_088_session' }
    $env:SOS_TEST_CACHE_MODE = $stale.mode; $env:SOS_TEST_SESSION = $stale.session
    $scope = Enter-TestScope $false $PID
    $insideMode = Get-TestCacheMode; $insideSession = Get-TestSession
    Exit-TestScope $scope
    Check ($insideMode -eq 'use' -and $insideSession -ne $stale.session -and $env:SOS_TEST_CACHE_MODE -eq 'rerun' -and $env:SOS_TEST_SESSION -eq 'run_088_session') 'a -Fresh and a session left in the shell by an earlier run are ignored by the next run and put back as they were'
    $env:SOS_TEST_CACHE_MODE = 'off'
    $scope = Enter-TestScope $false $PID
    $offInside = Get-TestCacheMode
    Exit-TestScope $scope
    Check ($offInside -eq 'off') 'a cache the caller turned off stays off'
    Remove-Item Env:SOS_TEST_CACHE_MODE, Env:SOS_TEST_SESSION -ErrorAction SilentlyContinue
    $env:SOS_VALIDATION_CHILD = ''; $env:SOS_TEST_SCOPE = ''
    Check (Test-PublicTestRun '' $PID) 'a run started by hand is public'
    Check (-not (Test-PublicTestRun 'group' $PID)) 'a group worker shares the session of its run'
    $env:SOS_VALIDATION_CHILD = '1'
    Check (-not (Test-PublicTestRun '' $PID)) 'a step of a validation run shares the session of its run'
    $env:SOS_VALIDATION_CHILD = ''; $env:SOS_TEST_SCOPE = "$PID"
    Check (-not (Test-PublicTestRun '' $PID)) 'the invocation that opened the scope does not open another'
    $env:SOS_TEST_SCOPE = '999999'
    Check (Test-PublicTestRun '' $PID) 'a scope left by another process does not make a run a child'
    Remove-Item Env:SOS_VALIDATION_CHILD, Env:SOS_TEST_SCOPE -ErrorAction SilentlyContinue
    $env:SOS_TEST_CACHE_MODE = $heldMode; $env:SOS_TEST_SESSION = $heldSession; $env:SOS_TEST_SCOPE = $heldScope
    $testAst = [System.Management.Automation.Language.Parser]::ParseFile((Join-Path $root 'tools\test.ps1'), [ref]$null, [ref]$null)
    $scoped = @($testAst.FindAll({ param($n) $n -is [System.Management.Automation.Language.TryStatementAst] -and $n.Body.Extent.Text -match 'PSCommandPath @PSBoundParameters' -and $n.Finally -and $n.Finally.Extent.Text -match 'Exit-TestScope' }, $false))
    Check ($scoped.Count -eq 1 -and $scoped[0].Extent.StartOffset -lt $testAst.Extent.Text.IndexOf("_common.ps1")) 'test.ps1 runs itself inside the scope, with the variables put back in a finally, before it loads anything else'
    $probeScript = Join-Path $cacheTemp 'public_run_probe.ps1'
    [IO.File]::WriteAllText($probeScript, "Remove-Item Env:SOS_VALIDATION_CHILD, Env:SOS_TEST_SCOPE -ErrorAction SilentlyContinue`r`n`$env:SOS_TEST_CACHE_MODE = 'rerun'; `$env:SOS_TEST_SESSION = 'before'`r`n& '$(Join-Path $root 'tools\test.ps1')' -List *> `$null`r`n`"`$LASTEXITCODE|`$env:SOS_TEST_SESSION|`$env:SOS_TEST_CACHE_MODE|`$env:SOS_TEST_SCOPE`"`r`n")
    $shellExit = & $shellPath -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $probeScript
    Check (($shellExit | Select-Object -Last 1) -eq '0|before|rerun|') 'a real test.ps1 invocation exits normally and leaves the variables of the shell as they were'
    $sequenceScript = Join-Path $cacheTemp 'consecutive_runs.ps1'
    $sequenceCache = Join-Path $cacheTemp 'consecutive_cache'
    $sequenceLogs = Join-Path $root 'build\logs\validation'
    [IO.File]::WriteAllText($sequenceScript, @"
Remove-Item Env:SOS_VALIDATION_CHILD, Env:SOS_TEST_SCOPE, Env:SOS_TEST_SESSION, Env:SOS_TEST_CACHE_MODE -ErrorAction SilentlyContinue
`$env:SOS_TEST_CACHE = '$sequenceCache'
function Get-RunNumbers { @(Get-ChildItem -LiteralPath '$sequenceLogs' -Directory -Filter 'run_*' -ErrorAction SilentlyContinue | ForEach-Object { [int](`$_.Name -replace '\D') }) }
foreach (`$mode in 'first', 'second', 'fresh', 'again') {
    `$extra = @{}
    if (`$mode -eq 'fresh') { `$extra['Fresh'] = `$true }
    `$before = (Get-RunNumbers | Measure-Object -Maximum).Maximum
    & '$(Join-Path $root 'tools\test.ps1')' -Filter recomplauncher-manifest @extra *> `$null
    `$code = `$LASTEXITCODE
    `$line = ''
    foreach (`$number in (Get-RunNumbers | Where-Object { `$_ -gt `$before } | Sort-Object)) {
        `$summary = Join-Path '$sequenceLogs' ('run_{0:D3}\summary.txt' -f `$number)
        `$found = @(Get-Content -LiteralPath `$summary -ErrorAction SilentlyContinue | Where-Object { `$_ -match '^\s+recomplauncher-manifest:' })
        if (`$found.Count) { `$line = `$found[0].Trim() -replace '\(.*?\)', '' -replace ' - .*', ''; break }
    }
    "`$mode|`$code|`$line|`$(`$env:SOS_TEST_SESSION)|`$(`$env:SOS_TEST_CACHE_MODE)|`$(`$env:SOS_TEST_SCOPE)"
}
"@)
    $sequence = @(& $shellPath -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $sequenceScript | Where-Object { "$_" -match '^(first|second|fresh|again)\|' })
    Check (($sequence -join '#') -eq 'first|0|recomplauncher-manifest: PASS |||#second|0|recomplauncher-manifest: CACHED PASS |||#fresh|0|recomplauncher-manifest: PASS |||#again|0|recomplauncher-manifest: CACHED PASS |||') "four test.ps1 commands in one PowerShell: runs, reuses, -Fresh runs, then reuses again (exit codes 0, nothing left in the shell): $($sequence -join ' # ')"

    # What a compiler receives: every argument arrives whole, with the quotes the compiler needs and none it does not.
    $echoScript = Join-Path $cacheTemp 'echo_arguments.ps1'
    [IO.File]::WriteAllText($echoScript, '$raw = [Environment]::GetCommandLineArgs(); $at = [array]::IndexOf($raw, $args[0]); [IO.File]::WriteAllText($args[0], (ConvertTo-Json -Compress -InputObject @($raw[($at + 1)..($raw.Count - 1)])))')
    $defineText = Get-StringDefine 'SOS_SOURCE_DIR' 'C:/dir with space/src'
    $stringDefine = if ($defineText.Contains('\"')) { '-DSOS_SOURCE_DIR="C:/dir with space/src"' } else { $defineText }
    $transport = [ordered]@{
        'a define with nested parentheses' = '-DFEXCORE_PRESERVE_ALL_ATTR=__attribute__((preserve_all))'
        'a define with a second macro' = '-DFEX_PRESERVE_ALL_ATTR=__attribute__((preserve_all))'
        'a function-like macro with commas' = '-DMAX(a,b)=((a)>(b)?(a):(b))'
        'a define with a space' = '-DTITLE=God of War'
        'a define with literal quotes and a space' = '-DNAME="two words"'
        'a define with literal quotes' = '-DPATH="/data/local/tmp/no-source"'
        'a Windows path with spaces' = 'C:\Program Files\LLVM\include'
        'a Windows path ending in a backslash' = 'C:\dir with space\'
        'a response file' = '@C:\Temp\args.rsp'
        'a target and a sysroot' = '--sysroot=C:\Android\ndk 27\sysroot'
    }
    $transport['a string define in the form of the running edition'] = $stringDefine
    $echoPrograms = @($shellPath)
    $otherEdition = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    if ((Test-Path -LiteralPath $otherEdition) -and $otherEdition -ne $shellPath) { $echoPrograms += $otherEdition }
    foreach ($program in $echoPrograms) {
        $received = Join-Path $cacheTemp ('received_' + [guid]::NewGuid().ToString('N') + '.json')
        $failedEcho = @(Invoke-CompilerJobs @(@{ Exe = $program; Arguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $echoScript, $received) + @($transport.Values); What = 'echo' }) 1 120)
        $got = if (Test-Path -LiteralPath $received) { @([IO.File]::ReadAllText($received) | ConvertFrom-Json) } else { @() }
        $label = Split-Path $program -Leaf
        Check ($failedEcho.Count -eq 0 -and $got.Count -eq $transport.Count) "$label receives every argument of the compile job ($($got.Count) of $($transport.Count))"
        $at = 0
        foreach ($case in $transport.Keys) {
            Check ($got.Count -gt $at -and $got[$at] -ceq $transport[$case]) "$label receives $case unchanged"
            $at++
        }
    }
    Check ((ConvertTo-CompilerArgument '-DFEX_PRESERVE_ALL_ATTR=__attribute__((preserve_all))') -ceq '-DFEX_PRESERVE_ALL_ATTR=__attribute__((preserve_all))') 'a define without spaces needs no quotes on the command line'
    $wrapped = $false
    try { $null = ConvertTo-CompilerArgument '"-DFEX_PRESERVE_ALL_ATTR=__attribute__((preserve_all))"' } catch { $wrapped = $_.Exception.Message -match 'wrapped in quotes' }
    Check $wrapped 'an argument wrapped in quotes is refused instead of reaching the compiler as a file name'
    Check ((ConvertTo-CompilerArgument '-DNAME="a b"') -ceq '"-DNAME=\"a b\""') 'literal quotes inside a value are escaped once'
    $fexText = [IO.File]::ReadAllText((Join-Path $root 'tools\test_android_fex.ps1'))
    Check ($fexText.Contains('-DFEXCORE_PRESERVE_ALL_ATTR=__attribute__((preserve_all))') -and $fexText.Contains('-DFEX_PRESERVE_ALL_ATTR=__attribute__((preserve_all))')  -and $fexText -notmatch '\x27"-D') 'the FEX harness keeps both preserve_all defines and passes them without outer quotes'
    $wrappedUsers = @(Get-ChildItem -LiteralPath (Join-Path $root 'tools') -Filter 'test_*.ps1' | Where-Object { [IO.File]::ReadAllText($_.FullName)  -match '(?m)(^\s*|[,(]\s*)\x27"-[A-Za-z]' } | ForEach-Object Name)
    Check ($wrappedUsers.Count -eq 0) "no harness hands the compile jobs an argument wrapped in quotes ($($wrappedUsers -join ', '))"

    # A header that appears in a folder searched before the one that held it (a mutated copy ahead of the original) is a different
    # program, even when the original header and the source are unchanged.
    $shadowLib = Join-Path $cacheTemp 'shadow\lib'
    $shadowSrc = Join-Path $cacheTemp 'shadow\src'
    $shadowOne = Join-Path $cacheTemp 'shadow\ws1'
    $shadowTwo = Join-Path $cacheTemp 'shadow\ws2'
    foreach ($folder in $shadowLib, $shadowSrc, $shadowOne, $shadowTwo) { New-Item -ItemType Directory -Force -Path $folder | Out-Null }
    [IO.File]::WriteAllText((Join-Path $shadowLib 'x.h'), '#define V 1')
    [IO.File]::WriteAllText((Join-Path $shadowSrc 'm.c'), '#include "x.h"' + "`nint m;")
    [IO.File]::WriteAllText((Join-Path $shadowTwo 'x.h'), '#define V 2')
    function Build-Shadow([string]$Workspace, [string]$Out) {
        $null = Invoke-ClangBuild $fakeCc @('-O1', '-I', $Workspace, '-I', $shadowLib, (Join-Path $shadowSrc 'm.c'), '-o', (Join-Path $Workspace $Out)) @($Workspace) 6>$null
        return $global:LASTEXITCODE
    }
    Reset-FakeLog
    $verdict = ((Build-Shadow $shadowOne 'a.exe') -eq 0 -and @(& $compiles).Count -eq 1 -and [IO.File]::ReadAllText((Join-Path $shadowOne 'a.exe')) -match '#define V 1')
    Check $verdict 'the unit is built against the original header'
    Reset-FakeLog
    $verdict = ((Build-Shadow $shadowTwo 'b.exe') -eq 0 -and @(& $compiles).Count -eq 1 -and [IO.File]::ReadAllText((Join-Path $shadowTwo 'b.exe')) -match '#define V 2' -and [IO.File]::ReadAllText((Join-Path $shadowTwo 'b.exe')) -notmatch '#define V 1')
    Check $verdict 'a copy of the header placed ahead of the original is compiled in, never the object built with the original'
    Reset-FakeLog
    $verdict = ((Build-Shadow $shadowTwo 'c.exe') -eq 0 -and @(& $compiles).Count -eq 0 -and [IO.File]::ReadAllText((Join-Path $shadowTwo 'c.exe')) -match '#define V 2')
    Check $verdict 'the same mutated workspace built again is served from the store'
    Reset-FakeLog
    $verdict = ((Build-Shadow $shadowOne 'd.exe') -eq 0 -and @(& $compiles).Count -eq 1 -and [IO.File]::ReadAllText((Join-Path $shadowOne 'd.exe')) -match '#define V 1')
    Check $verdict 'the original header is compiled again once the copy is gone'
    $directories = @(Get-IncludeDirectories (Split-ClangArguments @('-I', 'a', '-Ib', '-isystem', 'c', '-iquote', 'd', '-include', 'f.h', '-DX=1', 'm.c', '-o', 'out.exe')))
    Check (($directories | ForEach-Object { Split-Path $_ -Leaf }) -join ',' -eq 'a,b,c,d') 'the folders searched for headers are read from the flags in order, the forced include is not one of them'
    $lookup = Get-IncludeLookup 'C:\r\inc\sub\y.h' @('C:\r', 'C:\r\inc')
    Check ($lookup[0] -eq 'sub\y.h' -and $lookup[1] -eq 1) 'a header is looked up by its path below the folder that holds it, the deepest one'
    Check ((Get-IncludeLookup 'C:\other\z.h' @('C:\r'))[1] -eq -1) 'a header beside its includer has no searched folder'
    $shadowKey = [IO.File]::ReadAllText((Join-Path $root 'tools\_clang_build.ps1'))
    Check ($shadowKey -match "'unit-2'") 'objects stored before the lookup was recorded are never served'

    # The Linux half of the cache is tested by tests/test_cache_sh_tests.sh, which tools/build.sh runs on Linux (Git Bash is too slow for it here).
    $buildShText = [IO.File]::ReadAllText((Join-Path $root 'tools\build.sh'))
    Check ($buildShText -match 'run_suite "test-cache" [^\r\n]*tests/test_cache_sh_tests\.sh' -and (Test-Path -LiteralPath (Join-Path $root 'tests\test_cache_sh_tests.sh'))) 'the Linux gate runs the Linux cache shell tests'
    Check ($buildShText -match '(?s)tc_init.*run_suite\(\)' -and $buildShText -match 'tc_report') 'the Linux gate starts the cache before its suites and prints the consolidated report'

    $hostText = [IO.File]::ReadAllText((Join-Path $root 'tools\_host_test.ps1'))
    Check ($hostText -match 'did not compile' -and $hostText -match '\$result = 1' -and $hostText -match 'Test-Path -LiteralPath \$plan\.Exe') 'a mutation that does not compile is a failure, never a detection'
    Check ($hostText -match 'Invoke-CompilerJobs \$commands\.ToArray\(\)' -and $hostText -match 'Edit-WorkspaceText \(Join-Path \$work \$mutation\.File\)') 'every mutation is compiled from its own edited workspace copy, beside the others'
    Check ($hostText -notmatch 'Set-Content[^\r\n]*\$Root' -and $hostText -notmatch 'WriteAllText\(\(Join-Path \$Root') 'the host runner never writes into the repository'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name]) }
    Remove-SosTestDirectory $cacheTemp -AllowSubdirectories
}

Write-Output "mutation reuse tests: $checks checks, $failures failed"
if ($failures) { exit 1 }
exit 0
