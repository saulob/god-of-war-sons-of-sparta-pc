# Headless checks of Android Game Storage (tests\android_storage_tests.cpp): location record, install targets, moves with
# faults and recovery, old copies and removal safety, on simulated volumes in temporary directories.
[CmdletBinding()]
param([int]$TimeoutSeconds = 300)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')

$temp = New-SosTestDirectory 'android_storage'
trap {
    if (Test-Path -LiteralPath $temp) { Remove-SosTestDirectory $temp }
    break
}

$tc = Resolve-Toolchain 'auto'
$env:PATH = "$($tc.Bin);$env:PATH"
$clangxx = Join-Path $tc.Bin 'clang++.exe'
$prefix = Split-Path $tc.Bin -Parent
$target = '--target=x86_64-w64-mingw32'
$version = [regex]::Match((Get-Content -LiteralPath (Join-Path $root 'CMakeLists.txt') -Raw),
    'project\(sons_of_sparta_pc VERSION (\d+\.\d+\.\d+)').Groups[1].Value
$flags = @('-std=c++23', '-O1', '-Wall', '-Wextra', '-Werror',
    (Get-StringDefine 'SOS_PORT_VERSION' $version), (Get-StringDefine 'SOS_SOURCE_DIR' $root.Replace('\', '/')),
    '-I', (Join-Path $root 'launcher'), '-I', (Join-Path $root 'android\native'), '-I', (Join-Path $root 'src'),
    '-I', (Join-Path $root 'third_party\trg-launcher\include'), '-I', (Join-Path $prefix 'include'))
$sources = @('tests\android_storage_tests.cpp', 'android\native\game_storage.cpp', 'android\native\install_session.cpp',
    'launcher\updater\update_paths.cpp', 'launcher\localization\ui_text.cpp') +
    (@('install_fs', 'install_lock', 'pkg_extract', 'game_install', 'game_files', 'game_profile', 'boot_image',
       'build_diagnostics', 'crypto_win', 'log_scrubber') | ForEach-Object { "launcher\$_.cpp" })

$objects = New-Object System.Collections.Generic.List[string]
foreach ($source in $sources) {
    $object = Join-Path $temp ([IO.Path]::GetFileNameWithoutExtension($source) + '.o')
    & $clangxx $target @flags '-c' (Join-Path $root $source) '-o' $object
    if ($LASTEXITCODE -ne 0) { throw "could not compile $source" }
    $objects.Add($object)
}
$exe = Join-Path $temp 'android_storage_tests.exe'
& $clangxx $target @objects '-L' (Join-Path $prefix 'lib') '-lz' '-lbcrypt' '-lshell32' '-lole32' '-lcomdlg32' '-o' $exe
if ($LASTEXITCODE -ne 0) { throw 'could not link the Game Storage test' }

$run = Invoke-TimedProgram $exe $TimeoutSeconds ''
Write-Host $run.Text.TrimEnd()
Remove-SosTestDirectory $temp
exit $run.Code
