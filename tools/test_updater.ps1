# Headless updater tests: versions, release JSON, SHA-256, ZIP safety, staging, jobs and rollback; the update controller
# against a scripted loopback HTTP server (never GitHub); the trg-updater helper on a temporary install folder. The tests
# are compiled directly with clang++ and start only console helper processes: no game, launcher, window or network.
[CmdletBinding()]
param([switch]$RecompLauncher)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')

$launcher = Join-Path $root 'launcher'
$updater = Join-Path $launcher 'updater'
$tests = Join-Path $root 'tests'
$trg = Join-Path $root 'third_party\trg-launcher'
if ($PSVersionTable.PSEdition -eq 'Core' -and ($IsLinux -or $IsMacOS)) {
    Write-GroupSkipped 'the updater tests are built for Windows'
    exit 0
}
if (-not (Test-Path -LiteralPath (Join-Path $trg 'src\download.cpp'))) {
    Write-GroupSkipped 'TRG Launcher is not fetched yet: run tools\build.ps1 once'
    exit 0
}

$version = [regex]::Match((Get-Content -LiteralPath (Join-Path $root 'CMakeLists.txt') -Raw),
    'project\(sons_of_sparta_pc VERSION (\d+\.\d+\.\d+)').Groups[1].Value
if (-not $version) { throw 'CMakeLists.txt has no project version' }

$originalTempBase = (Resolve-Path -LiteralPath (Get-SosTestTempBase)).ProviderPath.TrimEnd('\')
$savedTmp = [Environment]::GetEnvironmentVariable('TMP', 'Process')
$savedTemp = [Environment]::GetEnvironmentVariable('TEMP', 'Process')
$tc = Resolve-Toolchain 'auto'
$env:PATH = "$($tc.Bin);$env:PATH"
$temp = New-SosTestDirectory 'updater'
$clang = Join-Path $tc.Bin 'clang.exe'
$clangxx = Join-Path $tc.Bin 'clang++.exe'
$target = '--target=x86_64-w64-mingw32'

function Slash([string]$Path) { return $Path.Replace('\', '/') }

$exeUpdater = Join-Path $temp 'trg-updater.exe'
$exeMarker = Join-Path $temp 'update_restart_marker.exe'
$config = Join-Path $temp 'test_config.h'
@(
    "#define SOS_SOURCE_DIR `"$(Slash $root)`"",
    "#define SOS_UPDATER_SRC_DIR `"$(Slash $launcher)`"",
    "#define SOS_PORT_VERSION `"$version`"",
    "#define SOS_UPDATER_EXE `"$(Slash $exeUpdater)`"",
    "#define SOS_MARKER_EXE `"$(Slash $exeMarker)`""
) | Set-Content -LiteralPath $config -Encoding ASCII

function Compile-Object([string]$Source, [string]$Standard = 'c++20') {
    $object = Join-Path $temp (([IO.Path]::GetFileNameWithoutExtension($Source)) + '_' + [guid]::NewGuid().ToString('N').Substring(0, 6) + '.o')
    & $clangxx $target "-std=$Standard" '-Wall' '-Wextra' '-D_CRT_SECURE_NO_WARNINGS' '-include' $config `
        '-I' $launcher '-I' $tests '-I' (Join-Path $trg 'include') '-c' $Source '-o' $object
    if ($LASTEXITCODE -ne 0) { throw "could not compile $Source" }
    return $object
}

function Link-Test([string]$Output, [string[]]$Objects, [string[]]$Arguments = @()) {
    & $clangxx $target $Objects $Arguments '-pthread' '-o' $Output
    if ($LASTEXITCODE -ne 0) { throw "could not link $Output" }
}

$failures = New-Object System.Collections.Generic.List[string]
function Run-Test([string]$Name, [string]$Exe, [string[]]$Arguments = @()) {
    Write-Host "==> $Name"
    $base = Get-SosTestTempBase
    $before = @(Get-ChildItem -LiteralPath $base -Force | ForEach-Object Name)
    & $Exe @Arguments
    $code = $LASTEXITCODE
    $left = @(Get-ChildItem -LiteralPath $base -Force | Where-Object { $before -notcontains $_.Name -and $_.Name -match '^(sons-of-sparta-update-|sos-update-|SOS Update Test |u\d+$)' })
    foreach ($entry in $left) { Write-Host "  [fail] '$Name' left $($entry.FullName)" -ForegroundColor Red; $failures.Add("$Name left $($entry.Name)") }
    if ($code -eq 0) { Write-Host "  [ok]   $Name" -ForegroundColor Green }
    else { Write-Host "  [fail] $Name (exit $code)" -ForegroundColor Red; $failures.Add($Name) }
}

# One mutation, run in its own job: compile the mutated copy of one production file, link it into the suite that guards the
# rule and run it. Returns detected, missed, hung, crashed, silent (failed without a reported check) or broken. A control
# entry runs the unchanged suite the same way: it must pass, or no detection means anything.
$mutationWork = {
    param($mutation, $c)
    $ErrorActionPreference = 'Stop'
    . (Join-Path $c.Tools '_mutation.ps1')
    function Invoke-TimedExe([string]$Exe, [string]$Arguments, [int]$Seconds, [string]$TempFolder) {
        $info = New-Object System.Diagnostics.ProcessStartInfo
        $info.FileName = $Exe
        $info.Arguments = $Arguments
        $info.UseShellExecute = $false
        $info.RedirectStandardOutput = $true
        $info.RedirectStandardError = $true
        $info.CreateNoWindow = $true
        foreach ($name in 'TMP', 'TEMP') { $info.EnvironmentVariables[$name] = $TempFolder }
        $process = [System.Diagnostics.Process]::Start($info)
        $script:mutantOutput = $process.StandardOutput.ReadToEndAsync()
        $null = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit($Seconds * 1000)) {
            try { $process.Kill() } catch { $null = $_ }
            $null = $process.WaitForExit(10000)
            return $null
        }
        $process.WaitForExit()
        return $process.ExitCode
    }
    $result = [pscustomobject]@{ Name = $mutation.Name; State = 'broken'; Left = ''; Text = '' }
    $dir = Join-Path $c.Temp ('m_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
    # Beside the group's own temp, not inside $dir: the tests nest folders, and Windows refuses them past 247 characters.
    $mutantTemp = Join-Path $c.TempBase ('m' + [guid]::NewGuid().ToString('N').Substring(0, 8))
    $ownsMutantTemp = $false
    try {
        $copy = Join-Path $dir 'launcher'
        New-Item -ItemType Directory -Force -Path (Join-Path $copy 'updater') | Out-Null
        Get-ChildItem -LiteralPath $c.Launcher -File | Where-Object { $_.Extension -in '.h', '.cpp' } | Copy-Item -Destination $copy
        Get-ChildItem -LiteralPath $c.Updater -File | Where-Object { $_.Extension -in '.h', '.cpp' } | Copy-Item -Destination (Join-Path $copy 'updater')
        $recompile = @()
        if (-not $mutation.ContainsKey('Control')) {
            $source = Join-Path $dir $mutation.File
            New-Item -ItemType Directory -Force -Path (Split-Path $source -Parent) | Out-Null
            Copy-Item -LiteralPath (Join-Path $c.Root $mutation.File) -Destination $source -Force
            foreach ($edit in $mutation.Edits) {
                if ($edit.ContainsKey('All')) {
                    $text = [IO.File]::ReadAllText($source).Replace("`r`n", "`n")
                    if (-not $text.Contains($edit.Old)) { throw "mutation text not found in $($mutation.File): $($edit.Old)" }
                    [IO.File]::WriteAllText($source, $text.Replace($edit.Old, $edit.New), (New-Object Text.UTF8Encoding($false)))
                } else {
                    Edit-WorkspaceText $source $edit.Old $edit.New
                }
            }
            $recompile = @($mutation.File)
            if ($mutation.ContainsKey('Recompile')) { $recompile += $mutation.Recompile }
        }
        $suite = $c.Suites[$mutation.Test]
        $objects = New-Object System.Collections.Generic.List[string]
        $objects.AddRange([string[]]$suite.Objects)
        foreach ($file in $recompile) {
            if ([IO.Path]::GetExtension($file) -eq '.h') { continue }
            $from = if ($file -eq $mutation.File) { $source } else { Join-Path $c.Root $file }
            $name = [IO.Path]::GetFileNameWithoutExtension($from)
            $standard = if ($file -like 'third_party*') { 'c++17' } else { 'c++20' }
            $object = Join-Path $dir ($name + '_mut.o')
            & $c.Clangxx $c.Target "-std=$standard" '-w' '-D_CRT_SECURE_NO_WARNINGS' '-include' $c.Config `
                '-I' $copy '-I' $c.Launcher '-I' $c.Tests '-I' (Join-Path $c.Trg 'include') '-c' $from '-o' $object 2>&1 | Out-Null
            if ($LASTEXITCODE -ne 0) { return $result }
            $pattern = '^' + [regex]::Escape($name) + '_[0-9a-f]{6}\.o$'
            $kept = @($objects | Where-Object { [IO.Path]::GetFileName($_) -notmatch $pattern })
            $objects.Clear()
            $objects.AddRange([string[]]$kept)
            $objects.Add($object)
        }
        $exe = Join-Path $dir 'mutant.exe'
        & $c.Clangxx $c.Target $objects.ToArray() $suite.Libraries '-pthread' '-o' $exe 2>&1 | Out-Null
        if ($LASTEXITCODE -ne 0) { return $result }
        $arguments = if ($mutation.ContainsKey('Section')) { $mutation.Section } else { '' }
        # A mutant may crash or leak: it works in a folder of its own, removed with the rest of its files.
        New-Item -ItemType Directory -Path $mutantTemp | Out-Null
        $ownsMutantTemp = $true
        $code = Invoke-TimedExe $exe $arguments 120 $mutantTemp
        $lines = @(if ($script:mutantOutput.Wait(10000)) { $script:mutantOutput.Result -split "`r?`n" | Where-Object { $_ } })
        $reported = @($lines | Where-Object { $_ -cmatch '^\s*FAIL\b' })
        $result.Text = (@($reported | Select-Object -First 4) + @($lines | Select-Object -Last 4)) -join "`n"
        $result.State = if ($null -eq $code) { 'hung' } elseif ($code -eq 0) { 'missed' } elseif (Test-CrashExitCode $code) { 'crashed' } elseif (-not $reported.Count) { 'silent' } else { 'detected' }
        $result.Left = @(Get-ChildItem -LiteralPath $mutantTemp -Recurse -Force | Where-Object { $_.Name -like 'sons-of-sparta-update-*' } | ForEach-Object Name) -join ', '
    } catch {
        $result.State = 'broken'
    } finally {
        Remove-Item -LiteralPath $dir -Recurse -Force -ErrorAction SilentlyContinue
        if ($ownsMutantTemp) { Remove-Item -LiteralPath $mutantTemp -Recurse -Force -ErrorAction SilentlyContinue }
    }
    return $result
}

function Invoke-Mutations($suites) {
    . (Join-Path $PSScriptRoot 'updater_mutations.ps1')
    $context = @{
        Tools = $PSScriptRoot; Root = $root; Launcher = $launcher; Updater = $updater; Tests = $tests; Trg = $trg; Temp = $temp
        Clangxx = $clangxx; Target = $target; Config = $config; Suites = $suites; TempBase = Get-SosTestTempBase
    }
    $jobs = New-Object System.Collections.Generic.List[object]
    $results = New-Object System.Collections.Generic.List[object]
    $collect = {
        param($finished)
        foreach ($job in $finished) {
            $output = @(Receive-Job -Job $job -ErrorAction SilentlyContinue | Where-Object { $_ -and $_.PSObject.Properties['State'] })
            $results.Add($(if ($output.Count -gt 0) { $output[-1] } else { [pscustomobject]@{ Name = $job.Name; State = 'broken' } }))
            Remove-Job -Job $job -Force
            $jobs.Remove($job) | Out-Null
        }
    }
    $controls = @($suites.Keys | Sort-Object | ForEach-Object { @{ Name = "unchanged $_ suite"; Test = $_; Control = $true } })
    foreach ($mutation in @($controls) + @($UpdaterMutations)) {
        while ($jobs.Count -ge 4) {
            $null = Wait-Job -Job $jobs.ToArray() -Any -Timeout 5
            & $collect @($jobs | Where-Object { $_.State -ne 'Running' })
        }
        $job = Start-Job -Name $mutation.Name -ScriptBlock $mutationWork -ArgumentList $mutation, $context
        $jobs.Add($job)
    }
    while ($jobs.Count -gt 0) {
        $null = Wait-Job -Job $jobs.ToArray() -Any -Timeout 5
        & $collect @($jobs | Where-Object { $_.State -ne 'Running' })
    }
    foreach ($control in $controls) {
        $outcome = @($results | Where-Object { $_.Name -eq $control.Name })[0]
        if ($outcome.State -eq 'missed') { Write-Host "  control passed: $($control.Name)"; continue }
        Write-Host "  [fail] the $($control.Name) does not pass where mutants run ($($outcome.State)): detections are not evidence"
        $failures.Add("control: $($control.Name)")
        if ($outcome.PSObject.Properties['Text'] -and $outcome.Text) { Write-Host $outcome.Text }
    }
    $detected = 0
    foreach ($mutation in $UpdaterMutations) {
        $outcome = @($results | Where-Object { $_.Name -eq $mutation.Name })[0]
        $state = $outcome.State
        if ($state -eq 'detected') { $detected++; Write-Host "  mutation detected: $($mutation.Name)" }
        elseif ($state -eq 'missed') { Write-Host "  [fail] mutation '$($mutation.Name)' was not detected"; $failures.Add("mutation: $($mutation.Name)") }
        elseif ($state -eq 'hung') { Write-Host "  [fail] mutation '$($mutation.Name)' timed out"; $failures.Add("mutation: $($mutation.Name)") }
        elseif ($state -eq 'crashed') { Write-Host "  [fail] mutation '$($mutation.Name)' crashed"; $failures.Add("mutation: $($mutation.Name)") }
        elseif ($state -eq 'silent') { Write-Host "  [fail] mutation '$($mutation.Name)' exited without a failed check"; $failures.Add("mutation: $($mutation.Name)") }
        else { Write-Host "  [fail] mutation '$($mutation.Name)' did not build or run"; $failures.Add("mutation: $($mutation.Name)") }
        if ($state -ne 'detected' -and $outcome.PSObject.Properties['Text'] -and $outcome.Text) { Write-Host $outcome.Text }
        if ($outcome.PSObject.Properties['Left'] -and $outcome.Left) { Write-Host "    this mutant left in its own folder: $($outcome.Left)" }
    }
    Write-Host "updater mutations: $detected of $($UpdaterMutations.Count) detected"
}

try {
    $miniz = Join-Path $temp 'miniz.o'
    & $clang $target '-std=gnu11' '-w' '-c' (Join-Path $updater 'third_party\miniz\miniz.c') '-o' $miniz
    if ($LASTEXITCODE -ne 0) { throw 'could not compile miniz' }

    $core = 'github_release', 'install_transaction', 'json', 'sha256', 'update_job', 'update_paths', 'update_platform', 'update_zip', 'version' |
        ForEach-Object { Compile-Object (Join-Path $updater "$_.cpp") }
    $exeTests = Join-Path $temp 'sos-update-tests.exe'
    $unitObject = Compile-Object (Join-Path $tests 'update_tests.cpp')
    Link-Test $exeTests (@($unitObject) + $core + $miniz) @('-lshell32')
    if ($RecompLauncher) {
        $env:TMP = $temp
        $env:TEMP = $temp
        Run-Test 'RecompLauncher ZIP and rollback' $exeTests @('--recomplauncher')
        exit $failures.Count
    }
    Run-Test 'updater (no network)' $exeTests

    $controller = 'update_controller', 'update_http' | ForEach-Object { Compile-Object (Join-Path $updater "$_.cpp") }
    $updateConfig = Compile-Object (Join-Path $launcher 'update_config.cpp')
    $trgCore = 'settings', 'platform', 'download' | ForEach-Object { Compile-Object (Join-Path $trg "src\$_.cpp") 'c++17' }

    $exeNetwork = Join-Path $temp 'sos-update-network-tests.exe'
    $networkObject = Compile-Object (Join-Path $tests 'update_network_tests.cpp')
    Link-Test $exeNetwork (@($networkObject) + $updateConfig + $controller + $core + $trgCore + $miniz) `
        @('-lshell32', '-lws2_32', '-lwinhttp', '-lole32', '-lcomdlg32')
    Run-Test 'updater on a loopback server' $exeNetwork

    $exeHttp = Join-Path $temp 'sos-update-http-tests.exe'
    $httpObject = Compile-Object (Join-Path $tests 'update_http_tests.cpp')
    Link-Test $exeHttp (@($httpObject) + $controller[1] + $trgCore) `
        @('-lshell32', '-lws2_32', '-lwinhttp', '-lole32', '-lcomdlg32')
    Run-Test 'updater HTTP hardening on a loopback server' $exeHttp

    Link-Test $exeUpdater (@(Compile-Object (Join-Path $updater 'helper_main.cpp')) + $core[1] + $core[3] + $core[4] + $core[5] + $core[6]) `
        @('-static', '-mwindows', '-lshell32')
    Link-Test $exeMarker @(Compile-Object (Join-Path $tests 'update_restart_marker.cpp')) @('-static', '-mwindows', '-lshell32')
    $exeHelper = Join-Path $temp 'sos-update-helper-tests.exe'
    Link-Test $exeHelper @(Compile-Object (Join-Path $tests 'update_helper_tests.cpp')) @('-lshell32')
    Run-Test 'update helper' $exeHelper

    $networkLibraries = @('-lshell32', '-lws2_32', '-lwinhttp', '-lole32', '-lcomdlg32')
    $suites = @{
        http    = @{ Objects = @($httpObject) + $controller[1] + $trgCore; Libraries = $networkLibraries }
        network = @{ Objects = @($networkObject) + $updateConfig + $controller + $core + $trgCore + $miniz; Libraries = $networkLibraries }
        unit    = @{ Objects = @($unitObject) + $core + $miniz; Libraries = @('-lshell32') }
    }
    Invoke-Mutations $suites
}
finally {
    [Environment]::SetEnvironmentVariable('TMP', $savedTmp, 'Process')
    [Environment]::SetEnvironmentVariable('TEMP', $savedTemp, 'Process')
    if ($RecompLauncher) {
        $resolved = (Resolve-Path -LiteralPath $temp).ProviderPath
        $parent = (Split-Path -Parent $resolved).TrimEnd('\')
        if ($resolved -cne $temp -or $parent -ine $originalTempBase -or
            $resolved.StartsWith($root, [StringComparison]::OrdinalIgnoreCase) -or
            $root.StartsWith($resolved, [StringComparison]::OrdinalIgnoreCase) -or
            @(Get-ChildItem -LiteralPath $temp -Directory -Force).Count) {
            throw "Unexpected RecompLauncher test residue at $temp. Inspect it before cleanup."
        }
        Remove-SosTestDirectory $temp
    } else {
        Remove-SosTestDirectory $temp -AllowSubdirectories
    }
}

if ($failures.Count -gt 0) {
    Write-Host "$($failures.Count) failed: $($failures -join ', ')" -ForegroundColor Red
    exit 1
}
Write-Host 'Updater tests passed.' -ForegroundColor Green
