# Checks of tools\_test_runner.ps1 and of the group status tools\test.ps1 reports to a validation run, with synthetic
# processes in an isolated temporary folder: no build, no device, no game.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$tools = Join-Path $PSScriptRoot '..\tools'
. (Join-Path $tools '_test_runner.ps1')
$failures = 0
$checks = 0

function Check([bool]$condition, [string]$what) {
    $script:checks++
    if (-not $condition) { $script:failures++; Write-Output "FAIL $what" }
}

# What Write-Marker prints is kept instead of reaching the terminal.
$printed = New-Object System.Collections.Generic.List[string]
function Write-Host($Object = '', $ForegroundColor = $null, [switch]$NoNewline) { $script:printed.Add("$Object") }

$temp = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\', '/')
$work = Join-Path $temp ('sos-test-runner-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null
$shell = (Get-Process -Id $PID).Path
$legacy = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
$started = New-Object System.Collections.Generic.List[object]

function New-Script([string]$Name, [string]$Code) {
    $path = Join-Path $work "$Name.ps1"
    [IO.File]::WriteAllText($path, $Code)
    return $path
}
function New-ChildInfo([string]$File, [string[]]$Arguments) {
    $info = New-Object System.Diagnostics.ProcessStartInfo($File)
    $info.Arguments = ConvertTo-ArgumentString $Arguments
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    return $info
}
function Test-Alive([int]$Id) { return [bool](Get-Process -Id $Id -ErrorAction SilentlyContinue) }

try {
    # Exit codes and argument quoting.
    Check ((Format-ExitCode 1) -eq 'exit code 1, 0x00000001') 'an ordinary exit code is shown in decimal and hex'
    Check ((Format-ExitCode -1073741819) -eq 'exit code -1073741819, 0xC0000005') 'an access violation is shown as 0xC0000005'
    Check ((ConvertTo-ArgumentString @('a b', 'plain', '', 'say "hi"', 'C:\dir with space\')) -eq '"a b" plain "" "say \"hi\"" "C:\dir with space\\"') 'arguments with spaces, quotes, empty values and a trailing backslash are quoted'

    # Result lines and group logs exist only inside a validation run.
    Write-Marker '@@sos-plan|2'
    Check ($printed.Count -eq 0 -and -not (Get-SuiteLogPath 'one')) 'outside a validation run nothing is printed and no log is named'
    $suites = Join-Path $work 'suites'
    Enable-ValidationMarkers $suites
    Check (Test-Path -LiteralPath $suites -PathType Container) 'the run''s group log folder is created'
    Check ((Split-Path (Get-SuiteLogPath 'android logs: Release/Debug') -Leaf) -eq 'android_logs_Release_Debug.log') 'a group log name keeps only safe characters'
    Write-SuiteLog 'group-a' @('first line', 'second line')
    Write-SuiteLog 'group-a' @('third line')
    Check (([IO.File]::ReadAllText((Get-SuiteLogPath 'group-a'))) -eq "first line`nsecond line`nthird line`n") 'a group log keeps every line in order'
    $culture = [Threading.Thread]::CurrentThread.CurrentCulture
    try {
        [Threading.Thread]::CurrentThread.CurrentCulture = [Globalization.CultureInfo]::GetCultureInfo('pt-BR')
        Write-ResultMarker 'result' 'windows' 'failed' 1.5 'group-a' "line one`r`nline two"
    } finally { [Threading.Thread]::CurrentThread.CurrentCulture = $culture }
    Check ($printed[-1] -eq "@@sos-result|windows|failed|1.5|group-a|$(Get-SuiteLogPath 'group-a')|line one line two") 'a result line is invariant, names its log and stays on one line'
    Enable-ValidationMarkers ''

    # The status test.ps1 gives a finished group.
    $source = [IO.File]::ReadAllText((Join-Path $tools 'test.ps1'))
    $ast = [Management.Automation.Language.Parser]::ParseInput($source, [ref]$null, [ref]$null)
    $function = $ast.Find({ param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Get-GroupStatus' }, $true)
    Check ($null -ne $function) 'test.ps1 maps a group result to a validation status'
    if ($function) {
        . ([scriptblock]::Create($function.Extent.Text))
        $script:GroupCodes = New-Object System.Collections.Generic.List[long]
        $script:GroupTimedOut = $false
        Check ((Get-GroupStatus 'PASS') -eq 'passed' -and (Get-GroupStatus 'SKIPPED') -eq 'skipped') 'PASS and SKIPPED'
        $script:GroupCodes.Add(1)
        Check ((Get-GroupStatus 'FAIL') -eq 'failed') 'an ordinary failure'
        $script:GroupCodes.Add(-1073741819)
        Check ((Get-GroupStatus 'FAIL') -eq 'crashed') 'a crash code in the group is a crash'
        $script:GroupTimedOut = $true
        Check ((Get-GroupStatus 'FAIL') -eq 'timeout') 'a group stopped at its limit is a timeout'
    }
    # The public commands keep every parameter they had and gain the platform switches.
    function Get-ParameterNames([string]$Script) {
        $parsed = [Management.Automation.Language.Parser]::ParseFile((Join-Path $tools $Script), [ref]$null, [ref]$null)
        return @($parsed.ParamBlock.Parameters | ForEach-Object { $_.Name.VariablePath.UserPath })
    }
    $buildNames = Get-ParameterNames 'build.ps1'
    $testNames = Get-ParameterNames 'test.ps1'
    $deviceNames = Get-ParameterNames 'build-android-device.ps1'
    Check (@('Run', 'Clean', 'CheckImports', 'TimeoutSeconds', 'LoaderArgs', 'Windows', 'Linux', 'Android', 'All', 'FailFast') | Where-Object { $buildNames -notcontains $_ } | ForEach-Object { $_ } | Measure-Object | ForEach-Object { $_.Count -eq 0 }) 'build.ps1 keeps its parameters and has -Windows, -Linux, -Android, -All and -FailFast'
    Check (@('TimeoutSeconds', 'Detail', 'Filter', 'List', 'Full', 'AndroidTests', 'AndroidAll', 'All', 'ValidationReport', 'SkipLinux', 'TestJobs', 'Sequential', 'FailFast', 'Preflight', 'Linux', 'Serial') | Where-Object { $testNames -notcontains $_ } | Measure-Object | ForEach-Object { $_.Count -eq 0 }) 'test.ps1 keeps its parameters and has -Linux and -Serial'
    Check (@('Serial', 'CopyOnly', 'Destination') | Where-Object { $deviceNames -notcontains $_ } | Measure-Object | ForEach-Object { $_.Count -eq 0 }) 'build-android-device.ps1 keeps -Serial, -CopyOnly and -Destination'
    Check (@(Get-ChildItem -LiteralPath $tools -Filter 'build*.ps1' -File | Where-Object { $_.Name -match 'linux|wsl|unified' }).Count -eq 0) 'no extra public script exists for Linux builds'

    # The Windows PowerShell 5.1 parser accepts the new code (no ?? ?. ternary or && pipeline chains).
    if (Test-Path -LiteralPath $legacy) {
        $paths = @('build.ps1', 'test.ps1', '_validation_project.ps1', '_preflight.ps1', '_wsl_deps.ps1') | ForEach-Object { Join-Path $tools $_ }
        $list = ($paths | ForEach-Object { "'" + ($_ -replace "'", "''") + "'" }) -join ','
        $parseText = "`$n = 0; foreach (`$p in @($list)) { `$e = `$null; [void][Management.Automation.Language.Parser]::ParseFile(`$p, [ref]`$null, [ref]`$e); `$n += @(`$e).Count }; `$n"
        $legacyErrors = & $legacy -NoProfile -NonInteractive -Command $parseText
        Check ("$legacyErrors".Trim() -eq '0') 'Windows PowerShell 5.1 parses build.ps1, test.ps1 and the validation project scripts without errors'
    }

    . (Join-Path $tools '_wsl_deps.ps1')
    $present = @(Get-MissingLinuxNeeds 'interpolation-spirv' { @{ Code = 0; Lines = @('checked') } })
    $lacking = @(Get-MissingLinuxNeeds 'interpolation-spirv' { @{ Code = 0; Lines = @('program spirv-val', 'header fmt/format.h', 'checked') } })
    $silent = @(Get-MissingLinuxNeeds 'cpu-compat' { @{ Code = -1; Lines = @() } })
    Check ($present.Count -eq 0 -and ($lacking -join '|') -ceq 'program spirv-val|header fmt/format.h' -and $silent.Count -eq 1) 'a missing Linux dependency or a distribution that does not answer is reported, never taken as present'
    foreach ($script in 'test_cpu_compat.ps1', 'test_interpolation_spirv.ps1', 'test_intel_arc_linux.ps1') {
        $text = [IO.File]::ReadAllText((Join-Path $tools $script))
        Check ($text -match "Get-MissingLinuxNeeds '" -and $text -notmatch "\[(n/a|data)\][^\r\n]*WSL") "$script fails, rather than skips, when UbuntuBuild lacks a dependency"
    }

    # The Linux command: no shell between wsl.exe and the script, so arguments reach it as they were written.
    $projectSource = [Management.Automation.Language.Parser]::ParseFile((Join-Path $tools '_validation_project.ps1'), [ref]$null, [ref]$null)
    $linuxFunction = $projectSource.Find({ param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Get-LinuxScriptCommand' }, $true)
    Check ($null -ne $linuxFunction) 'the validation project builds the WSL command of a tools script'
    if ($linuxFunction) {
        . ([scriptblock]::Create($linuxFunction.Extent.Text))
        $linuxCommand = Get-Command -Name $linuxFunction.Name -CommandType Function
        $command = & $linuxCommand @{ Name = 'UbuntuBuild'; Root = '/mnt/s/a b' } 'build.sh' @('--only', 'life*,avplayer', '')
        Check ($command.File -eq 'wsl.exe' -and ($command.Arguments -join '|') -ceq '-d|UbuntuBuild|--exec|env|SOS_VALIDATION_CHILD=1|bash|/mnt/s/a b/tools/build.sh|--only|life*,avplayer') 'the WSL command runs the script directly: no shell, the path with a space and the wildcards unchanged'
        $withEnvironment = & $linuxCommand @{ Name = 'UbuntuBuild'; Root = '/mnt/s/a' } 'build.sh' @('--test') @('SOS_TEST_CACHE_MODE=rerun', 'SOS_TEST_SESSION=run-1', '')
        Check (($withEnvironment.Arguments -join '|') -ceq '-d|UbuntuBuild|--exec|env|SOS_VALIDATION_CHILD=1|SOS_TEST_CACHE_MODE=rerun|SOS_TEST_SESSION=run-1|bash|/mnt/s/a/tools/build.sh|--test') 'the cache mode and session of the run reach the Linux script before bash, and an empty entry is dropped'
        $cacheFunction = $projectSource.Find({ param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Get-LinuxCacheEnvironment' }, $true)
        Check ($null -ne $cacheFunction) 'the validation project hands the result cache settings to the Linux step'
        if ($cacheFunction) {
            . ([scriptblock]::Create($cacheFunction.Extent.Text))
            $names = 'SOS_TEST_CACHE_MODE', 'SOS_TEST_SESSION', 'SOS_TEST_CACHE'
            $savedCache = @{}
            foreach ($name in $names) { $savedCache[$name] = [Environment]::GetEnvironmentVariable($name) }
            try {
                foreach ($name in $names) { [Environment]::SetEnvironmentVariable($name, $null) }
                Check (@(Get-LinuxCacheEnvironment $work).Count -eq 0 -or (@(Get-LinuxCacheEnvironment $work) | Where-Object { $_ -notlike 'SOS_TREE_DIGEST=*' }).Count -eq 0) 'nothing but the tree digest is passed when the run sets no cache variable'
                $env:SOS_TEST_CACHE_MODE = 'rerun'
                $env:SOS_TEST_SESSION = 'validation_2026-01-01.1'
                $passed = @(Get-LinuxCacheEnvironment $work)
                Check ($passed -contains 'SOS_TEST_CACHE_MODE=rerun' -and $passed -contains 'SOS_TEST_SESSION=validation_2026-01-01.1') 'the -Fresh mode and the session of the run are passed unchanged'
                $env:SOS_TEST_SESSION = 'bad session; rm -rf'
                Check (@(Get-LinuxCacheEnvironment $work | Where-Object { $_ -like 'SOS_TEST_SESSION=*' }).Count -eq 0) 'a session name with anything but letters, digits and ._- is not passed to the Linux shell'
                $env:SOS_TEST_CACHE = 'D:\Some Folder\cache'
                Check (@(Get-LinuxCacheEnvironment $work) -contains 'SOS_TEST_CACHE=/mnt/d/Some Folder/cache') 'a custom cache folder is passed as the Linux path of the same folder'
                $env:SOS_TEST_CACHE_MODE = 'off'
                Check (@(Get-LinuxCacheEnvironment $work | Where-Object { $_ -like 'SOS_TREE_DIGEST=*' }).Count -eq 0) 'with the cache off no tree digest is computed or passed'
            } finally { foreach ($name in $names) { [Environment]::SetEnvironmentVariable($name, $savedCache[$name]) } }
        }
        $env:WSL_UTF8 = '1'
        $registered = @(try { & wsl.exe -l -q 2>$null | ForEach-Object { ("$_" -replace '[^\x20-\x7E]', '').Trim() } } catch { @() })
        if ($registered -contains 'UbuntuBuild') {
            New-Item -ItemType Directory -Path (Join-Path $work 'tools') | Out-Null
            [IO.File]::WriteAllText((Join-Path $work 'tools\args.sh'), "printf '[%s]\n' ""`$@""`necho ""child=`${SOS_VALIDATION_CHILD:-}""`nexit 7`n")
            $linuxRoot = (Invoke-Wsl @('-d', 'UbuntuBuild', '--exec', 'wslpath', '-u', $work)).Lines | Select-Object -First 1
            $run = Invoke-Wsl (& $linuxCommand @{ Name = 'UbuntuBuild'; Root = $linuxRoot } 'args.sh' @('--only', 'a b*,c', 'x"y')).Arguments
            Check ($run.Code -eq 7 -and ($run.Lines -join '|') -ceq '[--only]|[a b*,c]|[x"y]|child=1') 'a real WSL run keeps spaces, wildcards and quotes of the arguments, marks the child and returns the script exit code'
        } else { Write-Output 'SKIPPED: the WSL distribution UbuntuBuild is not registered (the WSL argument check)' }
    }

    # -AndroidTests -Filter: Android groups first, then the FEX programs a shared feature name runs on the device.
    $resolver = $ast.Find({ param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Resolve-AndroidFilter' }, $true)
    $programsAssignment = $ast.Find({ param($node) $node -is [Management.Automation.Language.AssignmentStatementAst] -and $node.Left.Extent.Text -eq '$fexPrograms' }, $true)
    Check ($null -ne $resolver -and $null -ne $programsAssignment) 'test.ps1 resolves -AndroidTests -Filter names to groups and FEX programs'
    if ($resolver -and $programsAssignment) {
        . ([scriptblock]::Create($programsAssignment.Extent.Text))
        . ([scriptblock]::Create($resolver.Extent.Text))
        $names = @('android-fex', 'android-link', 'mobile-launcher')
        $hooks = Resolve-AndroidFilter @('native-hooks') $names $fexPrograms
        Check (($hooks.Groups -join ',') -eq 'android-fex' -and ($hooks.Fex -join ',') -eq 'hooks,hook-execution,patch-execution' -and $hooks.Unmatched.Count -eq 0) 'native-hooks runs the hook and patch programs of android-fex'
        $whole = Resolve-AndroidFilter @('android-fex') $names $fexPrograms
        Check (($whole.Groups -join ',') -eq 'android-fex' -and $null -eq $whole.Fex) 'android-fex runs every FEX program'
        $everyAndroid = Resolve-AndroidFilter @('android-*') $names $fexPrograms
        Check (($everyAndroid.Groups -join ',') -eq 'android-fex,android-link' -and $null -eq $everyAndroid.Fex) 'a pattern that names Android groups never restricts android-fex'
        $mixed = Resolve-AndroidFilter @('android-link', 'cheats', 'skip-dialogue') $names $fexPrograms
        Check (($mixed.Groups -join ',') -eq 'android-link,android-fex' -and ($mixed.Fex -join ',') -eq 'cheats,skip-dialogue') 'a group and two features run that group and only those programs'
        $wholeAndFeature = Resolve-AndroidFilter @('cheats', 'android-fex') $names $fexPrograms
        Check ($null -eq $wholeAndFeature.Fex -and ($wholeAndFeature.Groups -join ',') -eq 'android-fex') 'naming the whole group wins over a program'
        $none = Resolve-AndroidFilter @('validation', 'cheats') $names $fexPrograms
        Check (($none.Unmatched -join ',') -eq 'validation' -and ($none.Fex -join ',') -eq 'cheats') 'a name that is neither an Android group nor a FEX feature is reported, not run as a Windows group'
        $coveredPrograms = @($fexPrograms.Values | ForEach-Object { $_ -split ',' } | Sort-Object -Unique)
        $fexSource = [IO.File]::ReadAllText((Join-Path $tools 'test_android_fex.ps1'))
        Check (@($coveredPrograms | Where-Object { -not [regex]::IsMatch($fexSource, "Name = '$([regex]::Escape($_))'") }).Count -eq 0) 'every program the aliases name exists in test_android_fex.ps1'
    }
    Check ($source.Contains('Invoke-Helper ''test_android_fex.ps1'' ''host'' @(if ($env:SOS_FEX_ONLY) { ''-Only''; $env:SOS_FEX_ONLY })')) 'the android-fex group passes the selected FEX programs to test_android_fex.ps1 -Only'
    $native = $ast.Find({ param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Invoke-Native' }, $true)
    $nativeText = if ($native) { $native.Extent.Text } else { '' }
    Check ($nativeText.Contains('Set-ChildEnvironment $info $File') -and $nativeText.Contains('SosOwner') -and $nativeText.Contains('Stop-NativeTree $process')) 'test.ps1 starts groups with the child environment and stops only their own tree'
    $stopFunction = $ast.Find({ param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Stop-GroupWorkers' }, $true)
    $stopText = if ($stopFunction) { $stopFunction.Extent.Text } else { '' }
    Check ($nativeText.Contains('Test-GroupCancelled') -and $nativeText.Contains('$script:CancelMarker')) 'a group program stops when the run asks the worker to cancel, and the worker leaves through its own cleanup'
    Check ($stopText -match 'CancelFile' -and $stopText -match 'CancelGraceSeconds' -and $stopText.IndexOf('CancelGraceSeconds') -lt $stopText.IndexOf('Stop-NativeTree')) 'a stop writes the cancel file and waits the grace before it ends a worker tree'
    Check ($stopText -match 'if \(\$Reap\)' -and $source.Contains('Stop-GroupWorkers $stopped (-not $script:SafetyStop)')) 'a residue stop deletes nothing: only a stop that is not a safety stop empties the folders of the workers it ended'
    Check ($source -match 'Remove-SosTestDirectory \$Worker\.GroupDir -AllowSubdirectories -ClearReadOnly' -and $source.Contains("New-SosTestDirectory 'group'") -and $source.Contains('SOS_GROUP_TEMP')) 'the folder of a worker is created and owned by the run that starts it'
    $stopStart = $source.IndexOf('$stopped = @($running.ToArray())')
    Check ($stopStart -gt 0 -and -not ($source.Substring($stopStart, 300) -match 'Stop-NativeTree')) 'the stop of the running workers goes through Stop-GroupWorkers, never straight to a kill'
    Check (-not $source.Contains('function ConvertTo-ArgumentString') -and -not $source.Contains('Stop-ProcessTree')) 'test.ps1 has no second copy of the runner helpers'
    Check ([regex]::IsMatch([IO.File]::ReadAllText((Join-Path $tools 'package-release.ps1')), "-File \(Join-Path \`$PSScriptRoot 'test\.ps1'\) -Full")) 'the release gate runs every group (-Full)'

    # The child environment: Windows PowerShell 5.1 started from PowerShell 7 keeps its own modules, and every child is marked.
    $info = New-ChildInfo $legacy @()
    $info.EnvironmentVariables['PSModulePath'] = 'C:\pwsh-only-modules'
    $owner = Set-ChildEnvironment $info $legacy
    if ($PSVersionTable.PSEdition -eq 'Core') { Check (-not $info.EnvironmentVariables.ContainsKey('PSModulePath')) 'a Windows PowerShell child of PowerShell 7 gets no PowerShell 7 module path' }
    Check ($owner -match '^[0-9a-f]{32}$' -and $info.EnvironmentVariables['SOS_RUN_OWNER'].Split(',') -contains $owner) 'every child carries its own run owner mark'
    Check (@($info.EnvironmentVariables['WSLENV'].Split(':') | Where-Object { $_ -eq 'SOS_RUN_OWNER/u' }).Count -eq 1) 'the mark reaches WSL processes once'
    $info = New-ChildInfo $shell @()
    $info.EnvironmentVariables['PSModulePath'] = 'C:\kept'
    $null = Set-ChildEnvironment $info $shell
    if ([IO.Path]::GetFileNameWithoutExtension($shell) -ine 'powershell') { Check ($info.EnvironmentVariables['PSModulePath'] -eq 'C:\kept') 'a PowerShell 7 child keeps its module path' }
    if ($PSVersionTable.PSEdition -eq 'Core') {
        $probe = New-Script 'hash_probe' "if (-not (Get-Command Get-FileHash -ErrorAction SilentlyContinue)) { exit 3 }; exit 0"
        $info = New-ChildInfo $legacy @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $probe)
        $null = Set-ChildEnvironment $info $legacy
        $child = [Diagnostics.Process]::Start($info)
        $started.Add($child)
        $null = $child.StandardOutput.ReadToEndAsync()
        $null = $child.StandardError.ReadToEndAsync()
        Check ($child.WaitForExit(30000) -and $child.ExitCode -eq 0) 'Windows PowerShell 5.1 started from PowerShell 7 with the child environment has Get-FileHash'
    }

    # Stopping a group's tree ends its children, never a process outside it.
    $outsider = [Diagnostics.Process]::Start((New-ChildInfo $shell @('-NoProfile', '-NonInteractive', '-Command', 'Start-Sleep 45')))
    $started.Add($outsider)
    $pidFile = Join-Path $work 'grandchild.pid'
    $parentScript = New-Script 'tree' ("`$c = Start-Process -FilePath '$shell' -ArgumentList '-NoProfile','-NonInteractive','-Command','Start-Sleep 45' -NoNewWindow -PassThru`n" +
        "[IO.File]::WriteAllText('$pidFile.part', [string]`$c.Id)`n[IO.File]::Move('$pidFile.part', '$pidFile')`nStart-Sleep 45")
    $tree = [Diagnostics.Process]::Start((New-ChildInfo $shell @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $parentScript)))
    $started.Add($tree)
    $deadline = [DateTime]::UtcNow.AddSeconds(30)
    while (-not (Test-Path -LiteralPath $pidFile) -and [DateTime]::UtcNow -lt $deadline) { [Threading.Thread]::Sleep(100) }
    $grandchild = if (Test-Path -LiteralPath $pidFile) { [int][IO.File]::ReadAllText($pidFile) } else { 0 }
    Check ($grandchild -gt 0 -and (Test-Alive $grandchild)) 'the synthetic group started a child of its own'
    Stop-NativeTree $tree
    $deadline = [DateTime]::UtcNow.AddSeconds(10)
    while ($grandchild -gt 0 -and (Test-Alive $grandchild) -and [DateTime]::UtcNow -lt $deadline) { [Threading.Thread]::Sleep(100) }
    Check ($tree.HasExited -and -not ($grandchild -gt 0 -and (Test-Alive $grandchild))) 'stopping a group ends the process and its child'
    Check (-not $outsider.HasExited) 'a process outside the tree keeps running'

    # Owned WSL processes: an empty mark stops nothing, and nothing ends a whole distribution.
    Stop-WslOwned ''
    $runner = (@([IO.File]::ReadAllLines((Join-Path $tools '_test_runner.ps1')) | Where-Object { $_ -notmatch '^\s*#' }) -join "`n")
    Check ($runner -notmatch '--shutdown|--terminate|\bpkill\b|\bkillall\b' -and $runner.Contains('SOS_RUN_OWNER=.*$owner')) 'only processes with this run''s mark are stopped in WSL, never a distribution'
} finally {
    foreach ($process in $started) {
        try { if (-not $process.HasExited) { Stop-NativeTree $process } } catch { $null = $_ }
        $process.Dispose()
    }
    $full = [IO.Path]::GetFullPath($work)
    if ($full.StartsWith($temp + [IO.Path]::DirectorySeparatorChar) -and (Split-Path $full -Leaf) -like 'sos-test-runner-?*') {
        Remove-Item -LiteralPath $full -Recurse -Force -ErrorAction SilentlyContinue
    }
}

# The report of a GPU harness: a summary with "0 skipped" is not a skip, and no line is counted twice.
. (Join-Path $tools '_progress.ps1')
. (Join-Path $tools '_mutation.ps1')
$summary = 'vulkan compat gpu tests: 4 scenarios, 4 passed, 0 failed, 0 skipped; 1138 checks, 0 failed'
$report = @(Format-HarnessReport @('GROUP|a|PASS', $summary, ''))
Check ($report.Count -eq 2 -and $report[1] -ceq $summary) 'a summary that counts zero skipped scenarios is printed once and is not a skip'
Check ((($report | ForEach-Object { Get-LineCheckCount $_ }) | Measure-Object -Sum).Sum -eq 1138) 'the checks of a harness summary are counted once'
$skipped = @(Format-HarnessReport @('  SKIPPED: no Vulkan device', 'GROUP|vulkan-compat-gpu-x|SKIPPED', 'vulkan compat gpu tests: SKIPPED (no Vulkan loader)'))
Check ($skipped.Count -eq 3 -and @($skipped | Where-Object { $_ -like '  [[]skip] *' }).Count -eq 3) 'scenarios skipped for lack of a device, a profile or a loader are still reported as skipped'
Check (@(Format-HarnessReport @('  SKIPPED: glslang is missing'))[0] -ceq '  [skip] SKIPPED: glslang is missing') 'a skipped line keeps its reason'
$partial = @(Format-HarnessReport @('vulkan compat gpu tests: 4 scenarios, 3 passed, 0 failed, 1 skipped; 900 checks, 0 failed'))
Check ($partial.Count -eq 1 -and $partial[0] -notlike '*[[]skip]*') 'the lower case count of skipped scenarios alone adds no skip line'

# A group stopped at its limit is emptied by the runner, and a mutated run that hangs is not a detection.
$runnerText = [IO.File]::ReadAllText((Join-Path $tools 'test.ps1'))
Check ($runnerText.Contains('$script:WorkerGroupTemp { $script:GroupTimedOut }')) 'test.ps1 empties the folder of a group whose program was stopped at its limit'
Check ($runnerText.Contains('Select-SosTestTempRoot') -and [IO.File]::ReadAllText((Join-Path $tools '_test_scope.ps1')).Contains("'TEMP', 'TMP'")) 'a test run picks its temp folder and gives the caller its own back'
foreach ($limited in 'test.ps1', '_validation.ps1', '_mutation.ps1') {
    $text = [IO.File]::ReadAllText((Join-Path $tools $limited))
    $limits = if ($limited -eq 'test.ps1') { $text.Contains('$script:Clock = New-ActiveClock') }
    else { $text.Contains('New-ActiveClock') -and -not $text.Contains('Stopwatch') }
    Check $limits "the time limits of $limited do not count a suspension of the computer"
}
. (Join-Path $tools '_test_scheduler.ps1')
$workerOutput = @('shown', (Format-PartialLine 'compiled 3 of 7'), (Format-PartialLine 'running'), '')
Check ((@(Get-WorkerPartialLines $workerOutput) -join '|') -eq 'compiled 3 of 7|running') 'what the programs of a stopped worker printed is recovered'
Check ((@(Get-WorkerDisplayLines $workerOutput) -join '|') -eq 'shown|') 'the partial lines are not printed twice'
function Write-Host($Object = '') { }
$shellExe = (Get-Process -Id $PID).Path
$hangs = '-NoProfile -NonInteractive -Command Start-Sleep -Seconds 30'
$thrown = ''
try { $null = Invoke-TimedProgram $shellExe 1 $hangs } catch { $thrown = $_.Exception.Message }
Check ($thrown -like 'TIMEOUT:*') 'a program that reaches its limit throws, so no harness can take the hang for a failed test'
Check ((Invoke-TimedProgram $shellExe 1 $hangs -ReturnTimeout).TimedOut) 'the caller that reports a hang itself is told it timed out'
function Invoke-TimedProgram([string]$File, [int]$Seconds, [switch]$ReturnTimeout) { return $script:mutantRun }
$mutant = Join-Path ([IO.Path]::GetTempPath()) ('sos-mutant-' + [guid]::NewGuid().ToString('N') + '.exe')
$build = { [IO.File]::WriteAllText($mutant, 'x'); $global:LASTEXITCODE = 0 }
try {
    $script:mutantRun = [pscustomobject]@{ Code = 124; Text = 'timed out'; TimedOut = $true }
    Check (-not (Test-MutationDetected 'hang' $build $mutant)) 'a mutated run that hangs is not a detection'
    $script:mutantRun = [pscustomobject]@{ Code = 1; Text = ''; TimedOut = $false }
    Check (Test-MutationDetected 'fails' $build $mutant) 'a failed check is a detection'
    foreach ($code in -1073741819, -1073740791, -1073740940, 3, 134, 139) {
        $script:mutantRun = [pscustomobject]@{ Code = $code; Text = "started`n  [ok]   a check"; TimedOut = $false }
        Check (-not (Test-MutationDetected 'crashes' $build $mutant)) "a mutated run that only crashes (exit $code) is not a detection"
    }
    foreach ($text in '  [fail] the name', "ok`nFAIL line 7: held") {
        $script:mutantRun = [pscustomobject]@{ Code = -1073741819; Text = $text; TimedOut = $false }
        Check (Test-MutationDetected 'fails then crashes' $build $mutant) 'a check that failed before the crash is the detection'
    }
    $shown = New-Object 'System.Collections.Generic.List[string]'
    function Write-Host($Object = '') { $shown.Add("$Object") }
    $script:mutantRun = [pscustomobject]@{ Code = 1; Text = "  [ok]   the check`n  [fail] one`n  [fail] two"; TimedOut = $false }
    Check (-not (Test-MutationDetected 'a name' $build $mutant -File 'src/a.c' -Expect 'the check')) 'a mutated run that fails for another reason is not a detection'
    Check (($shown -join '|') -eq "  [fail] mutation 'a name' failed for another reason (exit 1)|    file: src/a.c|    expected: the check|    observed: [fail] two|    also observed: [fail] one") 'the report names the mutation, its file, the expected failure and the ones seen'
    $script:mutantRun = [pscustomobject]@{ Code = 1; Text = '  [fail] the check'; TimedOut = $false }
    Check (Test-MutationDetected 'a name' $build $mutant -File 'src/a.c' -Expect 'the check') 'the expected failure is the detection'
} finally { if (Test-Path -LiteralPath $mutant) { Remove-Item -LiteralPath $mutant -Force } }

# Process identity and the captured run used for nested runners.
$self = Get-ProcessIdentity $PID
Check ($self -match "^$PID\|\d+$") 'a running program has an identity of its PID and start time'
Check (@(Get-SurvivingProcesses @($self) 0).Count -eq 1) 'a running program is found by its identity'
Check (@(Get-SurvivingProcesses @("$PID|1", '') 0).Count -eq 0) 'a reused PID, the same number with another start time, is not taken for the recorded program'

$captureWork = Join-Path $temp ('sos-test-capture-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $captureWork | Out-Null
try {
    function New-CaptureInfo([string]$Name, [string]$Code) {
        $path = Join-Path $captureWork "$Name.ps1"
        [IO.File]::WriteAllText($path, $Code)
        $info = New-Object System.Diagnostics.ProcessStartInfo($shell)
        $info.Arguments = ConvertTo-ArgumentString @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $path)
        return $info
    }
    $noisy = Invoke-CapturedProcess (New-CaptureInfo 'noisy' 'foreach ($i in 1..2000) { [Console]::Out.WriteLine("out $i " + "x" * 100); [Console]::Error.WriteLine("err $i " + "y" * 100) }; exit 7') 90
    Check (-not $noisy.TimedOut -and $noisy.Code -eq 7 -and $noisy.Closed -and $noisy.Out.Contains('out 2000 ') -and $noisy.Err.Contains('err 2000 ')) 'both streams are read whole while the program writes them, with its exit code'
    $record = Join-Path $captureWork 'descendant.txt'
    $descendant = Join-Path $captureWork 'descendant.ps1'
    [IO.File]::WriteAllText($descendant, "`"`$PID|`$((Get-Process -Id `$PID).StartTime.ToFileTimeUtc())`" | Set-Content -LiteralPath '$record'; Start-Sleep 60")
    $hung = Invoke-CapturedProcess (New-CaptureInfo 'parent' "& '$shell' -NoProfile -NonInteractive -ExecutionPolicy Bypass -File '$descendant'") 20
    Check ($hung.TimedOut -and $hung.Code -eq -1 -and $hung.Closed) 'a program at its limit is ended and reported as timed out'
    Check ((Test-Path -LiteralPath $record) -and @(Get-SurvivingProcesses @(([IO.File]::ReadAllText($record)).Trim())).Count -eq 0) 'the limit ends the descendants of the program too'
} finally {
    foreach ($file in Get-ChildItem -LiteralPath $captureWork -File -Force) { [IO.File]::Delete($file.FullName) }
    [IO.Directory]::Delete($captureWork)
}

if ($failures) { Write-Output "$failures of $checks test runner checks failed"; exit 1 }
Write-Output "test runner tests: $checks checks, 0 failed"
exit 0
