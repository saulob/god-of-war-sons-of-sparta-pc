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

    # The hotkey reaches the feature and nothing else: the loader installs the dedicated input only with its hooks, and the
    # pad reads its own key and button before the game's PS4 mapping (never Cross).
    $loader = [IO.File]::ReadAllText((Join-Path $root 'src/loader.c')).Replace("`r`n", "`n")
    $pad = [IO.File]::ReadAllText((Join-Path $root 'src/runtime_pad.c')).Replace("`r`n", "`n")
    $contracts = [ordered]@{
        'Skip Dialogue installs its own input with its hooks' = $loader.Contains('if (dialogue.dialogue_hooks) runtime_pad_set_skip_dialogue_observer(sos_skip_dialogue_input);')
        'Skip Dialogue Off installs no input' = $loader.Contains('if (!skip_dialogue_wanted) {')
        'the confirm observer is gone' = -not ($loader -match 'sos_skip_dialogue_confirm|runtime_pad_set_confirm_observer') -and -not ($pad -match 'confirm_observer')
        'the pad never feeds Skip Dialogue from Cross' = -not ($pad -match '\(data->buttons & BTN_CROSS\)!=0')
        'the pad reads the saved key and controller button' = $pad.Contains('static int skip_dialogue_held(void)') -and $pad.Contains('SOS_KEY_HOTKEY_SKIP_DIALOGUE') -and $pad.Contains('keys.skip_dialogue_button')
        'a hotkey shared with a menu belongs to the menu' = $pad.Contains('key!=keys.scancode[SOS_KEY_HOTKEY_CHEATS_MENU]') -and $pad.Contains('key!=keys.scancode[SOS_KEY_HOTKEY_WINDOW_MODE]')
        'the release gate also waits for the Skip Dialogue hotkey' = $pad.Contains('(slot==0 && skip_dialogue_held())')
    }
    foreach ($name in $contracts.Keys) {
        if ($contracts[$name]) { Write-Host "  [ok]   $name" } else { Write-Host "  [fail] $name"; $result = 1 }
    }

    & (Join-Path $PSScriptRoot 'test_pad_input.ps1') -SkipHotkeysOnly
    if ($LASTEXITCODE -ne 0) { $result = $LASTEXITCODE }
    & (Join-Path $PSScriptRoot 'test_launcher.ps1') -SettingsOnly
    if ($LASTEXITCODE -ne 0) { $result = $LASTEXITCODE }
} finally {
    Remove-SosTestDirectory $temp
}
exit $result
