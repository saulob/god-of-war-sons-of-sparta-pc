[CmdletBinding()]
param()

. (Join-Path $PSScriptRoot '_common.ps1')
$root = $script:RepoRoot
$temp = New-SosTestDirectory 'skip_dialogue'
try {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $exe = Join-Path $temp 'skip_dialogue_tests.exe'
    $flags = @('--target=x86_64-w64-mingw32', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror',
              '-I', (Join-Path $root 'src'), '-I', (Join-Path $root 'launcher'))
    $sources = @('tests/skip_dialogue_tests.c', 'src/sos_cheat_patch.c', 'src/sos_skip_intro.c', 'src/sos_reveal_full_map.c') |
        ForEach-Object { Join-Path $root $_ }
    & (Join-Path $tc.Bin 'clang.exe') @flags @sources '-pthread' '-o' $exe
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the Skip Dialogue tests' }
    $python = Get-Python
    if (-not $python) { throw 'Python 3 is required for the Skip Dialogue image checks' }
    & $python.Exe @($python.Args) '-B' '-I' (Join-Path $root 'scripts/skip_dialogue_check.py') $exe
    $result = $LASTEXITCODE
    & (Join-Path $PSScriptRoot 'test_pad_input.ps1') -ConfirmOnly
    if ($LASTEXITCODE -ne 0) { $result = $LASTEXITCODE }
    & (Join-Path $PSScriptRoot 'test_launcher.ps1') -SettingsOnly
    if ($LASTEXITCODE -ne 0) { $result = $LASTEXITCODE }
} finally {
    Remove-SosTestDirectory $temp
}
exit $result
