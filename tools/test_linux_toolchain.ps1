# The Linux compiler of the Linux checks (tools\_linux_toolchain.sh, Get-LinuxToolchain): its selection and rejection, its part of
# the result cache, and the runner stopping before the first group when UbuntuBuild cannot build. The only compiles are the
# one-line proofs in UbuntuBuild; no game, window or device.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
foreach ($name in '_common', '_test_runner', '_harness_audit', '_test_cache', '_wsl_deps') { . (Join-Path $root "tools\$name.ps1") }
$failures = 0
$checks = 0
function Check([bool]$Ok, [string]$What) {
    $script:checks++
    if (-not $Ok) { $script:failures++; Write-Output "FAIL $What" }
}

$asked = @{}
# The answer of UbuntuBuild as sos_check_linux_toolchain prints it.
function New-Answer([hashtable]$Change = @{}, [int]$Code = 0, [string[]]$Standards = @('gnu11 ok', 'c++23 ok')) {
    $values = [ordered]@{ distro = 'UbuntuBuild'; glibc = '2.31'; machine = 'x86_64'; cc_name = 'clang'; cc_path = '/usr/lib/llvm-20/bin/clang'; cc_version = 'clang version 20.1.8'
        cxx_name = 'clang++'; cxx_path = '/usr/bin/clang++'; family = 'clang'; major = '20'; stdlib = 'Selected GCC installation: 14'; gcc13 = 'gcc-13 13.1.0' }
    foreach ($key in $Change.Keys) { $values[$key] = $Change[$key] }
    $lines = @($values.Keys | ForEach-Object { "$_=$($values[$_])" }) + @($Standards | ForEach-Object { "standard=$_" })
    return { param($Arguments) $asked.Arguments = $Arguments; @{ Code = $Code; Lines = $lines } }.GetNewClosure()
}
function Read-Answer([scriptblock]$Answer) { return Get-LinuxToolchain $Answer }

Write-Output 'what is accepted and what is refused'
$good = Read-Answer (New-Answer)
Check ($good.Passed -and $good.Reason -eq '') "Clang 20 on glibc 2.31 is accepted ($($good.Reason))"
$report = $good.Lines -join "`n"
Check ($report -match 'WSL distribution UbuntuBuild' -and $report -match '/usr/lib/llvm-20/bin/clang' -and $report -match 'clang version 20\.1\.8' -and $report -match 'standards: gnu11 ok, c\+\+23 ok' -and $report -match 'accepted: the plain clang') 'the report names the distribution, the path, the version, the standards and why it was accepted'
$versioned = Read-Answer (New-Answer @{ cc_name = 'clang-20'; cxx_name = 'clang++-20' })
Check ($versioned.Passed -and ($versioned.Lines -join "`n") -match 'clang-20 was selected') 'the report says when the versioned compiler was selected'
foreach ($case in @(
        @{ Change = @{ distro = 'Ubuntu-24.04' }; Want = "distribution 'Ubuntu-24\.04', not in UbuntuBuild" }
        @{ Change = @{ distro = 'none' }; Want = 'not in UbuntuBuild' }
        @{ Change = @{ glibc = '2.39' }; Want = 'glibc 2\.39; the release is built with 2\.31' }
        @{ Change = @{ family = 'gcc'; major = '9'; cxx_name = 'g++' }; Want = 'g\+\+ is gcc 9' }
        @{ Change = @{ major = '18' }; Want = 'clang 18' })) {
    $refused = Read-Answer (New-Answer $case.Change)
    Check (-not $refused.Passed -and $refused.Reason -match $case.Want) "refused: $($case.Want), received '$($refused.Reason)'"
}
$standard = Read-Answer (New-Answer -Code 1 -Standards 'gnu11 ok', 'c++23 failed: error: unrecognized option')
Check (-not $standard.Passed -and $standard.Reason -match 'c\+\+23 failed') "a standard that does not build is refused and named, received '$($standard.Reason)'"
$missing = Read-Answer { param($Arguments) @{ Code = 1; Lines = @('toolchain: clang was not found (PATH=/usr/bin)') } }
Check (-not $missing.Passed -and $missing.Reason -match 'clang was not found') 'a missing compiler is refused with the message of the distribution'
$silent = Read-Answer { param($Arguments) throw 'no wsl' }
Check (-not $silent.Passed -and $silent.Reason -eq 'UbuntuBuild did not answer' -and $silent.Identity -eq '') 'no answer is refused and has no identity'
$null = Read-Answer (New-Answer)
Check (($asked.Arguments -join ' ') -match '^-d UbuntuBuild --exec sh -c unset CC CXX;.*_linux_toolchain\.sh') 'the proof runs in UbuntuBuild with the repository toolchain file and without an inherited CC or CXX'
Check ($script:WslCompilers -notmatch '"' -and $script:WslCompilers -match 'sos_select_linux_toolchain \|\| exit 96; $') 'the prefix of the harnesses selects the compiler and has no double quote'

Write-Output 'the result cache'
Check ((Read-Answer (New-Answer)).Identity -eq $good.Identity) 'the same compiler has the same identity'
Check ($good.Identity.Contains([IO.File]::ReadAllText((Join-Path $root 'tools\_linux_toolchain.sh')))) 'an edited toolchain file changes the identity'
foreach ($change in @{ cc_version = 'clang version 21.0.0' }, @{ cc_path = '/usr/lib/llvm-21/bin/clang' }, @{ stdlib = 'Selected GCC installation: 13' }, @{ gcc13 = 'gcc-13 13.3.0' }) {
    Check ((Read-Answer (New-Answer $change)).Identity -ne $good.Identity) "a changed $(@($change.Keys)[0]) changes the identity"
}
$realToolchain = ${function:Get-LinuxToolchain}
$digests = foreach ($identity in 'compiler a', 'compiler b', 'compiler a', '') {
    ${function:Get-LinuxToolchain} = { [pscustomobject]@{ Identity = $identity } }.GetNewClosure()
    Reset-CacheMemo
    Get-EnvironmentIdentity 'wsl' $root
}
${function:Get-LinuxToolchain} = $realToolchain
Reset-CacheMemo
Check ($digests[0] -ne $digests[1] -and $digests[0] -eq $digests[2]) 'the wsl part of a key follows the compiler of UbuntuBuild'
Check ($digests[3] -eq 'wsl:unavailable') 'an unreadable compiler never looks like a readable one'
$noSchedule = [pscustomobject]@{ Resources = @(); Alone = $false }
Check ((Get-GroupCachePolicy 'x' 'host' $noSchedule '{ 1 }' @('"windows only"')).Env -notcontains 'wsl') 'a group that never reaches WSL does not depend on its compiler'

Write-Output 'which groups need it'
$runner = [System.Management.Automation.Language.Parser]::ParseFile((Join-Path $root 'tools\test.ps1'), [ref]$null, [ref]$null)
$needs = @{}
foreach ($table in $runner.FindAll({ param($n) $n -is [System.Management.Automation.Language.HashtableAst] }, $true)) {
    $pair = @{}
    foreach ($item in $table.KeyValuePairs) { $pair[$item.Item1.Extent.Text] = $item.Item2.Extent.Text }
    if (-not ($pair['Name'] -and $pair['Block'])) { continue }
    $needs[$pair['Name'].Trim("'")] = Test-UsesLinuxToolchain $pair['Block'] @(Get-GroupScripts $root ([pscustomobject]@{ Block = $pair['Block'] }))
}
foreach ($name in 'linkage', 'install', 'android-tutorial-freeze', 'map-screenshots', 'crossplay', 'remote-play-linux', 'trophies-linux', 'posix-fault-signal', 'posix-sigpipe', 'intel-arc-linux') {
    Check ([bool]$needs[$name]) "$name is proven before it starts"
}
foreach ($name in 'pad-input', 'renderer-paths', 'save-states', 'git-whitespace', 'progress-reporter') {
    if ($needs.ContainsKey($name)) { Check (-not $needs[$name]) "$name is Windows only and needs no Linux compiler" }
}

Write-Output 'the shell selection (UbuntuBuild)'
if (-not (Find-LinuxDistro)) {
    Write-GroupSkipped 'UbuntuBuild is not registered: the Linux compiler selection was not tested'
    exit $(if ($failures) { 1 } else { 0 })
}
$rootWsl = (& wsl.exe -d UbuntuBuild -e wslpath -a ($root.Replace('\', '/')) | Select-Object -First 1).Trim()
$previous = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
try { $shellLines = @(& wsl.exe -d UbuntuBuild -e sh "$rootWsl/tests/linux_toolchain_tests.sh" $rootWsl 2>&1 | ForEach-Object { "$_" }) } finally { $ErrorActionPreference = $previous }
$shellCode = $LASTEXITCODE
$shellLines | ForEach-Object { Write-Output $_ }
Check ($shellCode -eq 0 -and ($shellLines -join "`n") -match 'shell tests: \d+ checks, 0 failed') 'the shell tests pass'

# A Windows variable forwarded into WSL must not choose the compiler of a test.
$saved = @($env:CC, $env:CXX, $env:WSLENV)
try {
    $env:CC = 'g++'; $env:CXX = 'gcc'; $env:WSLENV = 'CC:CXX'
    $chosen = (& wsl.exe -d UbuntuBuild -e sh -c ($script:WslCompilers + 'echo $CC,$CXX')) -join ''
} finally { $env:CC, $env:CXX, $env:WSLENV = $saved[0], $saved[1], $saved[2] }
Check ($chosen -match '^clang(-20)?,clang\+\+(-20)?$') "an inherited CC and CXX are ignored by the harnesses, received '$chosen'"
$real = Get-LinuxToolchain
Check ($real.Passed) "UbuntuBuild passes the proof ($($real.Reason))"
$real.Lines | ForEach-Object { Write-Output $_ }

Write-Output 'the runner'
$temp = New-SosTestDirectory 'linux_toolchain'
try {
    $shell = (Get-Process -Id $PID).Path
    function Invoke-SyntheticRunner([string]$Name, [bool]$Broken, [string[]]$Arguments) {
        $fake = Join-Path $temp "$Name\root"
        $scratch = Join-Path $temp "$Name\temp"
        New-Item -ItemType Directory -Path (Join-Path $fake 'tools'), (Join-Path $fake 'marks'), $scratch | Out-Null
        foreach ($helper in '_common.ps1', '_evidence.ps1', '_progress.ps1', '_test_runner.ps1', '_validation.ps1', '_test_scheduler.ps1', '_test_history.ps1', '_test_cache.ps1', '_harness_audit.ps1', '_test_scope.ps1', '_wsl_deps.ps1', '_process.ps1', 'TestProcess.cs', 'TestContent.cs', 'TestScripts.cs', '_linux_toolchain.sh') {
            Copy-Item -LiteralPath (Join-Path $root "tools\$helper") -Destination (Join-Path $fake "tools\$helper")
        }
        if ($Broken) { [IO.File]::AppendAllText((Join-Path $fake 'tools\_linux_toolchain.sh'), "sos_pick() { echo sos-absent-`$1; }`n") }
        $marks = Join-Path $fake 'marks'
        $steps = "`$steps = @(`n" +
            "    @{ Name = 'long-windows'; Scope = 'host'; Title = 'synthetic'; Block = { Set-Content -LiteralPath '$marks\windows' -Value 'ran'; Result 'PASS' } },`n" +
            "    @{ Name = 'linux-compile'; Scope = 'host'; Title = 'synthetic'; Block = {`n        if (Test-WslCompiler) {`n            Set-Content -LiteralPath '$marks\linux' -Value ((& wsl.exe -d UbuntuBuild -e sh -c (`$script:WslCompilers + 'sh -c ''echo `$CC''')) -join '')`n        }`n        Result 'PASS' } }"
        $text = [IO.File]::ReadAllText((Join-Path $root 'tools\test.ps1'))
        $start = $text.IndexOf('$steps = @(')
        $text = $text.Substring(0, $start) + $steps + $text.Substring($text.IndexOf("`n)", $start))
        [IO.File]::WriteAllText((Join-Path $fake 'tools\test.ps1'), $text, (New-Object Text.UTF8Encoding($true)))
        $info = New-Object System.Diagnostics.ProcessStartInfo($shell)
        $info.Arguments = ConvertTo-ArgumentString (@('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $fake 'tools\test.ps1')) + $Arguments)
        $info.EnvironmentVariables['SOS_VALIDATION_CHILD'] = '1'
        $info.EnvironmentVariables['TEMP'] = $info.EnvironmentVariables['TMP'] = $scratch
        $info.EnvironmentVariables['SOS_TEST_CACHE_MODE'] = 'off'
        $info.EnvironmentVariables['SOS_TEST_HISTORY'] = (Join-Path $fake 'history.json')
        $run = Invoke-CapturedProcess $info 180
        return [pscustomobject]@{ Code = $run.Code; Text = $run.Out + $run.Err; Marks = $marks }
    }
    $both = @('-Filter', 'long-windows,linux-compile', '-TestJobs', '2')
    $ready = Invoke-SyntheticRunner 'ready' $false $both
    Check ($ready.Code -eq 0 -and (Test-Path -LiteralPath "$($ready.Marks)\windows") -and (Test-Path -LiteralPath "$($ready.Marks)\linux")) "with a usable compiler both groups run ($($ready.Code)) $($ready.Text)"
    Check ((Test-Path -LiteralPath "$($ready.Marks)\linux") -and (Get-Content -Raw -LiteralPath "$($ready.Marks)\linux").Trim() -match '^clang') 'a child process of a group worker sees the selected compiler'
    Check (@([regex]::Matches($ready.Text, 'Linux toolchain: WSL distribution')).Count -eq 1) 'the compiler is proven once, not by each worker'
    $broken = Invoke-SyntheticRunner 'broken' $true $both
    Check ($broken.Code -ne 0 -and -not (Test-Path -LiteralPath "$($broken.Marks)\windows") -and -not (Test-Path -LiteralPath "$($broken.Marks)\linux")) "with no usable compiler no group starts, the Windows one neither ($($broken.Code))"
    Check ($broken.Text -match 'Linux toolchain: .*sos-absent-clang was not found' -and $broken.Text -match 'No group was started; these need it: linux-compile') "the failure names the compiler and the groups $($broken.Text)"
    $windows = Invoke-SyntheticRunner 'windows' $true @('-Filter', 'long-windows')
    Check ($windows.Code -eq 0 -and (Test-Path -LiteralPath "$($windows.Marks)\windows") -and $windows.Text -notmatch 'Linux toolchain') "a Windows only selection runs and asks nothing of Linux ($($windows.Code)) $($windows.Text)"
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}

Write-Output "linux toolchain tests: $checks checks, $failures failed"
if ($failures) { exit 1 }
exit 0
