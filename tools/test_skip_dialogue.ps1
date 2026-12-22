# Headless tests of Skip Dialogue and Cutscene Fast Forward: the handlers and native stubs, both builds' hook tables on the
# real boot images, and the whole path from a control to the skipped line through the production pads (src/runtime_pad.c and
# android/native/runtime_pad_android.c, read by scePadReadState), with mutated copies that must fail for the named reason.
[CmdletBinding()]
param([switch]$PadOnly)

. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')
$root = $script:RepoRoot
$temp = New-SosTestDirectory 'skip_dialogue'
try {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $clang = Join-Path $tc.Bin 'clang.exe'
    $result = 0
    $padSource = Join-Path $root 'src/runtime_pad.c'

    # One object per unit: a mutated workspace recompiles the unit that holds the mutated file and links the others' objects.
    $units = @{
        plain = @{ Source = 'tests/skip_dialogue_tests.c'; Flags = @() }
        skip = @{ Source = 'tests/skip_dialogue_tests.c'; Flags = @('-DPAD_DRIVER') }
        android = @{ Source = 'tests/android_pad_tests.c'; Flags = @('-DPAD_DRIVER') }
        androidpad = @{ Source = 'tests/android_pad_tests.c'; Flags = @() }
        desktop = @{ Source = 'tools/pad_input_tests.c'; Flags = @('-DPAD_DRIVER') }
        patch = @{ Source = 'src/sos_cheat_patch.c'; Flags = @() }
        intro = @{ Source = 'src/sos_skip_intro.c'; Flags = @() }
        map = @{ Source = 'src/sos_reveal_full_map.c'; Flags = @() }
        owner = @{ Source = 'android/native/dcp_pad_owner.c'; Flags = @() }
        touch = @{ Source = 'android/native/dcp_touchscreen.c'; Flags = @() }
        bindings = @{ Source = 'src/sos_keys.c'; Flags = @() }
    }
    $programs = [ordered]@{
        androidpad = @('androidpad', 'owner', 'touch', 'bindings')
        android = @('skip', 'android', 'owner', 'touch', 'bindings', 'patch', 'intro', 'map')
        desktop = @('skip', 'desktop', 'patch', 'intro', 'map')
        plain = @('plain', 'patch', 'intro', 'map')
    }
    function Build-Unit([string]$Unit, [string]$Folder, [string]$Workspace = '') {
        $base = if ($Workspace) { $Workspace } else { $root }
        $includes = @(if ($Workspace) { $Workspace }) + @($root) | ForEach-Object {
            foreach ($dir in 'src', 'android/native', 'gpu/shim', 'launcher', 'tests', 'tools') { '-I'; (Join-Path $_ $dir) } }
        $pad = if ($Workspace) { Join-Path $Workspace 'src/runtime_pad.c' } else { $padSource }
        $define = Get-StringDefine 'PAD_SOURCE' $pad.Replace('\', '/')
        & $clang '--target=x86_64-w64-mingw32' '-std=gnu11' '-O1' '-Wall' '-Wextra' '-Werror' '-D_WIN32_WINNT=0x0A00' $includes $define `
            @($units[$Unit].Flags) '-c' (Join-Path $base $units[$Unit].Source) '-o' (Join-Path $Folder "$Unit.o")
        return $LASTEXITCODE -eq 0
    }
    function Build-Program([string]$Program, [string]$Folder, [string]$Objects, [string]$Changed = '') {
        $inputs = @($programs[$Program] | ForEach-Object { Join-Path $(if ($_ -eq $Changed) { $Folder } else { $Objects }) "$_.o" })
        $output = Join-Path $Folder "skip_$Program.exe"
        & $clang '--target=x86_64-w64-mingw32' @inputs '-pthread' '-o' $output
        if ($LASTEXITCODE -ne 0) { throw "could not link the $Program test" }
        return $output
    }
    foreach ($unit in $units.Keys) {
        if (-not (Build-Unit $unit $temp)) { throw "could not compile $($units[$unit].Source)" }
    }
    foreach ($program in 'androidpad', 'android', 'desktop') {
        $run = Invoke-TimedProgram (Build-Program $program $temp $temp) 60
        ($run.Text -split "`r?`n") | Where-Object { $_ -match 'FAIL|to the skipped line|\d+ checks|timed out' } | ForEach-Object { Write-Host "  $($_.Trim())" }
        if ($run.Code -ne 0) { Write-Host "  [fail] the $program program (exit $($run.Code))"; $result = 1 }
    }

    $images = @(foreach ($version in '1.00', '1.01') { Join-Path $root "build/image/CUSA57767-$version/boot.bin" })
    $haveImages = -not @($images | Where-Object { -not (Test-Path -LiteralPath $_ -PathType Leaf) }).Count
    $android = 'android/native/runtime_pad_android.c'
    $skip = 'src/sos_skip_dialogue.c'
    $desktop = 'src/runtime_pad.c'
    $mutations = @(
        @{ File = $android; Unit = 'android'; Program = 'android'; Expect = 'on-screen controller to the skipped line: FAIL'; Keep = 'gamepad to the skipped line: ok'
           Old = 'skip_dialogue_down |= RUNTIME_SKIP_FROM_SCREEN;'; New = '(void)v;'; What = 'the on-screen button never reaches Skip Dialogue' }
        @{ File = $android; Unit = 'android'; Program = 'android'; Expect = 'gamepad to the skipped line: FAIL'; Keep = 'on-screen controller to the skipped line: ok'
           Old = 'if (slot == 0 && game_read && (out->buttons & skip_dialogue_bit)) skip_dialogue_down |= RUNTIME_SKIP_FROM_GAMEPAD;'; New = ''; What = 'the Android gamepad never reaches Skip Dialogue' }
        @{ File = 'android/native/pad_android_map.h'; Unit = 'android'; Program = 'android'; Expect = 'gamepad to the skipped line: FAIL'; Keep = 'on-screen controller to the skipped line: ok'
           Old = 'case DCP_AKEY_BUTTON_Y: return BTN_TRIANGLE;'; New = 'case DCP_AKEY_BUTTON_Y: return BTN_SQUARE;'; What = 'Y mapped to another PS4 button' }
        @{ File = $android; Unit = 'android'; Program = 'android'; Expect = 'on-screen controller to the skipped line: FAIL'
           Old = '    skip_dialogue_bit = bit;'; New = ''; What = 'the saved Skip Dialogue button is ignored on Android' }
        @{ File = $android; Unit = 'android'; Program = 'android'; Expect = 'on-screen controller to the skipped line: FAIL'
           Old = 'const int blocked = slots[0].hold_after_capture || !(focus & 1u) || dcpgpu_overlay_captures_input();'; New = 'const int blocked = 0;'; What = 'a press under an overlay counts' }
        @{ File = $desktop; Unit = 'desktop'; Program = 'desktop'; Expect = 'keyboard to the skipped line: FAIL'; Keep = 'gamepad to the skipped line: ok'
           Old = 'return RUNTIME_SKIP_FROM_KEYBOARD;'; New = 'return 0;'; What = 'the keyboard key never reaches Skip Dialogue' }
        @{ File = $desktop; Unit = 'desktop'; Program = 'desktop'; Expect = 'gamepad to the skipped line: FAIL'; Keep = 'keyboard to the skipped line: ok'
           Old = '? RUNTIME_SKIP_FROM_GAMEPAD : 0;'; New = '? 0 : 0;'; What = 'the desktop gamepad never reaches Skip Dialogue' }
        @{ File = $skip; Unit = 'skip'; Program = 'android'; Expect = 'game\.manual\.finished'
           Old = 'X(Update, on_update)'; New = 'X(Update, on_tick)'; What = 'the Update hook is installed and never takes the request' }
        @{ File = $skip; Unit = 'skip'; Program = 'android'; Expect = 'clicks == 1'
           Old = "    context->rsi = 0;`n    return 1;"; New = "    context->rsi = 0;`n    return 0;"; What = 'the hook runs without its effect' }
        @{ File = $skip; Unit = 'skip'; Program = 'desktop'; Expect = 'sender =='
           Old = 'context->rdi = manual->line.view;'; New = 'context->rdi = manual->controller;'; What = 'the continue click goes to another object' }
        @{ File = $skip; Unit = 'skip'; Program = 'android'; Expect = 'clicks == 3'
           Old = 'game.menu_open || GAME_CALL(paused, NULL) ||'; New = 'game.menu_open ||'; What = 'a paused game still skips' }
        @{ File = $skip; Unit = 'skip'; Program = 'android'; Expect = 'clicks == 0'
           Old = 'if (blocked || changed) {'; New = 'if (changed) {'; What = 'a blocked press is taken' }
        @{ File = $skip; Unit = 'skip'; Program = 'android'; Expect = 'clicks == 1'
           Old = "    if (!input.released) return;`n    input.released = false;"; New = '    if (!input.released) return;'; What = 'a held button skips line after line' }
        @{ File = $skip; Unit = 'skip'; Program = 'android'; Expect = 'speed == 10'
           Old = "        PLAY(set_speed, &playback.root, requested);`n        applied"; New = '        applied'; What = 'Fast Forward changes no speed' }
        @{ File = $skip; Unit = 'skip'; Program = 'android'; Expect = 'speed == 0\.75'
           Old = 'PLAY(set_speed, &scene.playback.root, scene.original_speed);'; New = ''; What = 'the scene keeps the fast speed' }
        @{ File = $skip; Unit = 'skip'; Program = 'android'; Expect = 'runs\[Update\]'
           Old = 'note_run(hook);'; New = '(void)note_run;'; What = 'a hook run is not counted' }
        @{ File = $skip; Unit = 'plain'; Program = 'plain'; Expect = 'force_seconds'
           Old = '    if (in_hold(time)) return original;'; New = '    if (in_hold(time)) return scene_speed;'; What = 'SOS-SYM9S8: the launch window runs at 10x' }
        @{ File = $skip; Unit = 'plain'; Program = 'plain'; Expect = 'hold_cause != NULL'
           Old = '"EventModule_RunCoroutineModule"'; New = '"EventModule_None"'; What = 'a scripted walk is not real-time gameplay' }
        @{ File = $skip; Unit = 'plain'; Program = 'plain'; Expect = 'hold_cause != NULL'
           Old = 'if (instance_of(component, "ApplyForceToEntity")) cause = "ApplyForceToEntity";'; New = 'if (!component) cause = "";'; What = 'an object that applies force is not real-time gameplay' }
        @{ File = $skip; Unit = 'plain'; Program = 'plain'; Expect = 'hold_cause != NULL'
           Old = 'class_text_is(type, ClassNamespace, "EventModules.PhysicsEventModules") ||'; New = ''; What = 'a physics module is not real-time gameplay' }
        @{ File = $skip; Unit = 'plain'; Program = 'plain'; Expect = 'same_events\(&skipped, &plain'
           Old = 'limit = least(limit, pacing->clips[i].end);'; New = '(void)limit;'; What = 'a short event is stepped over and lost' }
        @{ File = $skip; Unit = 'plain'; Program = 'plain'; Expect = 'same_events\(&skipped, &plain'
           Old = 'if (pacing->clips[i].start > next + clip_epsilon) limit = least(limit, pacing->clips[i].start);'; New = '(void)next;'; What = 'two events of one step run out of order' }
        @{ File = $skip; Unit = 'plain'; Program = 'plain'; Expect = 'consumed == 2|skipped\.consumed|pending == 2'
           Old = '    --scene->pending;'; New = ''; What = 'a queued continue is never taken off the queue' }
        @{ File = $skip; Unit = 'plain'; Program = 'plain'; Expect = 'skipped\.consumed'
           Old = "consumed`");`n    return 1;"; New = "consumed`");`n    return 0;"; What = 'a skipped line is also advanced by the timeline' }
        @{ File = $skip; Unit = 'plain'; Program = 'plain'; Expect = 'deadline > monotonic_ms'
           Old = 'scene->applied_speed < scene_speed) scene->deadline'; New = 'scene->applied_speed > scene_speed) scene->deadline'; What = 'the queue expires during real-time gameplay' }
        @{ File = $skip; Unit = 'plain'; Program = 'plain'; Expect = 'hold_end == 20\.933'
           Old = '    pacing->hold_end = next;'; New = '    (void)next;'; What = 'the movement gets no time to finish' }
        @{ File = $skip; Unit = 'plain'; Program = 'plain'; Expect = 'speed == 1'
           Old = 'current != scene.applied_speed'; New = 'current != scene_speed'; What = 'the original speed is not restored from a slower step' }
        @{ File = $skip; Unit = 'plain'; Program = 'plain'; Expect = 'speed_writes == 0'
           Old = 'if (pacing->count == MaxGameplayClips) return "too many gameplay clips";'; New = 'if (pacing->count == MaxGameplayClips) break;'; What = 'an incomplete event list is accepted' }
    )
    if ($haveImages) {
        $mutations += @(
            @{ File = $skip; Unit = 'plain'; Program = 'plain'; Expect = 'off\.dialogue_hooks'
               Old = '    if (!enabled) return result;'; New = '    (void)enabled;'; What = 'Off installs the hooks' }
            @{ File = $skip; Unit = 'plain'; Program = 'plain'; Expect = 'FAIL line'
               Old = 'if (!strcmp(key, profiles[i].key)) profile = &profiles[i];'; New = 'if (!strcmp(key, profiles[i].key)) profile = &profiles[0];'; What = 'the 1.00 hooks used for 1.01' }
        )
    } else { Write-Host '  DATA UNAVAILABLE: no boot images under build\image; the two build mutations were not run' }
    if ($env:SOS_TEST_NO_MUTATIONS -eq '1') { $mutations = @() }
    $detected = 0
    foreach ($m in $mutations) {
        $folder = Join-Path $temp "mutation_$([array]::IndexOf($mutations, $m))"
        $workspace = Join-Path $folder 'tree'
        foreach ($file in $android, 'android/native/pad_android_map.h', $skip, $desktop, 'tests/skip_dialogue_tests.c', 'tests/skip_dialogue_timeline.h', 'tests/android_pad_tests.c', 'tools/pad_input_tests.c') {
            $null = Copy-ToWorkspace $workspace (Join-Path $root $file) $file
        }
        Edit-WorkspaceText (Join-Path $workspace $m.File) $m.Old $m.New
        if (-not (Build-Unit $m.Unit $folder $workspace)) { Write-Host "  [fail] mutation '$($m.What)' did not compile"; $result = 1; continue }
        $program = Build-Program $m.Program $folder $temp $m.Unit
        $arguments = if ($m.Program -eq 'plain' -and $haveImages) { '"' + ($images -join '" "') + '"' } else { '' }
        $run = Invoke-TimedProgram $program 60 $arguments
        if ($run.Code -ne 0 -and $run.Text -match $m.Expect -and (-not $m.ContainsKey('Keep') -or $run.Text -match $m.Keep)) {
            $detected++; Write-Host "  mutation detected: $($m.What)"
        } else { Write-Host "  [fail] mutation '$($m.What)' was not detected for its reason (exit $($run.Code))"; $result = 1 }
    }
    Write-Host "  Skip Dialogue mutations: $detected of $($mutations.Count) rejected for the expected reason"
    if ($PadOnly) { exit $result }

    $exe = Join-Path $temp 'skip_plain.exe'
    $null = Build-Program 'plain' $temp $temp
    $python = Get-Python
    if (-not $python) { throw 'Python 3 is required for the Skip Dialogue image checks' }
    & $python.Exe @($python.Args) '-B' '-I' (Join-Path $root 'scripts/skip_dialogue_check.py') $exe
    if ($LASTEXITCODE -ne 0) { $result = $LASTEXITCODE }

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
    Remove-SosTestDirectory $temp -AllowSubdirectories
}
exit $result
