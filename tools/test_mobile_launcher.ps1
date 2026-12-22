# Headless checks of the Android launcher layout: bottom bar and sheets, rotation, font scale, GPU Driver section,
# sponsor button, On-screen Controller switch and controller navigation, drawn on a bare Dear ImGui context. No window.
[CmdletBinding()]
param([int]$TimeoutSeconds = 120)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')

if (-not (Test-Path -LiteralPath (Join-Path $root 'third_party\trg-launcher\include\trg\launcher.h'))) {
    throw 'third_party\trg-launcher is missing: run tools\build.ps1 once, which fetches and patches it'
}

$temp = New-SosTestDirectory 'mobile_launcher'
trap {
    if (Test-Path -LiteralPath $temp) { Remove-SosTestDirectory $temp }
    break
}

$tc = Resolve-Toolchain 'auto'
$env:PATH = "$($tc.Bin);$env:PATH"
$clangxx = Join-Path $tc.Bin 'clang++.exe'
$prefix = Split-Path $tc.Bin -Parent
$target = '--target=x86_64-w64-mingw32'
$imgui = Join-Path $root 'gpu\third_party\imgui'
$trg = Join-Path $root 'third_party\trg-launcher'
$include = @('-I', (Join-Path $root 'launcher'), '-I', (Join-Path $root 'android\native'), '-I', (Join-Path $root 'src'), '-I', $imgui, '-I', (Join-Path $trg 'include'), '-I', (Join-Path $prefix 'include'))

$objects = New-Object System.Collections.Generic.List[string]
function Compile([string[]]$Flags, [string]$Source, [string]$Name) {
    $object = Join-Path $temp ($Name + '.o')
    & $clangxx $target @Flags @include '-c' $Source '-o' $object
    if ($LASTEXITCODE -ne 0) { throw "could not compile $Source" }
    $objects.Add($object)
}

$strict = @('-std=c++20', '-Wall', '-Wextra', '-Werror', '-O1')
$cxx17 = @('-std=c++17', '-O1', '-D_CRT_SECURE_NO_WARNINGS')
Compile ($strict + (Get-StringDefine 'SOS_SOURCE_DIR' $root.Replace('\', '/'))) (Join-Path $root 'tests\mobile_launcher_tests.cpp') 'mobile_launcher_tests'
foreach ($name in 'mobile_dialog', 'android_driver_page') { Compile $strict (Join-Path $root "launcher\$name.cpp") $name }
Compile $strict (Join-Path $root 'launcher\localization\ui_text.cpp') 'ui_text'
# The Game Storage page and the installer it plans for.
$version = [regex]::Match((Get-Content -LiteralPath (Join-Path $root 'CMakeLists.txt') -Raw),
    'project\(sons_of_sparta_pc VERSION (\d+\.\d+\.\d+)').Groups[1].Value
$installer = @('-std=c++23', '-Wall', '-Wextra', '-Werror', '-O1', (Get-StringDefine 'SOS_PORT_VERSION' $version))
foreach ($name in 'android_storage_page', 'file_browser', 'install_fs', 'install_lock', 'pkg_extract', 'game_install',
                  'game_files', 'game_profile', 'boot_image', 'build_diagnostics', 'crypto_win', 'log_scrubber') {
    Compile $installer (Join-Path $root "launcher\$name.cpp") $name
}
Compile $installer (Join-Path $root 'android\native\game_storage.cpp') 'game_storage'
foreach ($name in 'imgui', 'imgui_draw', 'imgui_tables', 'imgui_widgets') { Compile @('-std=c++17', '-O1') (Join-Path $imgui "$name.cpp") $name }
foreach ($name in 'launcher', 'headers', 'settings', 'platform') { Compile $cxx17 (Join-Path $trg "src\$name.cpp") "trg_$name" }

$exe = Join-Path $temp 'mobile_launcher_tests.exe'
& $clangxx $target @objects '-L' (Join-Path $prefix 'lib') '-lz' '-lbcrypt' '-lshell32' '-lole32' '-lcomdlg32' '-lwinhttp' '-limm32' '-o' $exe
if ($LASTEXITCODE -ne 0) { throw 'could not link the mobile launcher test' }

$out = Join-Path $temp 'out.txt'
$err = Join-Path $temp 'err.txt'
$process = Start-Process -FilePath $exe -WorkingDirectory $temp -NoNewWindow -PassThru -RedirectStandardOutput $out -RedirectStandardError $err
$null = $process.Handle
if (-not $process.WaitForExit($TimeoutSeconds * 1000)) {
    $process.Kill()
    $process.WaitForExit()
    Get-Content -LiteralPath $out, $err -ErrorAction SilentlyContinue | Write-Host
    Remove-SosTestDirectory $temp
    throw "mobile_launcher_tests did not finish in $TimeoutSeconds s"
}
Get-Content -LiteralPath $out, $err -ErrorAction SilentlyContinue | Write-Host
$result = $process.ExitCode
Remove-SosTestDirectory $temp
exit $result
