[CmdletBinding()]
param()

. (Join-Path $PSScriptRoot '_common.ps1')
$root = $script:RepoRoot
$temp = New-SosTestDirectory 'reveal_full_map'
try {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $src = Join-Path $root 'src'
    $launcher = Join-Path $root 'launcher'
    $flags = @('--target=x86_64-w64-mingw32', '-Wall', '-Wextra', '-Werror', '-O1', '-I', $src, '-I', $launcher)
    $objects = @()
    foreach ($name in 'src/sos_reveal_full_map', 'src/sos_reveal_map_points', 'src/sos_hermes_unlock', 'src/sos_pit_unlock', 'src/sos_skip_intro',
                      'src/sos_cheat_patch', 'launcher/controller_prompts') {
        $object = Join-Path $temp ((Split-Path $name -Leaf) + '.o')
        & (Join-Path $tc.Bin 'clang.exe') @flags '-std=c11' '-c' (Join-Path $root "$name.c") '-o' $object
        if ($LASTEXITCODE -ne 0) { throw "could not compile $name.c" }
        $objects += $object
    }
    $exe = Join-Path $temp 'reveal_full_map_tests.exe'
    & (Join-Path $tc.Bin 'clang++.exe') @flags '-std=c++20' (Get-StringDefine 'SOS_SOURCE_DIR' $root.Replace('\', '/')) `
        (Join-Path $root 'tests/reveal_full_map_tests.cpp') (Join-Path $launcher 'game_profile.cpp') @objects '-pthread' '-o' $exe
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the Reveal Full Map test' }
    & $exe
    $result = $LASTEXITCODE
    $model = Join-Path $temp 'reveal_map_points_model_tests.exe'
    & (Join-Path $tc.Bin 'clang.exe') @flags '-std=c11' (Join-Path $root 'tests/reveal_map_points_model_tests.c') `
        (Join-Path $temp 'sos_cheat_patch.o') '-pthread' '-o' $model
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the Reveal Full Map marker lifecycle test' }
    & $model
    if ($LASTEXITCODE -ne 0) { $result = $LASTEXITCODE }
    $python = Get-Python
    if (-not $python) { throw 'Python 3 is required for the map catalog checks' }
    & $python.Exe @($python.Args) '-B' (Join-Path $root 'scripts/reveal_map_points_assets.py')
    if ($LASTEXITCODE -ne 0) { $result = $LASTEXITCODE }
} finally {
    Remove-SosTestDirectory $temp
}
exit $result
