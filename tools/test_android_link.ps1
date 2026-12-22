# The symbols libsos_android.so takes from this project: the Android sides built for the desktop host
# (tests\android_link_tests.cpp), their registration in the Android build, the link model of android-link-audit.ps1 and,
# when the Android objects are current, the unresolved symbols of the real link. Nothing is linked for Android, and no
# game, window or audio device is started.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')
. (Join-Path $PSScriptRoot 'android_link_model.ps1')
$script:result = 0

function Test-Case([bool]$Passed, [string]$Name) {
    if ($Passed) { Write-Host "  [ok]   $Name" } else { Write-Host "  [fail] $Name"; $script:result = 1 }
}
function Read-Source([string]$Path) { [IO.File]::ReadAllText((Join-Path $root $Path)) }

$build = New-SosTestDirectory 'android_link'
$scratch = New-SosTestDirectory 'android_link_sound'
try {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $exe = Join-Path $build 'android_link_tests.exe'
    & (Join-Path $tc.Bin 'clang++.exe') '--target=x86_64-w64-mingw32' '-std=c++20' '-Wall' '-Wextra' '-Werror' `
        '-I' (Join-Path $root 'src') '-I' (Join-Path $root 'android\native') '-I' (Join-Path $root 'gpu\shim') `
        (Join-Path $root 'tests\android_link_tests.cpp') '-o' $exe
    if ($LASTEXITCODE -ne 0) { throw 'could not compile tests\android_link_tests.cpp' }
    $run = Invoke-TimedProgram $exe 30 ('"' + $scratch + '"')
    ($run.Text -split "`r?`n") | Where-Object { $_ -match '\[(ok|fail)\]|^FAIL|timed out' } | ForEach-Object { Write-Host $_ }
    Test-Case ($run.Code -eq 0) 'locale, input focus, WAV decoding and the AAudio trophy chime behave on the host'
    Test-Case (@(Get-ChildItem -LiteralPath $scratch -Force).Count -eq 0) 'the sound tests left nothing behind'
} finally {
    Remove-SosTestDirectory $build
    Remove-SosTestDirectory $scratch
}

# Every dcpgpu_ function window.cpp defines that the Android sources call must exist on Android, where window.cpp is
# replaced by gpu_window_android.cpp.
$window = Read-Source 'gpu\shim\window.cpp'
$androidWindow = Read-Source 'android\native\gpu_window_android.cpp'
$callers = @(Get-ChildItem -LiteralPath (Join-Path $root 'src') -Filter '*.c' | Where-Object { $_.Name -ne 'runtime_pad.c' }) +
    @(Get-ChildItem -LiteralPath (Join-Path $root 'android\native') -Filter '*.c*' | Where-Object { $_.Name -ne 'gpu_window_android.cpp' })
$calls = ($callers | ForEach-Object { [IO.File]::ReadAllText($_.FullName) }) -join "`n"
$needed = @([regex]::Matches($window, '(?m)^extern "C" [^\r\n(]*?\b(dcpgpu_\w+)\(') | ForEach-Object { $_.Groups[1].Value } |
    Where-Object { $calls -match "\b$_\(" })
$absent = @($needed | Where-Object { $androidWindow -notmatch "(?m)^[^\r\n=]*\b$_\([^;]*\{" })
Test-Case ($needed.Count -ge 2 -and -not $absent.Count) "gpu_window_android.cpp defines the window functions the Android runtime calls ($($needed -join ', ')) $($absent -join ', ')"
Test-Case ($androidWindow -match '(?s)void dcpgpu_touch_release\(void\) \{\s*runtime_pad_android_release\(\);') 'leaving the game releases the on-screen controls, touch surface and gamepads'

$activity = Read-Source 'android\app\src\main\java\io\github\sonsofspartapc\GameActivity.java'
$published = { param($source) ([regex]::Matches($source, 'NativeBridge\.nativeGameInputFocus\(')).Count -eq 3 -and
    $source.Contains('nativeGameInputFocus(focus && foreground)') -and $source.Contains('nativeGameInputFocus(hasWindowFocus())') -and
    $source.Contains('nativeGameInputFocus(false)') }
Test-Case ((& $published $activity) -and -not (& $published $activity.Replace('NativeBridge.nativeGameInputFocus(false);', ''))) 'the game screen reports input focus on focus changes, resume and pause'

$gpuCmake = Read-Source 'android\native\gpu.cmake'
Test-Case ($gpuCmake -match 'target_link_libraries\(sos_android PRIVATE sos_gpu_android jnigraphics\)') 'libjnigraphics (AImageDecoder) is linked into libsos_android.so'
$cmake = $gpuCmake + (Read-Source 'android\native\CMakeLists.txt')
Test-Case ($cmake -notmatch 'SDL3::|libSDL3|-lSDL3|find_package\(SDL') 'the Android package links no SDL library'

$sound = Read-Source 'src\trophies\trophy_sound.h'
$soundAndroid = Read-Source 'src\trophies\trophy_sound_android.h'
Test-Case ($sound -match '(?s)#ifdef __ANDROID__\s*#include "trophies/trophy_sound_android.h"\s*#else\s*#include <SDL3/SDL.h>' -and
    $soundAndroid -notmatch 'SDL') 'trophy sounds use AAudio on Android and SDL on the desktop'
$overlay = Read-Source 'gpu\shim\dcp_overlay_generic.cpp'
$launcher = Read-Source 'launcher\launcher.cpp'
$localeRule = '(?s)std::string language, country;\s*#ifdef __ANDROID__\s*SosSystemLocale\(language, country\);\s*#else.*?SDL_GetPreferredLocales.*?SetUiLanguage\(saved, language, country\);'
Test-Case ($overlay -match $localeRule -and $launcher -match $localeRule -and
    (Read-Source 'gpu\shim\dcp_trophy_overlay.cpp').Contains('return sos::UiPortuguese();')) 'the game overlays and the launcher resolve the saved language over the same system locale'

$ndk = Join-Path $env:LOCALAPPDATA 'Android\Sdk\ndk\30.0.16248370\toolchains\llvm\prebuilt\windows-x86_64'
$jnigraphics = Join-Path $ndk 'sysroot\usr\lib\aarch64-linux-android\30\libjnigraphics.so'
if (Test-Path -LiteralPath $jnigraphics) {
    $used = @([regex]::Matches((Read-Source 'android\native\gpu_png_android.cpp'), '\b(AImageDecoder\w*)\(') |
        ForEach-Object { $_.Groups[1].Value } | Select-Object -Unique)
    $exports = @(ConvertFrom-NmOutput (& (Join-Path $ndk 'bin\llvm-nm.exe') -A -D --defined-only $jnigraphics))[0].Defined
    $absent = @($used | Where-Object { -not $exports.Contains($_) })
    Test-Case ($used.Count -ge 9 -and -not $absent.Count) "the NDK's libjnigraphics.so (API 30) exports the $($used.Count) decoder functions used $($absent -join ', ')"
} else {
    Write-Host '  DATA UNAVAILABLE: no NDK 30.0.16248370; libjnigraphics exports not inspected'
}

$nm = @(
    'main.o: U needed', 'main.o: U from_shared', 'main.o:                  w optional', 'main.o: U __start_section',
    'main.o: 0000000000000000 T main', 'lib.a:used.o: 0000000000000000 T needed', 'lib.a:used.o: U missing',
    'lib.a:unused.o: 0000000000000000 T spare', 'lib.a:unused.o: U never_reported')
$units = ConvertFrom-NmOutput $nm
$exported = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
[void]$exported.Add('from_shared')
$found = @(Resolve-SosLink @($units | Where-Object { $_.Name -eq 'main.o' }) @($units | Where-Object { $_.Name -ne 'main.o' }) $exported)
Test-Case ($found.Count -eq 1 -and $found[0].Symbol -eq 'missing' -and $found[0].Users[0] -eq 'lib.a:used.o') 'the link model pulls only the archive members a link needs and reports their missing symbols'

# The real link: only when the objects of the files that carry these symbols are newer than their sources.
$buildDir = Find-SosAndroidBuildDir $root
$state = 'no configured Android build'
if ($buildDir) {
    $sources = @('android\native\gpu_window_android.cpp', 'android\native\gpu.cmake', 'src\trophies\trophy_sound.h',
        'src\trophies\trophy_sound_android.h', 'gpu\shim\dcp_trophy_overlay.cpp') | ForEach-Object {
        (Get-Item -LiteralPath (Join-Path $root $_)).LastWriteTimeUtc } | Sort-Object | Select-Object -Last 1
    $outputs = @('android\native\libsos_gpu_android.a', 'android\native\CMakeFiles\sos_android.dir\__\__\launcher\trophy_page.cpp.o') |
        ForEach-Object { Join-Path $buildDir $_ }
    $state = 'the Android objects are older than the sources; build them first'
    if (-not @($outputs | Where-Object { -not (Test-Path -LiteralPath $_) -or (Get-Item -LiteralPath $_).LastWriteTimeUtc -lt $sources }).Count) {
        $link = Get-SosAndroidLink $buildDir
        $missing = @(Get-SosUnresolvedSymbols $link)
        Test-Case (-not $missing.Count) "the built objects leave no unresolved symbol $(($missing | ForEach-Object { $_.Symbol }) -join ', ')"
        $state = ''
    }
}
if ($state) { Write-Host "  DATA UNAVAILABLE: real link symbols not checked: $state" }

if ($script:result) { Write-Output 'FAIL  Android link tests' } else { Write-Output 'PASS  Android link tests' }
exit $script:result
