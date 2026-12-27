# How the test runner runs programs (tools\_process.ps1) and prepares a run (tools\_test_cache.ps1, tools\_harness_audit.ps1): output
# of any size, programs that hang or leave processes and files behind, and what is read, hashed and started for the fingerprints
# and the audit, counted rather than timed. The programs are synthetic; the trees are too, except where a check says otherwise.
param([switch]$ProcessesOnly)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$tools = Join-Path $root 'tools'
. (Join-Path $tools '_common.ps1')
. (Join-Path $tools '_mutation.ps1')
. (Join-Path $tools '_test_runner.ps1')
. (Join-Path $tools '_harness_audit.ps1')
. (Join-Path $tools '_test_cache.ps1')
$shell = (Get-Process -Id $PID).Path
$legacyShell = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
$failures = 0
$checks = 0
function Check([bool]$Ok, [string]$What) {
    $script:checks++
    if (-not $Ok) { $script:failures++; Write-Output "FAIL $What" }
}
function Test-Alive([int]$Id) { return [bool](Get-Process -Id $Id -ErrorAction SilentlyContinue) }
function Read-AllLines($Child, [int]$Seconds = 60) {
    $lines = New-Object System.Collections.Generic.List[string]
    $clock = [Diagnostics.Stopwatch]::StartNew()
    while (-not $Child.Finished($SosDrainMilliseconds) -and $clock.Elapsed.TotalSeconds -lt $Seconds) { $Child.WaitActivity(50); $lines.AddRange([string[]]$Child.TakeLines()) }
    return , $lines.ToArray()
}

$work = New-SosTestDirectory 'runner_performance'
$savedDrain = $SosDrainMilliseconds
$strangers = New-Object System.Collections.Generic.List[object]
try {
    $program = Join-Path $work 'child.exe'
    $compiler = Join-Path $env:SystemRoot 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
    $compiled = Invoke-TimedProgram $compiler 60 @('-nologo', '-optimize', "-out:$program", (Join-Path $PSScriptRoot 'runner_performance_child.cs'))
    if ($compiled.Code -ne 0) { throw "the synthetic program did not compile: $($compiled.Text)" }

    Write-Output 'output'
    foreach ($case in @(@{ Name = 'stdout'; Mode = 'out' }, @{ Name = 'stderr'; Mode = 'err' })) {
        $child = Start-ChildProcess (New-Object Diagnostics.ProcessStartInfo $program, "$($case.Mode) 15000") -Lines
        try {
            Check ($child.Process.WaitForExit(30000)) "a program that writes 15,000 lines to $($case.Name) ends although nobody has taken a line yet"
            $lines = Read-AllLines $child
            Check ($lines.Count -eq 15000 -and $lines[0] -like "$($case.Mode) 1 x*" -and $lines[14999] -like "$($case.Mode) 15000 x*" -and $child.ExitCode -eq 0) "all of $($case.Name) is there in its order, received $($lines.Count) lines"
        } finally { $child.Dispose() }
    }
    $plain = New-Object Diagnostics.ProcessStartInfo $program, 'out 15000'
    $plain.UseShellExecute = $false; $plain.CreateNoWindow = $true; $plain.RedirectStandardOutput = $true
    $blocked = [Diagnostics.Process]::Start($plain)
    try { Check (-not $blocked.WaitForExit(1500)) 'counterproof: the same program is held by its pipe when its output is not read as it is written' }
    finally { if (-not $blocked.HasExited) { $blocked.Kill() }; $blocked.WaitForExit(); $blocked.Dispose() }

    $both = Invoke-TimedProgram $program 60 @('both', '15000')
    Check ($both.Code -eq 7 -and ([regex]::Matches($both.Text, '(?m)^out \d+ ')).Count -eq 15000 -and ([regex]::Matches($both.Text, '(?m)^err \d+ ')).Count -eq 15000) 'both streams full at once are read whole and the exit code is kept'
    $child = Start-ChildProcess (New-Object Diagnostics.ProcessStartInfo $program, 'raw 3000000') -Lines
    try { $lines = Read-AllLines $child; Check ($lines.Count -eq 1 -and $lines[0].Length -eq 3000000) 'output without a line end arrives whole' } finally { $child.Dispose() }
    $child = New-Object SosChildProcess (New-Object Diagnostics.ProcessStartInfo $program, 'out 60000'), $false, $true, 1000000
    try {
        Check ($child.Wait(60000, 5000) -and $child.Output.Length -lt 1100000 -and $child.Output.StartsWith('out 1 ') -and $child.Output -match 'characters of output left out' -and $child.Output.TrimEnd() -match 'out 60000 x+$') 'text beyond the limit keeps its beginning and its end and says what is missing'
    } finally { $child.Dispose() }
    $kept = New-Object SosKeptLines 100, 1000000, 'FAIL'
    $kept.AddRange([string[]]@(1..5000 | ForEach-Object { if ($_ -eq 2500) { 'FAIL in the middle' } else { "line $_" } }))
    $short = $kept.ToArray()
    Check ($kept.Count -eq 5000 -and $short.Count -lt 110 -and $short[0] -eq 'line 1' -and $short[-1] -eq 'line 5000' -and $short -contains 'FAIL in the middle' -and @($short -match 'lines left out').Count -eq 2) 'a bounded list keeps the first, the last and the deciding lines'

    Write-Output 'processes'
    $SosDrainMilliseconds = 700
    $child = Start-ChildProcess (New-Object Diagnostics.ProcessStartInfo $program, 'hold 60')
    try {
        Check ($child.Wait(20000, $SosDrainMilliseconds) -and $child.Seconds -lt 20) 'a program is over when it ends, although a process it started keeps the pipes open'
        $holder = [int]([regex]::Match($child.Output, 'PID (\d+)').Groups[1].Value)
        Check ($child.Held -contains $holder -and (Get-HeldPipeText $child) -match "PID $holder" -and $child.ExitCode -eq 0) 'the process that kept them is named'
    } finally { $child.Dispose() }
    Start-Sleep -Milliseconds 200
    Check (-not (Test-Alive $holder)) 'and it is ended with the group of its program'
    $child = Start-ChildProcess (New-Object Diagnostics.ProcessStartInfo $program, 'hold 60') -KeepDescendants
    try {
        $null = $child.Wait(20000, $SosDrainMilliseconds)
        $holder = [int]([regex]::Match($child.Output, 'PID (\d+)').Groups[1].Value)
        $stopped = @(Stop-LeftProcesses $child)
        Check ($stopped.Count -eq 1 -and $stopped[0] -match "PID $holder" -and -not (Test-Alive $holder)) 'what a group left running is ended and named'
    } finally { $child.Dispose() }

    $SosDrainMilliseconds = $savedDrain
    $stranger = [Diagnostics.Process]::Start((New-Object Diagnostics.ProcessStartInfo $program, 'sleep 120' -Property @{ UseShellExecute = $false; CreateNoWindow = $true }))
    $strangers.Add($stranger)
    $own = Join-Path $work 'own'
    $null = [IO.Directory]::CreateDirectory($own)
    $savedTemp = $env:TEMP, $env:TMP
    $env:TEMP, $env:TMP = $own, $own
    try { $hung = Invoke-TimedProgram $program 2 @('hang', '120') -ReturnTimeout } finally { $env:TEMP, $env:TMP = $savedTemp }
    $descendant = [int]([regex]::Match($hung.Partial, 'begun PID (\d+)').Groups[1].Value)
    Check ($hung.TimedOut -and $hung.Code -eq 124 -and $descendant -gt 0) 'a program that hangs is a timeout and what it printed is kept'
    Check (-not (Test-Alive $descendant)) 'the process it had started is ended too'
    Check ($hung.Partial.Contains($own) -and @(Get-ChildItem -LiteralPath $own -Force).Count -eq 0) 'the files it left in its temp folder are removed'
    Check (Test-Alive $stranger.Id) 'a process of somebody else with the same name keeps running'

    $mutant = Join-Path $work 'mutant.exe'
    $build = { Copy-Item -LiteralPath $program -Destination $mutant; $global:LASTEXITCODE = 0 }
    ${function:Invoke-RealProgram} = ${function:Invoke-TimedProgram}
    $script:mutantArguments = @()
    function Invoke-TimedProgram([string]$File, [int]$Seconds = 60, [string[]]$Arguments = @(), [switch]$ReturnTimeout) { Invoke-RealProgram $File $Seconds $script:mutantArguments -ReturnTimeout:$ReturnTimeout }
    $script:mutantArguments = 'hang', '120'
    $output = @(Test-MutationDetected 'hangs' $build $mutant 2 6>&1)
    Check ($output -contains $false -and "$output" -match 'timed out after 2 s' -and "$output" -match 'begun PID') 'a mutation that hangs is a failure of the harness, not a detection, and its output is shown'
    $script:mutantArguments = 'residue', '0'
    $output = @(Test-MutationDetected 'fails' $build $mutant 20 6>&1)
    Check ($output -contains $true) 'a mutation the test rejects is detected'
    ${function:Invoke-TimedProgram} = ${function:Invoke-RealProgram}
    $residue = Join-Path ([IO.Path]::GetTempPath()) 'residue.txt'
    Check (Test-Path -LiteralPath $residue) 'what a program that ended by itself left stays where the residue check finds it'
    [IO.File]::Delete($residue)

    $child = Start-ChildProcess (New-Object Diagnostics.ProcessStartInfo $program, 'out 2000000') -Lines
    try {
        while ($child.TakeLines().Count -eq 0) { $child.WaitActivity(50) }
        $child.Process.Kill()
        $null = Read-AllLines $child
        Check ($child.Finished(1000) -and $child.ExitCode -ne 0) 'a program that dies while its output is read is finished with its own exit code'
    } finally { $child.Dispose() }
    $several = @(foreach ($number in 1..4) { Start-ChildProcess (New-Object Diagnostics.ProcessStartInfo $program, "out $(4000 + $number)") -Lines })
    try {
        $counts = @(foreach ($one in $several) { (Read-AllLines $one).Count })
        Check (($counts -join ',') -eq '4001,4002,4003,4004') "programs beside each other keep their output apart, received $($counts -join ',')"
    } finally { foreach ($one in $several) { $one.Dispose() } }

    $savedSlots = @($env:SOS_TEST_SESSION, $env:SOS_COMPILE_SLOTS)
    $env:SOS_TEST_SESSION, $env:SOS_COMPILE_SLOTS = "runner-performance-$PID", '1'
    try {
        $slot = Get-CompileSlots
        $refused = try { $null = Invoke-CompilerJobs @(@{ Exe = (Join-Path $work 'absent.exe'); Arguments = @('x'); What = 'absent' }); $false } catch { $true }
        Check ($refused -and $slot.WaitOne(0)) 'a compiler that cannot be started gives its compile slot back'
        $slot.Dispose()
    } finally { $env:SOS_TEST_SESSION, $env:SOS_COMPILE_SLOTS = $savedSlots }

    $lockedFolder = New-SosTestDirectory 'locked'
    $locked = Join-Path $lockedFolder 'held.bin'
    $owner = Start-ChildProcess (New-Object Diagnostics.ProcessStartInfo $program, "lock 120 `"$locked`"") -Lines
    $savedAttempts = $script:SosRemoveAttempts
    try {
        while ($owner.TakeLines().Count -eq 0) { $owner.WaitActivity(50) }
        $script:SosRemoveAttempts = 2
        $said = @(& { try { Remove-SosTestDirectory $lockedFolder } catch { "THROWN $($_.Exception.Message)" } } 6>&1 | ForEach-Object { "$_" }) -join "`n"
        Check ($said -match 'THROWN' -and $said -match 'held\.bin' -and $said -match "PID $($owner.Process.Id)") "a removal that fails names the file and the process that has it open: $said"
    } finally { $script:SosRemoveAttempts = $savedAttempts; $null = $owner.Stop(5000); $owner.Dispose(); Remove-SosTestDirectory $lockedFolder }
    Check (-not (Test-Path -LiteralPath $lockedFolder)) 'once that process ended the folder is removed'

    $env:SOS_TEST_CACHE = Join-Path $work 'types'
    $importer = "`$ErrorActionPreference = 'Stop'; . '$tools\_process.ps1'; Import-ProcessTypes; [SosContent]::TextDigest('abc')"
    $expected = 'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad'
    $importArguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-Command', $importer)
    $first = Invoke-TimedProgram $shell 60 $importArguments
    $assembly = @(Get-ChildItem -LiteralPath (Join-Path $env:SOS_TEST_CACHE 'types') -File)
    Check ($first.Text.Trim() -eq $expected -and $assembly.Count -eq 1) "the runner types are compiled once and kept, received $($first.Text)"
    $bytes = [IO.File]::ReadAllBytes($assembly[0].FullName)
    $bytes[$bytes.Length - 100] = $bytes[$bytes.Length - 100] -bxor 255
    [IO.File]::WriteAllBytes($assembly[0].FullName, $bytes)
    $repaired = Invoke-TimedProgram $shell 60 $importArguments
    Check ($repaired.Text.Trim() -eq $expected -and [BitConverter]::ToString([IO.File]::ReadAllBytes($assembly[0].FullName)) -ne [BitConverter]::ToString($bytes)) 'a damaged copy is not loaded: it is compiled again and replaced'
    Remove-Item Env:SOS_TEST_CACHE

    Write-Output 'scripts and leftovers'
    $inner = Join-Path $work 'inner.ps1'
    $outer = Join-Path $work 'outer.ps1'
    # As the nested test scripts do: they load the helpers again, and those skip _process.ps1, whose functions are already there.
    $loads = "Set-StrictMode -Version Latest`n. '$tools\_common.ps1'`n. '$tools\_mutation.ps1'"
    [IO.File]::WriteAllText($inner, "$loads`n(Invoke-TimedProgram '$program' 30 'out 1').Code")
    [IO.File]::WriteAllText($outer, "`$ErrorActionPreference = 'Stop'`n$loads`n& '$inner'")
    $nested = Invoke-TimedProgram $shell 60 @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $outer)
    Check ($nested.Code -eq 0 -and $nested.Text.Trim() -eq '0') "a test script started by another one runs programs, received $($nested.Code): $($nested.Text)"

    $parent = Join-Path $work 'leftovers'
    foreach ($round in 'first', 'second') {
        $folder = Join-Path $parent 'run'
        $null = [IO.Directory]::CreateDirectory((Join-Path $folder 'same'))
        [IO.File]::WriteAllText((Join-Path $folder 'same\both.txt'), $round)
        [IO.File]::WriteAllText((Join-Path $folder "same\$round.txt"), $round)
        [IO.File]::WriteAllText((Join-Path $folder 'same.log'), $round)
        $failed = ''
        try { foreach ($entry in [IO.Directory]::GetFileSystemEntries($folder)) { Move-LeftEntry $entry (Join-Path $parent (Split-Path $entry -Leaf)) }; [IO.Directory]::Delete($folder) } catch { $failed = $_.Exception.Message }
        Check (-not $failed) "what the $round program left is moved up: $failed"
    }
    $kept = @([IO.Directory]::GetFiles($parent, '*', 'AllDirectories') | ForEach-Object { $_.Substring($parent.Length + 1) } | Sort-Object) -join ','
    Check ($kept -eq 'same.log,same\both.txt,same\first.txt,same\second.txt' -and [IO.File]::ReadAllText((Join-Path $parent 'same\both.txt')) -eq 'second') "two programs that leave the same names are both seen, received $kept"

    . (Join-Path $tools '_android_adb.ps1')
    $script:Adb = $env:ComSpec
    $script:DeviceSerial = ''
    $AdbTimeoutSeconds = 30
    $seen = [Text.Encoding]::UTF8.GetString((Invoke-Adb @('/d', '/c', 'echo', '%TEMP%')).Bytes).Trim()
    Check ($seen -eq (Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'Temp')) "adb, and the server it may start, never get the test's temp folder, received $seen"

    if ($ProcessesOnly) { return }
    if (Test-Path -LiteralPath $legacyShell) {
        $other = Invoke-TimedProgram $legacyShell 240 @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $PSCommandPath, '-ProcessesOnly')
        Check ($other.Code -eq 0 -and $other.Text -match '\d+ checks, 0 failed') "programs run the same way in Windows PowerShell 5.1: $(@($other.Text -split "`r?`n" | Where-Object { $_ -match 'FAIL|rror' } | Select-Object -First 5) -join ' ')"
    }

    Write-Output 'fingerprints'
    $fixture = Join-Path $work 'repo'
    function Set-Fixture([string]$Relative, [string]$Text) {
        $path = Join-Path $fixture $Relative
        $null = [IO.Directory]::CreateDirectory((Split-Path $path -Parent))
        [IO.File]::WriteAllText($path, $Text)
    }
    $groups = @(1..30 | ForEach-Object { "g$_" })
    Set-Fixture 'tools/_common.ps1' '# common'
    Set-Fixture 'src/a.cpp' '#include "a.h"'
    Set-Fixture 'src/a.h' '#define A 1'
    Set-Fixture 'tests/shared_tests.cpp' '#include "deep_tests.cpp"'
    Set-Fixture 'tests/deep_tests.cpp' 'int deep;'
    foreach ($name in $groups) {
        Set-Fixture "tools/test_$name.ps1" ". (Join-Path `$PSScriptRoot '_common.ps1')`ncompile 'tests/${name}_tests.cpp'"
        Set-Fixture "tests/${name}_tests.cpp" "#include `"shared_tests.cpp`"`nint $name;"
    }
    $script:Listings = 0
    function Invoke-GitText([string]$Root, [string[]]$Arguments) {
        $script:Listings++
        if ($Arguments -contains '-s') { return '' }
        return ((@([IO.Directory]::GetFiles($Root, '*', 'AllDirectories') | ForEach-Object { $_.Substring($Root.Length + 1).Replace('\', '/') } | Sort-Object)) -join [string][char]0) + [char]0
    }
    $script:Compiler = 't1'
    $alone = [pscustomobject]@{ Resources = @(); Alone = $false }
    function Get-Prints([string[]]$Names, [switch]$Again) {
        if (-not $Again) { Reset-CacheMemo; $script:TreeManifestMemo = $null }
        $script:EnvironmentMemo = @{ host = 'h'; toolchain = $script:Compiler; python = 'p'; dependencies = 'd'; evidence = 'e'; wsl = 'w'; gpu = 'g'; cpu = 'c' }
        $prints = [ordered]@{}
        foreach ($name in $Names) {
            $seed = Join-Path $fixture "tools\test_$name.ps1"
            $block = "Invoke-Helper 'test_$name.ps1' 'host'"
            $prints[$name] = Get-GroupFingerprint $fixture $name 'host' $block @($seed) (Get-GroupCachePolicy $name 'host' $alone $block @([IO.File]::ReadAllText($seed))) 'r'
        }
        return $prints
    }
    function Get-Work([scriptblock]$Body) {
        $start = @([SosContent]::Hashed, [SosContent]::Scanned, $script:Listings)
        $null = & $Body
        return [pscustomobject]@{ Hashed = [SosContent]::Hashed - $start[0]; Scanned = [SosContent]::Scanned - $start[1]; Listings = $script:Listings - $start[2] }
    }
    $count = @([IO.Directory]::GetFiles($fixture, '*', 'AllDirectories')).Count
    $one = Get-Work { Get-Prints @('g1') }
    $every = Get-Work { Get-Prints $groups }
    $again = Get-Work { Get-Prints $groups -Again }
    Check ($every.Listings -eq 2 -and $one.Listings -eq 2) "the tree is listed once whatever the number of groups, received $($every.Listings) listings"
    Check ($every.Scanned -le $count -and $every.Hashed -le 2 * $count) "no file is searched twice for 30 groups that share theirs: $($every.Scanned) of $count files searched, $($every.Hashed) contents hashed"
    Check ($one.Scanned -lt $every.Scanned) "one group does not pay for the others: $($one.Scanned) files searched, $($every.Scanned) for all"
    Check ($again.Hashed -eq 0 -and $again.Scanned -eq 0 -and $again.Listings -eq 0) 'the fingerprints of the same tree made again read nothing'

    $base = Get-Prints $groups
    function Get-Changed { $now = Get-Prints $groups; return @($groups | Where-Object { $now[$_].Key -ne $base[$_].Key }).Count }
    function Test-Change([string]$Relative, [string]$Text, [int]$Expected, [string]$What) {
        $path = Join-Path $fixture $Relative
        $old = if (Test-Path -LiteralPath $path) { [IO.File]::ReadAllText($path) } else { $null }
        if ($Text) { Set-Fixture $Relative $Text } else { [IO.File]::Delete($path) }
        $changed = Get-Changed
        Check ($changed -eq $Expected) "$What changes $Expected of 30 groups, received $changed"
        if ($null -eq $old) { [IO.File]::Delete($path) } else { Set-Fixture $Relative $old }
    }
    Check ((Get-Changed) -eq 0) 'the same tree gives the same keys'
    Test-Change 'src/a.cpp' '#include "b.h"' 30 'a source of the program'
    Test-Change 'src/a.h' '#define A 2' 30 'a header'
    Test-Change 'tests/g7_tests.cpp' 'int other;' 1 'the test program of one group'
    Test-Change 'tests/deep_tests.cpp' 'int deeper;' 30 'a file included through another one'
    Test-Change 'tools/test_g7.ps1' "'changed'" 1 'the script of one group'
    Test-Change 'tools/_common.ps1' '# other' 30 'a library every script loads'
    Test-Change 'src/new.cpp' 'int added;' 30 'a new file'
    Test-Change 'src/a.h' '' 30 'a removed file'
    [IO.File]::Move((Join-Path $fixture 'src\a.h'), (Join-Path $fixture 'src\renamed file.h'))
    Check ((Get-Changed) -eq 30) 'a renamed file, with a space in its new name, changes every key'
    [IO.File]::Move((Join-Path $fixture 'src\renamed file.h'), (Join-Path $fixture 'src\a.h'))
    $script:Compiler = 't2'
    Check ((Get-Changed) -eq 30) 'another compiler changes every key'
    $script:Compiler = 't1'
    $env:SOS_RUNNER_PERFORMANCE = '1'
    Check ((Get-Changed) -eq 30) 'a setting of the environment changes every key'
    Remove-Item Env:SOS_RUNNER_PERFORMANCE
    Check ((Get-Changed) -eq 0) 'and with everything put back the keys are the first ones'

    $source = Join-Path $fixture 'src\a.h'
    $manifest = Get-TreeManifest $fixture -Refresh
    Check (Test-TreeUntouched $manifest) 'a tree nobody wrote to is untouched'
    $written = [IO.File]::GetLastWriteTimeUtc($source)
    [IO.File]::WriteAllText($source, '#define B 1')
    [IO.File]::SetLastWriteTimeUtc($source, $written)
    Check ((Get-Item -LiteralPath $source).Length -eq 11 -and [IO.File]::GetLastWriteTimeUtc($source) -eq $written -and (Get-Changed) -eq 30) 'a change that keeps size and write time changes the keys'
    Check (-not (Test-TreeUntouched $manifest)) 'and the tree is not untouched'
    $digest = Get-FileDigest $source
    [IO.File]::WriteAllText($source, '#define C 1')
    [IO.File]::SetLastWriteTimeUtc($source, $written)
    Check ((Get-FileDigest $source) -ne $digest) 'nor is a remembered digest used for it'
    [IO.File]::WriteAllText($source, '#define A 1')
    Check ((Get-Changed) -eq 0) 'the first content gives the first keys'

    $fakeBin = Join-Path $work 'bin dir'
    $null = [IO.Directory]::CreateDirectory($fakeBin)
    $fakeCompiler = Join-Path $fakeBin 'clang++.exe'
    [IO.File]::WriteAllBytes($fakeCompiler, [IO.File]::ReadAllBytes($program) + [byte]1)
    $stamp = [IO.File]::GetLastWriteTimeUtc($fakeCompiler)
    $identity = Get-ToolchainIdentity $fakeCompiler
    [IO.File]::WriteAllBytes($fakeCompiler, [IO.File]::ReadAllBytes($program) + [byte]2)
    [IO.File]::SetLastWriteTimeUtc($fakeCompiler, $stamp)
    Check ((Get-ToolchainIdentity $fakeCompiler) -ne $identity) 'a compiler replaced by one of the same size and time is another toolchain'

    $print = (Get-Prints @('g1'))['g1']
    $manifest = Get-TreeManifest $fixture
    $printAgain = { (Get-Prints @('g1') -Again)['g1'] }
    Check (Test-InputsKept $manifest $print $printAgain) 'a result whose inputs did not change while it ran is kept'
    Set-Fixture 'src/added.cpp' 'int added;'
    Check (-not (Test-InputsKept $manifest $print $printAgain)) 'a file added meanwhile makes the result useless for later runs'
    [IO.File]::Delete((Join-Path $fixture 'src\added.cpp'))
    Set-Fixture 'tests/g2_tests.cpp' 'int two;'
    Check (Test-InputsKept $manifest $print $printAgain) 'a change to the test program of another group does not'
    Set-Fixture 'tests/g1_tests.cpp' 'int one;'
    Check (-not (Test-InputsKept $manifest $print $printAgain)) 'a change to its own does'
    Set-Fixture 'tests/g1_tests.cpp' "#include `"shared_tests.cpp`"`nint g1;"
    ${function:Get-RealSources} = ${function:Get-TestSources}
    function Get-TestSources([string]$Root, $Entries) { Set-Fixture 'tests/g1_tests.cpp' 'int late;'; Get-RealSources $Root $Entries }
    $late = (Get-Prints @('g1'))['g1']
    Check (-not $late.Key -and $late.Why -match 'g1_tests\.cpp changed while') "a file written while the fingerprints are made gives no key: $($late.Why)"
    ${function:Get-TestSources} = ${function:Get-RealSources}

    Write-Output 'audit'
    . (Join-Path $tools '_test_cache.ps1')
    $scripts = @(Get-AuditScriptPaths $root)
    $listed = @((Invoke-GitText $root @('ls-files', '--cached', '--others', '--exclude-standard', 'tools/test_*.ps1', 'tests/*.ps1')) -split "`n" | Where-Object { $_ -and (Test-Path -LiteralPath (Join-Path $root $_)) -and $_ -notmatch '^tests/.*/' } | ForEach-Object { Split-Path $_ -Leaf })
    $missed = @($listed | Where-Object { @($scripts | ForEach-Object { Split-Path $_ -Leaf }) -notcontains $_ })
    Check ($listed.Count -gt 100 -and $missed.Count -eq 0) "the audit covers every test script of the repository ($($scripts.Count)), missed: $($missed -join ', ')"
    $libraries = @(Get-ChildItem -LiteralPath $tools -Filter '_*.ps1' -File).Count
    $parsed = [SosScriptTree]::Parsed
    $reports = New-Object System.Collections.Generic.List[int]
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $findings = @(Invoke-HarnessAudit $root $scripts $null { param($done, $total) $reports.Add($total) })
    $auditSeconds = $clock.Elapsed.TotalSeconds
    $parsed = [SosScriptTree]::Parsed - $parsed
    Check ($findings.Count -eq 0) "the scripts of the repository have no stale reference: $(@($findings | Select-Object -First 3 | ForEach-Object { Format-AuditFinding $_ }) -join '; ')"
    Check ($parsed -ge $scripts.Count -and $parsed -le $scripts.Count + $libraries + 5) "each script is parsed once: $parsed parses for $($scripts.Count) scripts and $libraries libraries"
    Check ($reports.Count -eq $scripts.Count -and $reports[0] -eq $scripts.Count) 'the audit reports its progress for every script'

    Write-Output 'runner'
    # The preparation of a real run with three groups: nothing is started, and what it reads does not depend on the other groups.
    $info = New-Object Diagnostics.ProcessStartInfo $shell, (ConvertTo-ArgumentString @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $tools 'test.ps1'), '-PrepareOnly', '-Filter', 'pit-unlock,controller-icons,cheats'))
    $info.EnvironmentVariables['SOS_VALIDATION_CHILD'] = '1'
    $info.EnvironmentVariables['SOS_TEST_HISTORY'] = Join-Path $work 'timings.json'
    $prepared = Invoke-CapturedProcess $info 120
    $facts = @{}
    foreach ($field in ([regex]::Match($prepared.Out, 'PREPARATION\|([^\r\n]+)').Groups[1].Value -split '\|')) { $name, $value = $field -split '=', 2; $facts[$name] = [double]::Parse("0$value", [Globalization.CultureInfo]::InvariantCulture) }
    Check ($prepared.Code -eq 0 -and $prepared.Out -match 'no group was run' -and $prepared.Out -notmatch '==>') "the preparation alone runs no group: $($prepared.Err)"
    Check ($facts['groups'] -eq 3 -and $facts['scripts'] -eq 3 -and $facts['git'] -eq 2 -and $facts['records'] -le 3) "three groups cost three scripts, two listings and their own records: $($facts['scripts']), $($facts['git']), $($facts['records'])"
    $refused = New-Object Diagnostics.ProcessStartInfo $shell, (ConvertTo-ArgumentString @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $tools 'test.ps1'), '-PrepareOnly'))
    $refused.EnvironmentVariables['SOS_VALIDATION_CHILD'] = '1'
    Check ((Invoke-CapturedProcess $refused 60).Code -ne 0) 'the preparation is measured for named groups only'

    # The runner on a copy whose groups are synthetic: a noisy one that leaves a process, and one that fails and leaves a file.
    $copy = Join-Path $work 'runner\tools'
    $suites = Join-Path $work 'suites'
    $runnerTemp = Join-Path $work 'temp'
    foreach ($folder in $copy, $suites, $runnerTemp) { $null = [IO.Directory]::CreateDirectory($folder) }
    foreach ($file in Get-ChildItem -LiteralPath $tools -File | Where-Object { $_.Name -like '_*.ps1' -or $_.Name -like 'Test*.cs' }) { Copy-Item -LiteralPath $file.FullName -Destination $copy }
    $text = [IO.File]::ReadAllText((Join-Path $tools 'test.ps1'))
    $start = $text.IndexOf('$steps = @(')
    $steps = "`$steps = @(`n    @{ Name = 'noisy'; Scope = 'host'; Title = 'synthetic'; Block = { `$null = Invoke-Native '$program' @('out', '15000'); Get-GroupResult (Invoke-Native '$program' @('hold', '90')) 'host' 'noisy' } },`n" +
        "    @{ Name = 'untidy'; Scope = 'host'; Title = 'synthetic'; Block = { while (-not (Select-String -LiteralPath '{LOG}' -Pattern '^PASS' -Quiet -ErrorAction SilentlyContinue)) { Start-Sleep -Milliseconds 100 }; Get-GroupResult (Invoke-Native '$program' @('residue')) 'host' 'untidy' } }"
    foreach ($mode in @(@{ Name = 'workers'; Arguments = @('-TestJobs', '2') }, @{ Name = 'one process'; Arguments = @('-Sequential') })) {
        $logs = Join-Path $suites ($mode.Name -replace ' ', '')
        # The second group waits for the end of the first: its residue stops the run.
        $runner = $text.Substring(0, $start) + $steps.Replace('{LOG}', (Join-Path $logs 'noisy.log')) + $text.Substring($text.IndexOf("`n)", $start))
        [IO.File]::WriteAllText((Join-Path $copy 'test.ps1'), $runner, (New-Object Text.UTF8Encoding($true)))
        $info = New-Object Diagnostics.ProcessStartInfo $shell, (ConvertTo-ArgumentString (@('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $copy 'test.ps1'), '-Filter', 'noisy,untidy') + $mode.Arguments))
        foreach ($pair in @{ SOS_VALIDATION_CHILD = '1'; SOS_VALIDATION_SUITES = $logs; SOS_TEST_CACHE_MODE = 'off'; SOS_TEST_HISTORY = (Join-Path $work 'timings.json'); TEMP = $runnerTemp; TMP = $runnerTemp }.GetEnumerator()) { $info.EnvironmentVariables[$pair.Key] = $pair.Value }
        $run = Invoke-CapturedProcess $info 120
        $noisyLog = @([IO.File]::ReadAllLines((Join-Path $logs 'noisy.log')))
        $holder = [int]([regex]::Match(($noisyLog -match '^PID ' -join ''), '\d+').Value)
        Check (@($noisyLog -like 'out *').Count -eq 15000 -and $noisyLog -contains 'PASS') "$($mode.Name): the log of a noisy group is complete, received $(@($noisyLog -like 'out *').Count) lines"
        Check ($run.Out.Length -lt 20000) "$($mode.Name): and its output does not fill the console, $($run.Out.Length) characters"
        Check ($holder -gt 0 -and -not (Test-Alive $holder) -and "$noisyLog" -match "ended what the program left running: child \(PID $holder\)") "$($mode.Name): the process it left is ended and named"
        Check ($run.Code -eq (Get-SafetyExitCode) -and $run.Out -match 'SAFETY-STOP') "$($mode.Name): residue still stops the run, exit code $($run.Code)"
        Check ($run.Out -match 'FAIL: untidy exited with 1: \[fail\] the first cause; then test residue left in') "$($mode.Name): the failure that came first is reported before the residue"
        if ($mode.Name -eq 'workers') {
            $shown = @([regex]::Matches($run.Out, '(?m)^@@sos-running\|((?!preparing)[^\r\n]*)') | ForEach-Object { $_.Groups[1].Value })
            Check ($shown -contains 'noisy, untidy' -and $shown[-1] -eq 'untidy') "the run says which groups are running, also after one of them ended: $($shown -join '; ')"
        }
        $residues = @([IO.Directory]::GetFiles($runnerTemp, 'residue.txt', 'AllDirectories'))
        Check ($residues.Count -eq 1) "$($mode.Name): the residue is left where it is for the inspection, received $($residues.Count)"
        foreach ($left in [IO.Directory]::GetDirectories($runnerTemp)) { [IO.Directory]::Delete($left, $true) }
    }
    Write-Output ("preparation of three groups: {0:0.0} s; audit of {1} scripts: {2:0.0} s" -f $facts['seconds'], $scripts.Count, $auditSeconds)
} finally {
    $SosDrainMilliseconds = $savedDrain
    Remove-Item Env:SOS_RUNNER_PERFORMANCE -ErrorAction SilentlyContinue
    foreach ($stranger in $strangers) { if (-not $stranger.HasExited) { $stranger.Kill() }; $stranger.WaitForExit(); $stranger.Dispose() }
    Remove-SosTestDirectory $work -AllowSubdirectories -ClearReadOnly
    if ($ProcessesOnly) { Write-Output "runner performance tests: $checks checks, $failures failed"; exit $(if ($failures) { 1 } else { 0 }) }
}
Write-Output "runner performance tests: $checks checks, $failures failed"
if ($failures) { exit 1 }
exit 0
