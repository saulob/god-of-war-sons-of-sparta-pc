# The Android and whole-project validation runs of tools\test.ps1 -AndroidAll and -All. Dot-sourced after _common.ps1 and
# _validation.ps1. Nothing is copied to a device, installed or started.

. (Join-Path $PSScriptRoot '_android_package.ps1')
. (Join-Path $PSScriptRoot '_android_signing.ps1')
. (Join-Path $PSScriptRoot '_android_logs.ps1')
. (Join-Path $PSScriptRoot '_android_device.ps1')
. (Join-Path $PSScriptRoot '_preflight.ps1')

$script:AndroidApplicationId = 'io.github.sonsofspartapc'
$script:AndroidReleaseVariant = 'arm64-v8a-release'
$script:ToolTimeoutSeconds = 120

# The library needs the video core: its runtime and launcher sources include the SDL3 headers that -Gpu stages, and
# android/native/CMakeLists.txt stops without SOS_ANDROID_GPU. -Gpu is ARM64 only (libadrenotools, the bundled drivers).
$script:AndroidNoVideoCore = 'not buildable: libsos_android.so needs the video core (-Gpu); android/native/CMakeLists.txt stops without SOS_ANDROID_GPU because the runtime and launcher sources include the SDL3 headers -Gpu stages'
$script:AndroidNoX86VideoCore = 'not buildable: -Gpu applies to arm64-v8a only (libadrenotools and the bundled Vulkan drivers are ARM64), and libsos_android.so needs the video core'

# NotBuildable: a configuration this port cannot build, reported as skipped with the reason instead of being run (a
# prerequisite that failed is what makes a step blocked).
function Get-AndroidBuildConfigurations {
    @(
        @{ Name = 'ARM64 Debug'; Arguments = @(); LogName = 'android-arm64-debug.log'; Variant = 'arm64-v8a-debug'; NotBuildable = $script:AndroidNoVideoCore }
        @{ Name = 'ARM64 Debug + FEX'; Arguments = @('-Fex'); LogName = 'android-arm64-fex.log'; Variant = 'arm64-v8a-debug'; NotBuildable = $script:AndroidNoVideoCore }
        @{ Name = 'ARM64 Debug + GPU'; Arguments = @('-Gpu'); LogName = 'android-arm64-gpu.log'; Variant = 'arm64-v8a-debug'; NotBuildable = '' }
        @{ Name = 'ARM64 Debug + FEX + GPU'; Arguments = @('-Fex', '-Gpu'); LogName = 'android-arm64-fex-gpu.log'; Variant = 'arm64-v8a-debug'; NotBuildable = '' }
        @{ Name = 'x86_64 Debug'; Arguments = @('-Abi', 'x86_64'); LogName = 'android-x86_64-debug.log'; Variant = 'x86_64-debug'; NotBuildable = $script:AndroidNoX86VideoCore }
        @{ Name = 'ARM64 Release + FEX + GPU signed'; Arguments = @('-Configuration', 'Release', '-Fex', '-Gpu', '-RequireSigned', '-NoDist')
           LogName = 'android-arm64-release.log'; Variant = $script:AndroidReleaseVariant; NotBuildable = '' }
    )
}

function Get-AndroidConfigurationText([string[]]$Arguments) {
    $configuration = if ($Arguments -contains 'Release') { 'Release' } else { 'Debug' }
    $abi = if ($Arguments -contains 'x86_64') { 'x86_64' } else { 'arm64-v8a' }
    return "Configuration $configuration | ABI $abi | FEX $(if ($Arguments -contains '-Fex') { 'on' } else { 'off' }) | GPU $(if ($Arguments -contains '-Gpu') { 'on' } else { 'off' })"
}

# The APK a build that just passed must have written: from this build, matching its own record.
function Test-AndroidBuildOutput([string]$ApkDir, [string]$Variant, [DateTime]$NotBefore) {
    $apk = Join-Path $ApkDir "sons-of-sparta-pc-android-$Variant.apk"
    $recordPath = $apk -replace '\.apk$', '.build.txt'
    $result = @{ Error = ''; Info = @() }
    if (-not (Test-Path -LiteralPath $apk -PathType Leaf)) { $result.Error = "the build left no APK at $apk"; return $result }
    if (-not (Test-Path -LiteralPath $recordPath -PathType Leaf)) { $result.Error = "$recordPath is missing: the APK was not validated"; return $result }
    $record = Read-BuildRecord ([IO.File]::ReadAllText($recordPath))
    $sha256 = Get-FileSha256 $apk
    if ($sha256 -ne $record['sha256']) { $result.Error = 'the APK does not have the SHA-256 of its build record'; return $result }
    $built = Get-FingerprintTime "$($record['fingerprint'])"
    $started = $NotBefore.ToUniversalTime()
    if ($null -eq $built -or $built -lt $started.AddTicks(-($started.Ticks % [TimeSpan]::TicksPerSecond))) {
        $result.Error = "the APK is from an earlier build ($($record['fingerprint'])), not from this one"
        return $result
    }
    $result.Info = @("Build $($record['fingerprint'])", "APK $apk", "SHA-256 $sha256")
    return $result
}

function Invoke-AndroidBuildStep([hashtable]$Context, [hashtable]$Configuration) {
    $command = & $Context.Command 'android-build' $Configuration.Arguments
    $variant = $Configuration.Variant
    $apkDir = $Context.ApkDir
    $text = Get-AndroidConfigurationText $Configuration.Arguments
    $notBefore = [DateTime]::UtcNow
    $judge = {
        param($step, $status)
        $step.Info.Insert(0, $text)
        if ($status -ne 'passed') { return }
        $output = Test-AndroidBuildOutput $apkDir $variant $notBefore
        if ($output.Error) { return @{ Status = 'failed'; Detail = $output.Error } }
        return @{ Info = $output.Info }
    }
    return Invoke-ValidationStep $Configuration.Name 'ANDROID' $command.File $command.Arguments 14400 $Configuration.LogName $judge
}

# Every check of a signed release APK before it could leave this computer; nothing is copied.
function Test-AndroidReleaseApk([string]$Root, [string]$Apk, [DateTime]$NotBefore) {
    $java = Get-Java
    if (-not $java) { return @{ Error = 'a JDK 17 or newer is needed'; Info = @() } }
    $sdk = Get-AndroidSdk
    if (-not $sdk) { return @{ Error = 'no Android SDK is installed'; Info = @() } }
    $verifiers = New-ApkVerifiers $java (Join-Path $sdk "build-tools\$(Get-GradleProperty 'sos.buildToolsVersion')") $script:ToolTimeoutSeconds
    $pin = Read-ReleaseCertificatePin (Join-Path $Root 'android\release-certificate.txt')
    $checked = Test-DeviceApk $Apk $script:AndroidApplicationId 'arm64-v8a' $pin $verifiers.Signer $verifiers.Badging $NotBefore
    if ($checked.Error) { return @{ Error = $checked.Error; Info = @() } }
    return @{ Error = ''; Info = @("Signed by the pinned certificate, $script:AndroidApplicationId $($checked.Version)", "Build $($checked.Fingerprint)", "SHA-256 $($checked.Sha256)") }
}

function Get-ProjectStepCommand([hashtable]$Context, [string]$Id, [string[]]$Arguments) {
    $scripts = @{ 'android-build' = 'build-android.ps1'; 'windows-build' = 'build.ps1'; 'tests' = 'test.ps1' }
    $extra = @($Arguments | Where-Object { $_ })
    return @{ File = (Get-Process -Id $PID).Path
              Arguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $Context.Root "tools\$($scripts[$Id])")) + $extra }
}

# The scriptblocks run below the functions that receive $Context, and read it from there. Command(id, arguments) gives a
# step's File and Arguments; Signing returns Error and Sources; FinalCheck(apk, notBefore) returns Error and Info;
# LinuxDistro a distribution name (UbuntuBuild) and repository path, or $null; LinuxCommand(distro, script, arguments, environment) and
# Coverage(results, out) the File and Arguments of those steps.
function New-ProjectValidationContext([string]$Root, [bool]$SkipLinux) {
    return @{
        Root = $Root; SkipLinux = $SkipLinux; FailFast = $false; TestArguments = @(); LinuxBlocked = ''; ApkDir = (Join-Path $Root 'build\android\apk'); ValidationRoot = ''
        Command     = { param($id, $arguments) Get-ProjectStepCommand $Context $id $arguments }
        Signing     = { Test-ReleaseSigning $Context.Root (Get-Java) }
        Preflight   = { param($includeLinux, $includeAndroid, $includeAudit) Invoke-PreflightChecks $Context $includeLinux $includeAndroid $includeAudit }
        FinalCheck  = { param($apk, $notBefore) Test-AndroidReleaseApk $Context.Root $apk $notBefore }
        LinuxCommand = { param($distro, $script, $arguments, $environment) Get-LinuxScriptCommand $distro $script $arguments @($environment) }
        Coverage    = { param($results, $out) Get-FeatureCoverageCommand $Context.Root $results $out }
        LinuxDistro = {
            $distro = Find-LinuxDistro
            if (-not $distro) { return $null }
            return @{ Name = $distro; Root = (& wsl.exe -d $distro --exec wslpath -u $Context.Root | Select-Object -First 1).Trim() }
        }
    }
}

# tools\build-android.ps1 run by hand: one build, checked against the APK it must have written.
function Invoke-CompactAndroidBuild([string]$Script, $Bound, [string]$Root = '') {
    $arguments = @(ConvertTo-ScriptArguments $Bound)
    $configuration = if ($arguments -contains 'Release') { 'Release' } else { 'Debug' }
    $abi = if ($arguments -contains 'x86_64') { 'x86_64' } else { 'arm64-v8a' }
    $text = Get-AndroidConfigurationText $arguments
    $apkDir = Join-Path (Split-Path (Split-Path $Script -Parent) -Parent) 'build\android\apk'
    $variant = "$abi-$($configuration.ToLowerInvariant())"
    $notBefore = [DateTime]::UtcNow
    $judge = {
        param($step, $status)
        $step.Info.Insert(0, $text)
        if ($status -ne 'passed') { return }
        # An unsigned release build has its own APK name and is not an error of the build.
        if ($configuration -eq 'Release' -and -not (Test-Path -LiteralPath (Join-Path $apkDir "sons-of-sparta-pc-android-$variant.apk"))) {
            return @{ Detail = 'built an unsigned release APK: it cannot be installed' }
        }
        $output = Test-AndroidBuildOutput $apkDir $variant $notBefore
        if ($output.Error) { return @{ Status = 'failed'; Detail = $output.Error } }
        return @{ Info = $output.Info }
    }
    $name = "Android $abi $configuration$(if ($arguments -contains '-Fex') { ' + FEX' })$(if ($arguments -contains '-Gpu') { ' + GPU' })"
    $log = "android-$($abi -replace 'arm64-v8a', 'arm64')-$($configuration.ToLowerInvariant()).log"
    return Invoke-CompactScript $Script $Bound "Android build ($text)" $name 'ANDROID' $log $false $false $judge $Root
}

# The Linux build, then its headless tests (tools/build.sh --test): the Linux half of -All.
# The reason the steps after a step that must stop the run are not started; '' otherwise. A filesystem safety failure (residue, a
# refused cleanup) stops every later platform whatever -FailFast says; any other failure only with -FailFast.
function Get-StopReason([hashtable]$Context) {
    $unsafe = @($script:Validation.Results | Where-Object { -not $_.Parent -and $_.Code -eq (Get-SafetyExitCode) } | Select-Object -First 1)
    if ($unsafe.Count) { return "not started: a filesystem safety failure in '$($unsafe[0].Name)' stopped the whole validation" }
    if (-not $Context.FailFast) { return '' }
    $failed = @($script:Validation.Results | Where-Object { -not $_.Parent -and $_.Status -in 'failed', 'timeout', 'crashed' } | Select-Object -First 1)
    if ($failed.Count) { return "not started: -FailFast stopped the run after '$($failed[0].Name)'" }
    return ''
}

function Skip-AfterStop([hashtable]$Context, [string]$Name, [string]$Group, [string]$LogName = '') {
    $reason = Get-StopReason $Context
    if (-not $reason) { return $false }
    Add-ValidationSkip $Name $Group 'blocked' $reason $LogName
    return $true
}

# The static audit and the host checks, before the first long step.
function Invoke-PreflightStep([hashtable]$Context, [bool]$IncludeLinux, [bool]$IncludeAndroid = $true, [bool]$IncludeAudit = $true) {
    $null = Invoke-ValidationBlock 'Preflight' 'WINDOWS' {
        $found = & $Context.Preflight $IncludeLinux $IncludeAndroid $IncludeAudit
        $Context.LinuxBlocked = $found.LinuxBlocked
        foreach ($line in $found.Lines) { $line }
        if ($found.Errors.Count) {
            foreach ($line in $found.Errors) { $line }
            throw "$($found.Errors.Count) preflight problem(s); the steps they would break are blocked or fail fast"
        }
    } 'preflight.log'
}

# One script of tools\ in the Linux distribution, started without a shell between wsl.exe and the script: spaces, quotes and
# wildcards in the arguments arrive unchanged and the exit code of the script is the exit code of wsl.exe.
function Get-LinuxScriptCommand($Distro, [string]$Script, [string[]]$Arguments = @(), [string[]]$Environment = @()) {
    return @{ File = 'wsl.exe'
              Arguments = @('-d', $Distro.Name, '--exec', 'env', 'SOS_VALIDATION_CHILD=1') + @($Environment | Where-Object { $_ }) + @('bash', "$($Distro.Root)/tools/$Script") + @($Arguments | Where-Object { $_ }) }
}

# What the Linux result cache (tools/_test_cache.sh) needs from this run: the mode (-Fresh), the validation session, the digest of the whole
# working tree read once here, and a custom cache folder as the Linux path of the same folder. Nothing is passed when the cache is off.
function Get-LinuxCacheEnvironment([string]$Root) {
    $pairs = New-Object System.Collections.Generic.List[string]
    foreach ($name in 'SOS_TEST_CACHE_MODE', 'SOS_TEST_SESSION') {
        $value = [Environment]::GetEnvironmentVariable($name)
        if ($value -and $value -match '^[A-Za-z0-9._-]+$') { $pairs.Add("$name=$value") }
    }
    if ($env:SOS_TEST_CACHE -and $env:SOS_TEST_CACHE -match '^([A-Za-z]):[\\/](.*)$') {
        $pairs.Add("SOS_TEST_CACHE=/mnt/$($Matches[1].ToLowerInvariant())/$($Matches[2].Replace('\', '/'))")
    }
    if ("$env:SOS_TEST_CACHE_MODE".Trim().ToLowerInvariant() -ne 'off' -and (Get-Command Get-TreeManifest -ErrorAction SilentlyContinue)) {
        try {
            $manifest = Get-TreeManifest $Root -Refresh
            if (-not $manifest.Problem -and $manifest.FullDigest) { $pairs.Add("SOS_TREE_DIGEST=$($manifest.FullDigest)") }
        } catch { $null = $_ }
    }
    return @($pairs)
}

# Whether a Linux step cannot start, with the status it gets instead.
function Test-LinuxStepBlocked([hashtable]$Context, $Linux, [string]$Name, [string]$Log) {
    if ($Context.SkipLinux) { Add-ValidationSkip $Name 'LINUX' 'skipped' 'skipped with -SkipLinux' $Log; return $true }
    if (Skip-AfterStop $Context $Name 'LINUX' $Log) { return $true }
    if ($Context.LinuxBlocked) { Add-ValidationSkip $Name 'LINUX' 'blocked' "the Linux build host is not ready: $($Context.LinuxBlocked)" $Log; return $true }
    if (-not $Linux) { Add-ValidationSkip $Name 'LINUX' 'blocked' 'the WSL distribution UbuntuBuild is not registered' $Log; return $true }
    return $false
}

function Invoke-LinuxStep([hashtable]$Context, $Linux, [string]$Name, [string[]]$Arguments, [string]$Log) {
    $command = & $Context.LinuxCommand $Linux 'build.sh' $Arguments @(Get-LinuxCacheEnvironment $Context.Root)
    return Invoke-ValidationStep $Name 'LINUX' $command.File $command.Arguments 14400 $Log
}

function Invoke-LinuxSteps([hashtable]$Context) {
    $steps = @(@{ Name = 'Linux build (WSL)'; Arguments = @(); Log = 'linux-build.log' }, @{ Name = 'Linux tests (WSL)'; Arguments = @('--test'); Log = 'linux-tests.log' })
    $linux = if ($Context.SkipLinux) { $null } else { & $Context.LinuxDistro }
    $built = $false
    foreach ($step in $steps) {
        if (Test-LinuxStepBlocked $Context $linux $step.Name $step.Log) { continue }
        if ($step.Arguments.Count -and -not $built) { Add-ValidationSkip $step.Name 'LINUX' 'blocked' 'the Linux build failed' $step.Log; continue }
        $result = Invoke-LinuxStep $Context $linux $step.Name $step.Arguments $step.Log
        if (-not $step.Arguments.Count) { $built = $result.Status -eq 'passed' }
    }
}

function Invoke-AndroidPrerequisites([hashtable]$Context) {
    $command = & $Context.Command 'android-build' @('-Fex', '-Gpu', '-Check')
    # -Check also reports components the build installs itself; only what it cannot install blocks the builds.
    $judge = {
        param($step, $status)
        if ($status -ne 'failed') { return }
        $text = Read-ValidationText $step.Log
        if ($text -notmatch 'does not install|(?m)^error:') { return @{ Status = 'passed'; Detail = 'missing components are installed by the builds' } }
    }
    if (Skip-AfterStop $Context 'Android prerequisites' 'ANDROID' 'android-prerequisites.log') { return [pscustomobject]@{ Status = 'blocked' } }
    return Invoke-ValidationStep 'Android prerequisites' 'ANDROID' $command.File $command.Arguments 900 'android-prerequisites.log' $judge
}

function Get-AndroidBlockedReason([hashtable]$Context, $Prerequisites) {
    if ($Prerequisites.Status -eq 'blocked') { return (Get-StopReason $Context) }
    if ($Prerequisites.Status -ne 'passed') { return 'the Android prerequisites are missing (see android-prerequisites.log)' }
    return ''
}

# The signed release: its signing check, the build and the validation of the APK it wrote.
function Invoke-AndroidRelease([hashtable]$Context, [string]$Blocked) {
    $release = @(Get-AndroidBuildConfigurations)[-1]
    if (Skip-AfterStop $Context 'Release signing' 'ANDROID' 'android-signing.log') { $signing = [pscustomobject]@{ Status = 'blocked'; Detail = (Get-StopReason $Context) } }
    else {
        $signing = Invoke-ValidationBlock 'Release signing' 'ANDROID' {
            $checked = & $Context.Signing
            if ($checked.Error) { throw $checked.Error }
            "release signing configured ($($checked.Sources)); the keystore holds the pinned certificate"
        } 'android-signing.log'
    }

    $releaseStarted = [DateTime]::UtcNow
    $built = $null
    if ($Blocked) { Add-ValidationSkip $release.Name 'ANDROID' 'blocked' $Blocked $release.LogName }
    elseif ($signing.Status -ne 'passed') { Add-ValidationSkip $release.Name 'ANDROID' 'blocked' "release signing: $($signing.Detail)" $release.LogName }
    elseif (Skip-AfterStop $Context $release.Name 'ANDROID' $release.LogName) { }
    else { $built = Invoke-AndroidBuildStep $Context $release }

    $final = 'Final APK validation'
    if (-not $built -or $built.Status -ne 'passed') {
        Add-ValidationSkip $final 'ANDROID' 'blocked' 'there is no release APK from this run' 'android-apk-validation.log'
        return
    }
    if (Skip-AfterStop $Context $final 'ANDROID' 'android-apk-validation.log') { return }
    $apk = Join-Path $Context.ApkDir "sons-of-sparta-pc-android-$($release.Variant).apk"
    $null = Invoke-ValidationBlock $final 'ANDROID' {
        param($step)
        $checked = & $Context.FinalCheck $apk $releaseStarted
        if ($checked.Error) { throw $checked.Error }
        foreach ($line in $checked.Info) { $step.Info.Add($line); $line }
    } 'android-apk-validation.log'
}

function Invoke-AndroidSteps([hashtable]$Context, [bool]$WithTests) {
    $prerequisites = Invoke-AndroidPrerequisites $Context

    if ($WithTests) {
        $command = & $Context.Command 'tests' (@('-AndroidTests') + @($Context.TestArguments))
        if (-not (Skip-AfterStop $Context 'Android tests' 'ANDROID' 'android-tests.log')) {
            $null = Invoke-ValidationStep 'Android tests' 'ANDROID' $command.File $command.Arguments 7200 'android-tests.log'
        }
    }

    $configurations = @(Get-AndroidBuildConfigurations)
    $blocked = Get-AndroidBlockedReason $Context $prerequisites
    foreach ($configuration in $configurations[0..($configurations.Count - 2)]) {
        if ($configuration.NotBuildable) { Add-ValidationSkip $configuration.Name 'ANDROID' 'skipped' $configuration.NotBuildable $configuration.LogName }
        elseif ($blocked) { Add-ValidationSkip $configuration.Name 'ANDROID' 'blocked' $blocked $configuration.LogName }
        elseif (Skip-AfterStop $Context $configuration.Name 'ANDROID' $configuration.LogName) { }
        else { $null = Invoke-AndroidBuildStep $Context $configuration }
    }
    Invoke-AndroidRelease $Context $blocked
}

function Get-ProjectValidationPlan([bool]$All) {
    $names = @(Get-AndroidBuildConfigurations | ForEach-Object { $_.Name })
    $android = @('Android prerequisites') + @(if (-not $All) { 'Android tests' }) + $names[0..($names.Count - 2)] +
        @('Release signing', $names[-1], 'Final APK validation')
    if (-not $All) { return @('Preflight') + $android }
    return @('Preflight', 'Windows build', 'Linux build (WSL)', 'Linux tests (WSL)', 'Windows tests (-Full)') + $android
}

# The validation infrastructure's own suites, each as a captured step of a run: the nesting -AndroidAll gives them.
function Invoke-ValidationReportTests([hashtable]$Context, [bool]$ShowVerbose) {
    $shells = [ordered]@{ "validation report tests (PowerShell $($PSVersionTable.PSVersion.Major))" = (Get-Process -Id $PID).Path }
    $legacy = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    if ($PSVersionTable.PSVersion.Major -ge 6 -and (Test-Path -LiteralPath $legacy)) { $shells['validation report tests (Windows PowerShell 5.1)'] = $legacy }
    $linuxName = 'validation report tests (Linux, WSL)'
    Start-Validation 'Validation report tests' 'test.ps1 -ValidationReport' (@($shells.Keys) + $linuxName) $ShowVerbose $Context.ValidationRoot
    try {
        $suite = Join-Path $Context.Root 'tests\validation_tests.ps1'
        foreach ($name in $shells.Keys) {
            $null = Invoke-ValidationStep $name 'WINDOWS' $shells[$name] @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $suite) 600
        }
        $linux = if ($Context.SkipLinux) { $null } else { & $Context.LinuxDistro }
        if (-not $linux) { Add-ValidationSkip $linuxName 'LINUX' 'skipped' 'the WSL distribution UbuntuBuild is not registered, or -SkipLinux' }
        else {
            $null = Invoke-ValidationStep $linuxName 'LINUX' 'wsl.exe' @('-d', $linux.Name, '--exec', 'bash', '-c',
                "cd '$($linux.Root)' && bash tests/validation_sh_tests.sh . 2>&1") 300
        }
        return (Complete-Validation)
    } finally {
        if (-not $script:Validation.Closed) { $null = Complete-Validation -Interrupted }
    }
}

# Returns the run's exit code.
function Invoke-ProjectValidation([hashtable]$Context, [bool]$All, [bool]$ShowVerbose) {
    $name = if ($All) { '-All' } else { '-AndroidAll' }
    $command = "test.ps1 $name$(if ($Context.SkipLinux) { ' -SkipLinux' })$(if ($Context.FailFast) { ' -FailFast' })$(if ($Context.TestArguments.Count) { ' ' + ($Context.TestArguments -join ' ') })"
    Start-Validation $(if ($All) { 'Full validation' } else { 'Android validation' }) $command (Get-ProjectValidationPlan $All) $ShowVerbose $Context.ValidationRoot
    try {
        Invoke-PreflightStep $Context $All
        if ($All) {
            $build = & $Context.Command 'windows-build' @()
            if (-not (Skip-AfterStop $Context 'Windows build' 'WINDOWS' 'windows-build.log')) {
                $null = Invoke-ValidationStep 'Windows build' 'WINDOWS' $build.File $build.Arguments 14400 'windows-build.log' $null $true
            }
            Invoke-LinuxSteps $Context
            $tests = & $Context.Command 'tests' (@('-Full') + @($Context.TestArguments))
            if (-not (Skip-AfterStop $Context 'Windows tests (-Full)' 'WINDOWS' 'full-tests.log')) {
                $null = Invoke-ValidationStep 'Windows tests (-Full)' 'WINDOWS' $tests.File $tests.Arguments 28800 'full-tests.log'
            }
        }
        Invoke-AndroidSteps $Context (-not $All)
        return (Complete-Validation)
    } finally {
        if (-not $script:Validation.Closed) { $null = Complete-Validation -Interrupted }
    }
}

function Get-CoverageInputs([string]$Directory) {
    $results = @(Get-ChildItem -LiteralPath $Directory -Filter 'feature-coverage-results-*.txt' -File | Sort-Object LastWriteTimeUtc, Name | ForEach-Object FullName)
    return @($results) + @(Join-Path $Directory 'linux-tests.log' | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf })
}

function Get-FeatureCoverageCommand([string]$Root, [string[]]$Results, [string]$Out) {
    $python = Get-Python
    if (-not $python) { return $null }
    return @{ File = $python.Exe
              Arguments = @($python.Args) + @('-I', '-B', (Join-Path $Root 'scripts\feature_coverage.py'), '--results') + $Results + @('--suites', (Join-Path (Split-Path $Out -Parent) 'suites'), '--out', $Out) }
}

function Get-PlatformPlan($Spec) {
    $plan = New-Object System.Collections.Generic.List[string]
    if ($Spec.Mode -eq 'build') {
        $plan.Add('Preflight')
        if ($Spec.Windows) { $plan.Add('Windows build') }
        if ($Spec.Linux) { $plan.Add('Linux build (WSL)') }
        if ($Spec.Android) { foreach ($name in 'Android prerequisites', 'Release signing', @(Get-AndroidBuildConfigurations)[-1].Name, 'Final APK validation') { $plan.Add($name) } }
        return $plan.ToArray()
    }
    if ($Spec.Windows) { $plan.Add('Windows tests (-Full)') }
    if ($Spec.Linux) { $plan.Add('Linux tests (WSL)') }
    if ($Spec.Android) { $plan.Add('Android tests') }
    if ($Spec.Full) { $plan.Add('Feature coverage') }
    return $plan.ToArray()
}

# The coverage matrix of the complete results of this run: the results file of each test step in the order they ran, then the Linux log; it fails when a group the run reports has no result.
function Invoke-CoverageStep([hashtable]$Context) {
    $name = 'Feature coverage'
    if (Skip-AfterStop $Context $name 'COVERAGE' 'feature-coverage.log') { return }
    $directory = $script:Validation.Directory
    $inputs = @(Get-CoverageInputs $directory)
    if (-not $inputs.Count) { Add-ValidationSkip $name 'COVERAGE' 'skipped' 'this run left no group results to count' 'feature-coverage.log'; return }
    $command = & $Context.Coverage $inputs (Join-Path $directory 'feature-coverage-combined.md')
    if (-not $command) { Add-ValidationSkip $name 'COVERAGE' 'blocked' 'Python is not installed' 'feature-coverage.log'; return }
    $null = Invoke-ValidationStep $name 'COVERAGE' $command.File $command.Arguments 300 'feature-coverage.log'
}

# One build or test run over the chosen platforms, one report. Spec: Mode (build or test), Windows, Linux, Android, Clean, Full,
# Filter and Command (the text the run reports). A platform whose host is missing is blocked with the reason, never skipped
# silently or reported as passed. Returns the exit code.
function Invoke-PlatformRun([hashtable]$Context, $Spec, [bool]$ShowVerbose) {
    $build = $Spec.Mode -eq 'build'
    $platforms = @(if ($Spec.Windows) { 'Windows' }; if ($Spec.Linux) { 'Linux' }; if ($Spec.Android) { 'Android' }) -join ' + '
    Start-Validation "$(if ($build) { 'Build' } else { 'Tests' }) ($platforms)" $Spec.Command (Get-PlatformPlan $Spec) $ShowVerbose $Context.ValidationRoot
    try {
        if ($build) {
            Invoke-PreflightStep $Context ([bool]$Spec.Linux) ([bool]$Spec.Android) $false
            if ($Spec.Windows) {
                $command = & $Context.Command 'windows-build' @(if ($Spec.Clean) { '-Clean' })
                if (-not (Skip-AfterStop $Context 'Windows build' 'WINDOWS' 'windows-build.log')) {
                    $null = Invoke-ValidationStep 'Windows build' 'WINDOWS' $command.File $command.Arguments 14400 'windows-build.log' $null $true
                }
            }
            if ($Spec.Linux) {
                $linux = if ($Context.SkipLinux) { $null } else { & $Context.LinuxDistro }
                if (-not (Test-LinuxStepBlocked $Context $linux 'Linux build (WSL)' 'linux-build.log')) {
                    $null = Invoke-LinuxStep $Context $linux 'Linux build (WSL)' @(if ($Spec.Clean) { '--clean' }) 'linux-build.log'
                }
            }
            if ($Spec.Android) { Invoke-AndroidRelease $Context (Get-AndroidBlockedReason $Context (Invoke-AndroidPrerequisites $Context)) }
        } else {
            $filter = @($Spec.Filter | Where-Object { $_ })
            if ($Spec.Windows) {
                $command = & $Context.Command 'tests' (@('-Full') + @($Context.TestArguments))
                if (-not (Skip-AfterStop $Context 'Windows tests (-Full)' 'WINDOWS' 'full-tests.log')) {
                    $null = Invoke-ValidationStep 'Windows tests (-Full)' 'WINDOWS' $command.File $command.Arguments 28800 'full-tests.log'
                }
            }
            if ($Spec.Linux) {
                $linux = if ($Context.SkipLinux) { $null } else { & $Context.LinuxDistro }
                if (-not (Test-LinuxStepBlocked $Context $linux 'Linux tests (WSL)' 'linux-tests.log')) {
                    $arguments = if ($filter.Count) { @('--only', ($filter -join ',')) } else { @('--test') }
                    $null = Invoke-LinuxStep $Context $linux 'Linux tests (WSL)' $arguments 'linux-tests.log'
                }
            }
            if ($Spec.Android) {
                $command = & $Context.Command 'tests' (@('-AndroidTests') + @(if ($filter.Count) { '-Filter'; ($filter -join ',') }) + @($Context.TestArguments))
                if (-not (Skip-AfterStop $Context 'Android tests' 'ANDROID' 'android-tests.log')) {
                    $null = Invoke-ValidationStep 'Android tests' 'ANDROID' $command.File $command.Arguments 7200 'android-tests.log'
                }
            }
            if ($Spec.Full) { Invoke-CoverageStep $Context }
        }
        return (Complete-Validation)
    } finally {
        if (-not $script:Validation.Closed) { $null = Complete-Validation -Interrupted }
    }
}
