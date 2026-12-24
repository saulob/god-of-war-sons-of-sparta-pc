# Headless checks of the launcher: page order, page icons at 100%, 150% and 225%, header art placement, settings,
# key bindings, game process arguments, the game identity, the supported-build names, the TRG patch set and what the
# launcher must not contain (another game's identity). No window, game or network.
[CmdletBinding()]
param([switch]$LauncherOnly, [switch]$SettingsOnly)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')

$temp = New-SosTestDirectory 'launcher'
trap {
    if (Test-Path -LiteralPath $temp) { Remove-SosTestDirectory $temp }
    break
}

$version = [regex]::Match((Get-Content -LiteralPath (Join-Path $root 'CMakeLists.txt') -Raw),
    'project\(sons_of_sparta_pc VERSION (\d+\.\d+\.\d+)').Groups[1].Value
if (-not $version) { throw 'CMakeLists.txt has no project version' }
$tc = Resolve-Toolchain 'auto'
$env:PATH = "$($tc.Bin);$env:PATH"
$clang = Join-Path $tc.Bin 'clang.exe'
$clangxx = Join-Path $tc.Bin 'clang++.exe'
$prefix = Split-Path $tc.Bin -Parent
$target = '--target=x86_64-w64-mingw32'
$include = @('-I', (Join-Path $root 'launcher'), '-I', (Join-Path $root 'src'), '-I', (Join-Path $root 'gpu\shim'),
             '-I', (Join-Path $root 'third_party\trg-launcher\include'), '-I', (Join-Path $prefix 'include'))

$iconSource = Join-Path $temp 'page_icon_data.cpp'
$iconTest = New-SosTestDirectory 'page_icons'
try {
    $cmake = Join-Path $tc.Bin 'cmake.exe'
    $assetDir = (New-Item -ItemType Directory -Path (Join-Path $iconTest 'icons')).FullName
    Get-ChildItem -LiteralPath (Join-Path $root 'assets\launcher\icons') -Filter '*.svg' |
        Copy-Item -Destination $assetDir
    [IO.File]::WriteAllText((Join-Path $iconTest 'CMakeLists.txt'), @'
cmake_minimum_required(VERSION 3.24)
project(page_icon_test LANGUAGES CXX)
include("${SOS_ROOT}/launcher/page_icon_assets.cmake")
sos_embed_page_icons("${CMAKE_CURRENT_SOURCE_DIR}/icons")
add_library(page_icon_probe STATIC "${SOS_PAGE_ICON_SOURCE}")
set_target_properties(page_icon_probe PROPERTIES PREFIX "" SUFFIX ".a")
target_include_directories(page_icon_probe PRIVATE "${SOS_ROOT}/launcher")
add_dependencies(page_icon_probe sos_page_icons)
'@)
    $iconBuild = Join-Path $iconTest 'build'
    & $cmake -S $iconTest -B $iconBuild -G Ninja "-DCMAKE_CXX_COMPILER=$($clangxx.Replace('\', '/'))" "-DSOS_ROOT=$($root.Replace('\', '/'))"
    if ($LASTEXITCODE -ne 0) { throw 'could not configure the icon generator' }
    $generated = Join-Path $iconBuild 'generated\page_icon_data.cpp'
    $archive = Join-Path $iconBuild 'page_icon_probe.a'
    function Build-PageIcons {
        & $cmake --build $iconBuild --target page_icon_probe
        if ($LASTEXITCODE -ne 0) { throw 'could not generate the embedded page icons' }
    }
    Build-PageIcons
    $first = (Get-FileHash -LiteralPath $generated).Hash
    $unchanged = (Get-Item -LiteralPath $generated).LastWriteTimeUtc
    $archiveFirst = (Get-FileHash -LiteralPath $archive).Hash
    $archiveTime = (Get-Item -LiteralPath $archive).LastWriteTimeUtc
    Build-PageIcons
    if ((Get-Item -LiteralPath $generated).LastWriteTimeUtc -ne $unchanged -or
        (Get-Item -LiteralPath $archive).LastWriteTimeUtc -ne $archiveTime) {
        throw 'an unchanged icon rebuilt the generated resource'
    }
    $onlineIcon = Join-Path $assetDir 'online.svg'
    $original = [IO.File]::ReadAllBytes($onlineIcon)
    [IO.File]::AppendAllText($onlineIcon, "<!-- incremental build -->`n")
    [IO.File]::SetLastWriteTimeUtc($onlineIcon, $unchanged.AddDays(-1))
    Build-PageIcons
    if ((Get-FileHash -LiteralPath $generated).Hash -eq $first -or
        (Get-FileHash -LiteralPath $archive).Hash -eq $archiveFirst) {
        throw 'an Online SVG with an older timestamp did not invalidate the generated resource'
    }
    [IO.File]::WriteAllBytes($onlineIcon, $original)
    [IO.File]::SetLastWriteTimeUtc($onlineIcon, $unchanged.AddDays(-1))
    Build-PageIcons
    if ((Get-FileHash -LiteralPath $generated).Hash -ne $first) { throw 'the original Globe did not regenerate' }
    Copy-Item -LiteralPath $generated -Destination $iconSource
    Write-Host 'Page icon generator: 3 incremental checks passed'
} finally {
    Remove-SosTestDirectory $iconTest -AllowSubdirectories
}

$objects = New-Object System.Collections.Generic.List[string]
function Compile([string]$Compiler, [string[]]$Flags, [string]$Source, [string]$Name) {
    $object = Join-Path $temp ($Name + '.o')
    & $Compiler $target @Flags @include (Get-StringDefine 'SOS_PORT_VERSION' $version) '-c' $Source '-o' $object
    if ($LASTEXITCODE -ne 0) { throw "could not compile $Source" }
    $objects.Add($object)
}

$flags20 = @('-std=c++20', '-Wall', '-Wextra', '-Werror', '-O1')
$root_text = $root.Replace('\', '/')
Compile $clangxx ($flags20 + (Get-StringDefine 'SOS_SOURCE_DIR' $root_text)) (Join-Path $root 'tests\launcher_tests.cpp') 'launcher_tests'
foreach ($name in 'options', 'settings', 'online_settings', 'page_icons', 'header_art', 'game_process', 'game_files', 'game_profile', 'crypto_win', 'resolution') {
    Compile $clangxx $flags20 (Join-Path $root "launcher\$name.cpp") $name
}
Compile $clangxx $flags20 (Join-Path $root 'launcher\localization\ui_text.cpp') 'ui_text'
foreach ($source in @(@('launcher\save_integrity.cpp', 'save_integrity'), @('launcher\save_lineage.cpp', 'save_lineage'),
                      @('src\net\json.cpp', 'net_json'), @('src\online\random.cpp', 'online_random'),
                      @('src\online\sha256.cpp', 'online_sha256'))) {
    Compile $clangxx $flags20 (Join-Path $root $source[0]) $source[1]
}
Compile $clangxx $flags20 $iconSource 'page_icon_data'
foreach ($name in 'settings', 'platform') {
    Compile $clangxx @('-std=c++17', '-O1', '-D_CRT_SECURE_NO_WARNINGS') (Join-Path $root "third_party\trg-launcher\src\$name.cpp") "trg_$name"
}
Compile $clang @('-std=c11', '-Wall', '-Wextra', '-Werror', '-O1') (Join-Path $root 'src\sos_keys.c') 'sos_keys'
Compile $clang @('-std=c11', '-Wall', '-Wextra', '-Werror', '-O1') (Join-Path $root 'launcher\controller_prompts.c') 'controller_prompts'
Compile $clang @('-std=c11', '-Wall', '-Wextra', '-Werror', '-O1') (Join-Path $root 'src\sos_hermes_unlock.c') 'sos_hermes_unlock'
Compile $clang @('-std=c11', '-Wall', '-Wextra', '-Werror', '-O1') (Join-Path $root 'src\sos_pit_unlock.c') 'sos_pit_unlock'

# Only a full build links the window and its Online page, so their sources are at least compiled here.
foreach ($name in 'launcher', 'online_page') {
    & $clangxx $target @flags20 '-fsyntax-only' '-DNOMINMAX' @include '-I' (Join-Path $root 'gpu\third_party\imgui') (Get-StringDefine 'SOS_PORT_VERSION' $version) (Join-Path $root "launcher\$name.cpp")
    if ($LASTEXITCODE -ne 0) { throw "launcher\$name.cpp does not compile" }
}

$exe = Join-Path $temp 'test_launcher.exe'
& $clangxx $target @objects '-L' (Join-Path $prefix 'lib') '-lSDL3' '-lshell32' '-lole32' '-lcomdlg32' '-lwinhttp' '-lbcrypt' '-o' $exe
if ($LASTEXITCODE -ne 0) { throw 'could not link the launcher test' }

if ($SettingsOnly) { & $exe '--settings' } else { & $exe }
$result = $LASTEXITCODE
if ($LauncherOnly -or $SettingsOnly) {
    Remove-SosTestDirectory $temp
    exit $result
}

# The window fit and the data folder tests share the launcher's objects.
$shared = @($objects | Where-Object { (Split-Path $_ -Leaf) -ne 'launcher_tests.o' })
foreach ($test in @(@{ Name = 'window_fit_tests'; Extra = @() }, @{ Name = 'paths_tests'; Extra = @('paths') },
                    @{ Name = 'online_settings_tests'; Extra = @() })) {
    $testObjects = New-Object System.Collections.Generic.List[string]
    $object = Join-Path $temp ($test.Name + '.o')
    & $clangxx $target @flags20 @include '-c' (Join-Path $root "tests\$($test.Name).cpp") '-o' $object
    if ($LASTEXITCODE -ne 0) { throw "could not compile $($test.Name)" }
    $testObjects.Add($object)
    foreach ($name in $test.Extra) {
        $extra = Join-Path $temp ($name + '.o')
        & $clangxx $target @flags20 @include (Get-StringDefine 'SOS_PORT_VERSION' $version) '-c' (Join-Path $root "launcher\$name.cpp") '-o' $extra
        if ($LASTEXITCODE -ne 0) { throw "could not compile $name" }
        $testObjects.Add($extra)
    }
    $testExe = Join-Path $temp ($test.Name + '.exe')
    & $clangxx $target @testObjects @shared '-L' (Join-Path $prefix 'lib') '-lSDL3' '-lshell32' '-lole32' '-lcomdlg32' '-lwinhttp' '-lbcrypt' '-o' $testExe
    if ($LASTEXITCODE -ne 0) { throw "could not link $($test.Name)" }
    if ($test.Name -eq 'online_settings_tests') {
        $settingsFile = Join-Path $temp 'online-round-trip.ini'
        & $testExe $settingsFile
        if ($LASTEXITCODE -ne 0) { $result = $LASTEXITCODE }
        & $testExe $settingsFile '--verify-restart'
    } else {
        & $testExe
    }
    if ($LASTEXITCODE -ne 0) { $result = $LASTEXITCODE }
}

# The production resources must give the runtime's narrow file calls the UTF-8 code page.
$versionParts = $version.Replace('.', ',')
[IO.File]::WriteAllText((Join-Path $temp 'sos_version.h'),
    "#define SOS_VERSION_NUMBERS $versionParts,0`n#define SOS_FILE_VERSION_STRING `"$version.0`"`n#define SOS_VERSION_STRING `"$version`"`n")
$resource = Join-Path $temp 'sons_of_sparta_res.o'
& (Join-Path $tc.Bin 'windres.exe') '-I' $temp '-I' (Join-Path $root 'src') (Join-Path $root 'src\sons_of_sparta.rc') '-O' 'coff' '-o' $resource
if ($LASTEXITCODE -ne 0) { throw 'could not compile src\sons_of_sparta.rc' }
$manifestExe = Join-Path $temp 'manifest_tests.exe'
& $clang $target '-std=c11' '-Wall' '-Wextra' '-Werror' (Join-Path $root 'tests\manifest_tests.c') $resource '-o' $manifestExe
if ($LASTEXITCODE -ne 0) { throw 'could not link manifest_tests' }
& $manifestExe $temp.Replace([IO.Path]::DirectorySeparatorChar, '/')
if ($LASTEXITCODE -ne 0) { $result = $LASTEXITCODE }

Remove-SosTestDirectory $temp
exit $result
