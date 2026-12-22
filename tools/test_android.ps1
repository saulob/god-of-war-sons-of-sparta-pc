# Android tooling without a device, a build or Gradle: the package validator rules and the log collector run in an
# isolated scratch directory; the launcher's pure Java parts compile and run on a desktop JDK when one is installed.
[CmdletBinding()]
param([Parameter(Mandatory = $true)][ValidateSet('package', 'logs', 'native', 'device', 'java', 'javac')][string]$Part)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_mutation.ps1')

function Find-Javac {
    $candidates = @()
    if ($env:JAVA_HOME) { $candidates += Join-Path $env:JAVA_HOME 'bin\javac.exe' }
    $onPath = Get-Command javac -ErrorAction SilentlyContinue
    if ($onPath) { $candidates += $onPath.Source }
    foreach ($base in @($env:ProgramFiles, ${env:ProgramFiles(x86)}) | Where-Object { $_ }) {
        foreach ($pattern in @('Microsoft\jdk-*', 'Eclipse Adoptium\jdk-*', 'Java\jdk-*', 'Android\Android Studio\jbr')) {
            $candidates += @(Get-ChildItem -Path (Join-Path $base $pattern) -Directory -ErrorAction SilentlyContinue |
                Sort-Object Name -Descending | ForEach-Object { Join-Path $_.FullName 'bin\javac.exe' })
        }
    }
    $candidates | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
}

function Write-RunLines($Run) {
    ($Run.Text -split "`r?`n") | Where-Object { $_.Trim() } | ForEach-Object { Write-Host $_ }
}

$temp = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\')
$work = Join-Path $temp ('sos-android-' + $Part + '-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null
$result = 1
try {
    $shell = (Get-Process -Id $PID).Path
    if ($Part -in 'java', 'javac') { . (Join-Path $PSScriptRoot '_common.ps1') }
    if ($Part -eq 'java') {
        $javac = Find-Javac
        if (-not $javac) {
            Write-GroupSkipped 'no JDK (javac) is installed: the Android Java tests did not run'
            $result = 0
        } else {
            $java = Join-Path (Split-Path $javac -Parent) 'java.exe'
            $classes = Join-Path $work 'classes'
            $scratch = Join-Path $work 'scratch'
            New-Item -ItemType Directory -Path $classes, $scratch | Out-Null
            $src = Join-Path $root 'android\app\src\main\java\io\github\sonsofspartapc'
            $list = @(Get-Content -LiteralPath (Join-Path $root 'tests\android\java_test_sources.txt') | Where-Object { $_ -match '^(main|test) \w+$' })
            $sources = @($list | Where-Object { $_.StartsWith('main ') } | ForEach-Object { '"' + (Join-Path $src "$($_.Substring(5)).java") + '"' })
            $tests = @($list | Where-Object { $_.StartsWith('test ') } | ForEach-Object { '"' + (Join-Path $root "tests\android\$($_.Substring(5)).java") + '"' })
            $compile = Invoke-TimedProgram $javac 120 ((@('-J-XX:-UsePerfData', '-encoding', 'UTF-8', '-d', "`"$classes`"") + $sources + $tests) -join ' ')
            Write-RunLines $compile
            $result = $compile.Code
            if ($result -eq 0) {
                $run = Invoke-TimedProgram $java 120 "-XX:-UsePerfData -cp `"$classes`" io.github.sonsofspartapc.AndroidDiagnosticsTests `"$scratch`""
                Write-RunLines $run
                $result = $run.Code
            }
        }
    } elseif ($Part -eq 'javac') {
        # Every app source against the SDK's android.jar (javac only, no Gradle); the java part builds the pure classes alone.
        $javac = Find-Javac
        $sdk = Get-AndroidSdk
        $properties = ConvertFrom-StringData ((Get-Content -LiteralPath (Join-Path $root 'android\gradle.properties') |
                Where-Object { $_ -match '^sos\.[A-Za-z]+=' }) -join "`n")
        $platform = "android-$($properties['sos.compileSdk'])"
        $androidJar = if ($sdk) { Join-Path $sdk "platforms\$platform\android.jar" } else { '' }
        if (-not $javac) {
            Write-GroupSkipped 'no JDK (javac) is installed: the Android Java compile did not run'
            $result = 0
        } elseif (-not $androidJar -or -not (Test-Path -LiteralPath $androidJar)) {
            Write-GroupSkipped "the Android SDK has no $platform platform: the Android Java compile did not run"
            $result = 0
        } else {
            $classes = Join-Path $work 'classes'
            New-Item -ItemType Directory -Path $classes | Out-Null
            $gradle = Get-Content -Raw -LiteralPath (Join-Path $root 'android\app\build.gradle')
            $fields = @([regex]::Matches($gradle, "buildConfigField '(\w+)', '(\w+)'") | ForEach-Object {
                    $value = if ($_.Groups[1].Value -eq 'boolean') { 'true' } else { '""' }
                    "    public static final $($_.Groups[1].Value) $($_.Groups[2].Value) = $value;" })
            $buildConfig = Join-Path $work 'BuildConfig.java'
            [IO.File]::WriteAllText($buildConfig, ((@('package io.github.sonsofspartapc;', 'public final class BuildConfig {') + $fields +
                @('    public static final String VERSION_NAME = "";', '}')) -join "`n"))
            $sources = @(Get-ChildItem -LiteralPath (Join-Path $root 'android\app\src\main\java') -Recurse -File -Filter '*.java' |
                    ForEach-Object { '"' + $_.FullName + '"' })
            $compile = Invoke-TimedProgram $javac 180 ((@('-J-XX:-UsePerfData', '-encoding', 'UTF-8', '-proc:none', '--release', '17', '-classpath', "`"$androidJar`"",
                        '-d', "`"$classes`"", "`"$buildConfig`"") + $sources) -join ' ')
            Write-RunLines $compile
            $result = $compile.Code
            if ($result -eq 0) { Write-Host "  Android Java compile: $($sources.Count) app sources against $platform" }
        }
    } else {
        $script = Join-Path $root "tests\android\android_$Part`_tests.ps1"
        $run = Invoke-TimedProgram $shell 120 "-NoProfile -NonInteractive -ExecutionPolicy Bypass -File `"$script`" `"$work`""
        Write-RunLines $run
        $result = $run.Code
    }
} finally {
    $full = [IO.Path]::GetFullPath($work).TrimEnd('\')
    if ($full.StartsWith($temp + '\', [StringComparison]::OrdinalIgnoreCase) -and (Split-Path $full -Leaf) -like 'sos-android-?*') {
        Remove-Item -LiteralPath $full -Recurse -Force -ErrorAction SilentlyContinue
    }
}
if ($null -eq $result) { $result = 1 }
exit $result
