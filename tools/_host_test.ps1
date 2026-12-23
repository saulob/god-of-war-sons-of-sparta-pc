# Shared runner of the small headless host tests that read production headers and sources: the test is compiled against
# a workspace copy of the files it reads, then once more per mutation, and every mutated build must be rejected.
# Nothing production is written. A compiled program is kept under build\test-cache by the content it was built from (the test,
# the files it copies, the headers it includes, the flags and the compiler), so a run with nothing changed compiles nothing;
# the mutated builds compile beside each other within the compile slots of the run. The programs always run again.

function Get-HostExternalsDigest([string[]]$Paths) {
    return Get-PartsDigest @($Paths | Sort-Object | ForEach-Object { "$_|$(Get-FileDigest $_)" })
}

# The files of a workspace by name, size and write time (the program, the ready mark and the dependency list left out): a test that
# writes into its workspace, or a copy that changed, makes the kept program unusable.
function Get-HostWorkspaceStamp([string]$Directory) {
    $prefix = $Directory.Length + 1
    $items = New-Object System.Collections.Generic.List[string]
    foreach ($file in [IO.Directory]::EnumerateFiles($Directory, '*', [IO.SearchOption]::AllDirectories)) {
        $relative = $file.Substring($prefix)
        if ($relative -ieq 'test.exe' -or $relative -ieq '.ready' -or $relative -ieq 'deps.d') { continue }
        $info = New-Object System.IO.FileInfo $file
        $items.Add(('{0}|{1}|{2}' -f $relative, $info.Length, $info.LastWriteTimeUtc.Ticks))
    }
    $sorted = $items.ToArray()
    [Array]::Sort($sorted, [StringComparer]::Ordinal)
    return Get-TextDigest ($sorted -join "`n")
}

function Read-HostReady([string]$Directory, [switch]$Baseline) {
    $path = Join-Path $Directory '.ready'
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { return $null }
    try { $ready = [IO.File]::ReadAllText($path) | ConvertFrom-Json } catch { return $null }
    if (-not (Test-RecordObject $ready)) { return $null }
    foreach ($field in 'exeSha', 'externals', 'files') { if (-not (Test-RecordText $ready $field $true)) { return $null } }
    if (-not (Test-DigestValue $ready.exeSha)) { return $null }
    if ($Baseline) {
        if (-not (Test-RecordList $ready 'externalPaths')) { return $null }
        foreach ($item in @($ready.externalPaths)) { if ($item -isnot [string] -or -not $item) { return $null } }
    }
    return $ready
}

# The files a make-format dependency list names that are neither in the workspace nor in the toolchain: what the test reads from the repository.
function Get-HostExternals([string]$DepFile, [string[]]$Skip) {
    if (-not (Test-Path -LiteralPath $DepFile -PathType Leaf)) { return $null }
    $text = ([IO.File]::ReadAllText($DepFile)) -replace '\\\r?\n', ' '
    $found = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)
    foreach ($token in ($text -split '(?<!\\)\s+')) {
        if (-not $token -or $token.EndsWith(':')) { continue }
        $path = [IO.Path]::GetFullPath(($token -replace '\\ ', ' ').Replace('/', '\'))
        $inside = $false
        foreach ($prefix in $Skip) { if ($path.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) { $inside = $true } }
        if (-not $inside -and (Test-Path -LiteralPath $path -PathType Leaf)) { [void]$found.Add($path) }
    }
    if (-not $found.Count) { return $null }
    return @($found | Sort-Object)
}

function Invoke-HostMutationTest {
    param(
        [Parameter(Mandatory)][string]$Name,
        [Parameter(Mandatory)][string]$Root,
        [Parameter(Mandatory)][string]$Test,
        [string[]]$Sources = @(),
        [Parameter(Mandatory)][string[]]$Copy,
        [object[]]$Mutations = @(),
        [string]$AssertStub = '',
        [string[]]$IncludeDirs = @(),
        [string[]]$RootIncludeDirs = @(),
        [string[]]$Libraries = @()
    )
    . (Join-Path $PSScriptRoot '_common.ps1')
    . (Join-Path $PSScriptRoot '_mutation.ps1')
    . (Join-Path $PSScriptRoot '_test_cache.ps1')

    $total = [Diagnostics.Stopwatch]::StartNew()
    $seconds = @{ baseline = 0.0; compile = 0.0; run = 0.0 }
    $temp = New-SosTestDirectory $Name
    $mutex = $null
    try {
        $tc = Resolve-Toolchain 'auto'
        $env:PATH = "$($tc.Bin);$env:PATH"
        $prefix = Split-Path $tc.Bin -Parent
        $gpu = Join-Path $Root 'gpu'
        $clang = Join-Path $tc.Bin 'clang++.exe'
        $flags = @('--target=x86_64-w64-mingw32', '-std=gnu++23', '-Wall', '-Wextra', '-O1', '-DNOMINMAX', '-Wno-deprecated-declarations',
            '-Wno-missing-field-initializers', '-include', (Join-Path $gpu 'shim/dcp_win_compat.h'))

        $newWorkspace = {
            param([string]$Dir)
            foreach ($relative in $Copy) {
                Copy-ToWorkspace $Dir (Join-Path $Root $relative) $relative | Out-Null
            }
            if ($AssertStub) {
                $stub = Join-Path $Dir 'stub/common/assert.h'
                New-Item -ItemType Directory -Force -Path (Split-Path $stub -Parent) | Out-Null
                [IO.File]::WriteAllText($stub, $AssertStub)
            }
        }
        $compileArguments = {
            param([string]$Dir, [string]$Exe, [string[]]$Extra)
            $includes = @()
            if ($AssertStub) { $includes += @('-I', (Join-Path $Dir 'stub')) }
            foreach ($include in $IncludeDirs) { $includes += @('-I', (Join-Path $Dir $include)) }
            foreach ($include in $RootIncludeDirs) { $includes += @('-I', (Join-Path $Root $include)) }
            $includes += @('-I', (Join-Path $Dir 'gpu/shim'), '-I', (Join-Path $Dir 'gpu/shadps4'), '-I', (Join-Path $prefix 'include'))
            $link = @()
            if ($Libraries) { $link = @('-L', (Join-Path $prefix 'lib')) + @($Libraries | ForEach-Object { '-l' + $_ }) }
            $rootText = $Dir.Replace('\', '/')
            $inputs = @((Join-Path $Root $Test)) + @($Sources | ForEach-Object { Join-Path $Dir $_ })
            return @($flags) + @($Extra) + @("-DSOS_SOURCE_DIR=$rootText") + @($includes) + @($inputs) + @('-o', $Exe) + @($link)
        }

        # What the compiled programs are made of: every input except the headers the compiler finds, which are digested after the first build.
        $persist = (Get-TestCacheMode) -ne 'off'
        $toolchain = if ($persist) { Get-EnvironmentIdentity 'toolchain' $Root } else { $null }
        if (-not $toolchain) { $persist = $false }
        $workRoot = $temp
        if ($persist) {
            $key = Get-PartsDigest (@('host-test-1', $Name, $Root.ToLowerInvariant(), (Get-FileDigest (Join-Path $Root $Test)), (Get-FileDigest (Join-Path $PSScriptRoot '_host_test.ps1')), $toolchain,
                    ($flags -join ' '), ($Sources -join ','), ($IncludeDirs -join ','), ($RootIncludeDirs -join ','), ($Libraries -join ','), $AssertStub) +
                @($Copy | ForEach-Object { "$_=$(Get-FileDigest (Join-Path $Root $_))" }) + @($Sources | ForEach-Object { "src:$_" }))
            $folderName = (($Name -replace '[^A-Za-z0-9._-]', '_') + '-' + $key.Substring(0, 16))
            $mutex = Enter-CacheLock "hostws-$folderName" 900
            if ($mutex) {
                $workRoot = Join-Path (Join-Path (Get-TestCacheRoot) 'hostws') $folderName
                New-Item -ItemType Directory -Force -Path $workRoot | Out-Null
            } else { $persist = $false }
        }
        $clean = { param([string]$Dir) if (Test-Path -LiteralPath $Dir) { if ($persist) { Remove-CacheDirectory $Dir } else { Remove-SosTestDirectory $Dir -AllowSubdirectories } } }
        $touch = { param([string]$Dir) if ($persist) { try { (Get-Item -LiteralPath $Dir).LastWriteTimeUtc = [DateTime]::UtcNow } catch { $null = $_ } } }

        $baseline = Join-Path $workRoot 'base'
        $exe = Join-Path $baseline 'test.exe'
        $stopwatch = [Diagnostics.Stopwatch]::StartNew()
        $ready = if ($persist) { Read-HostReady $baseline -Baseline } else { $null }
        $externals = 'none'
        $externalPaths = $null
        $baselineReused = $false
        if ($ready -and (Test-Path -LiteralPath $exe -PathType Leaf) -and (Get-FileDigest $exe) -eq $ready.exeSha -and
            (Get-HostWorkspaceStamp $baseline) -eq $ready.files -and (Get-HostExternalsDigest @($ready.externalPaths)) -eq $ready.externals) {
            $baselineReused = $true
            $externals = $ready.externals
            $externalPaths = @($ready.externalPaths)
            & $touch $baseline
        } else {
            & $clean $baseline
            & $newWorkspace $baseline
            & $clang @(& $compileArguments $baseline $exe @())
            if ($LASTEXITCODE -ne 0) { throw "could not compile the $Name test" }
            if ($persist) {
                $depFile = Join-Path $baseline 'deps.d'
                & $clang @(& $compileArguments $baseline $depFile @('-M')) 2>$null
                $paths = if ($LASTEXITCODE -eq 0) { Get-HostExternals $depFile @(($baseline + '\'), ($prefix + '\')) } else { $null }
                Remove-Item -LiteralPath $depFile -Force -ErrorAction SilentlyContinue
                if ($paths) {
                    $externalPaths = @($paths)
                    $externals = Get-HostExternalsDigest $paths
                    $json = ConvertTo-Json -InputObject ([ordered]@{ exeSha = (Get-FileDigest $exe); externalPaths = @($paths); externals = $externals; files = (Get-HostWorkspaceStamp $baseline) }) -Compress
                    $null = Write-CacheFileAtomic (Join-Path $baseline '.ready') $json
                } else { $persist = $false; $workRoot = $temp }
            }
        }
        $seconds.baseline = $stopwatch.Elapsed.TotalSeconds
        Add-ScopedDependencies $Root (@($Test) + @($Copy) + @($externalPaths)) @($RootIncludeDirs) ([bool]$externalPaths)
        $stopwatch.Restart()
        $run = Invoke-TimedProgram $exe
        Write-Host $run.Text.TrimEnd()
        $result = $run.Code
        $seconds.run += $stopwatch.Elapsed.TotalSeconds

        $stopwatch.Restart()
        $plans = New-Object System.Collections.Generic.List[object]
        $commands = New-Object System.Collections.Generic.List[object]
        $reused = 0
        foreach ($mutation in $Mutations) {
            $id = (Get-PartsDigest @($mutation.Name, $mutation.File, $mutation.Old, $mutation.New, $externals)).Substring(0, 12)
            $work = Join-Path $workRoot ('m_' + $id)
            $mutatedExe = Join-Path $work 'test.exe'
            $mutationReady = if ($persist) { Read-HostReady $work } else { $null }
            if ($mutationReady -and $mutationReady.externals -eq $externals -and (Test-Path -LiteralPath $mutatedExe -PathType Leaf) -and (Get-FileDigest $mutatedExe) -eq $mutationReady.exeSha -and
                (Get-HostWorkspaceStamp $work) -eq $mutationReady.files) {
                $reused++
                & $touch $work
            } else {
                & $clean $work
                & $newWorkspace $work
                Edit-WorkspaceText (Join-Path $work $mutation.File) $mutation.Old $mutation.New
                $commands.Add(@{ Exe = $clang; Arguments = (& $compileArguments $work $mutatedExe @('-w')); What = $mutation.Name })
            }
            $plans.Add(@{ Mutation = $mutation; Work = $work; Exe = $mutatedExe })
        }
        $failed = @()
        if ($commands.Count) { $failed = @(Invoke-CompilerJobs $commands.ToArray() 4 900) }
        $seconds.compile = $stopwatch.Elapsed.TotalSeconds

        $detected = 0
        $stopwatch.Restart()
        foreach ($plan in $plans) {
            $name = $plan.Mutation.Name
            if (-not (Test-Path -LiteralPath $plan.Exe -PathType Leaf)) {
                Write-Host "  [fail] mutation '$name' did not compile"
                foreach ($line in @($failed | Where-Object { $_.StartsWith("${name}:", [StringComparison]::Ordinal) } | Select-Object -First 1)) { Write-Host "    $(($line -split '\r?\n' | Select-Object -First 6) -join "`n    ")" }
                $result = 1
                continue
            }
            if ($persist -and -not (Test-Path -LiteralPath (Join-Path $plan.Work '.ready'))) {
                $null = Write-CacheFileAtomic (Join-Path $plan.Work '.ready') (ConvertTo-Json -InputObject ([ordered]@{ exeSha = (Get-FileDigest $plan.Exe); externals = $externals; files = (Get-HostWorkspaceStamp $plan.Work) }) -Compress)
            }
            $mutated = Invoke-TimedProgram $plan.Exe
            if ($mutated.Code -eq 0) {
                Write-Host "  [fail] mutation '$name' was not detected"
                $result = 1
            } elseif (Test-CrashOnly $mutated.Code $mutated.Text) {
                Write-Host "  [fail] mutation '$name' crashed (exit $($mutated.Code))"
                $result = 1
            } else {
                Write-Host "  mutation detected: $name"
                $detected++
            }
        }
        $seconds.run += $stopwatch.Elapsed.TotalSeconds
        Write-Host ('HOST-PHASES|{0}|baseline {1} {2:0.0}s|mutations {3}: {4} compiled, {5} reused {6:0.0}s|run {7:0.0}s|total {8:0.0}s' -f $Name, $(if ($baselineReused) { 'reused' } else { 'compiled' }),
            $seconds.baseline, $Mutations.Count, $commands.Count, $reused, $seconds.compile, $seconds.run, $total.Elapsed.TotalSeconds)
        Write-Host "$Name mutations: $detected of $($Mutations.Count) detected"
        return $result
    } finally {
        Exit-CacheLock $mutex
        Remove-SosTestDirectory $temp -AllowSubdirectories
    }
}
