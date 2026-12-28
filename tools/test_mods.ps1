# Checks of the mod loader without the game: mod.json files, the saved choices, and real libraries built from
# tests\example_mod.c being started, refused and reported. No window, game or network.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')

$temp = New-SosTestDirectory 'mods'
try {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $clang = Join-Path $tc.Bin 'clang.exe'
    $clangxx = Join-Path $tc.Bin 'clang++.exe'
    $target = '--target=x86_64-w64-mingw32'
    $include = @('-I', (Join-Path $root 'launcher'), '-I', (Join-Path $root 'src'))
    $libraries = @{ on = @(); off = @('-DEXAMPLE_RESULT=0'); negative = @('-DEXAMPLE_RESULT=-1'); no_start = @('-DEXAMPLE_NO_START') }
    $paths = foreach ($name in 'on', 'off', 'negative', 'no_start') {
        $library = Join-Path $temp "$name.dll"
        & $clang $target '-std=c11' '-Wall' '-Wextra' '-Werror' '-shared' '-static' @include @($libraries[$name]) (Join-Path $root 'tests\example_mod.c') '-o' $library
        if ($LASTEXITCODE -ne 0) { throw "could not build the example mod ($name)" }
        $library
    }
    $exe = Join-Path $temp 'mods_tests.exe'
    & $clangxx $target '-std=c++20' '-Wall' '-Wextra' '-Werror' '-O1' @include (Get-StringDefine 'SOS_PORT_VERSION' '0.0.0') `
        (Join-Path $root 'tests\mods_tests.cpp') (Join-Path $root 'src\runtime_mods.cpp') (Join-Path $root 'launcher\mods.cpp') `
        (Join-Path $root 'src\net\json.cpp') '-o' $exe
    if ($LASTEXITCODE -ne 0) { throw 'could not build the mods test' }
    & $exe (Join-Path $temp 'files') @paths
    if ($LASTEXITCODE -ne 0) { throw 'the mods test failed' }
    foreach ($case in 'none', 'gameplay', 'harmless', 'two', 'shared', 'mixed', 'no_folder', 'asked', 'off', 'no_start', 'no_library', 'build', 'negative') {
        & $exe (Join-Path $temp 'files') @paths $case
        if ($LASTEXITCODE -ne 0) { throw "the mods test failed: $case" }
    }
    Write-Host 'Mods: all checks passed'
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}
