# The port's changes to the game's code executed on this machine's processor: the detour engine (tests/hook_engine_tests.c),
# every hook the loader installs (tests/hook_execution_tests.cpp) and every instruction patch (tests/patch_execution_tests.cpp)
# on the real code of both boot images. tools/test_android_fex.ps1 runs the same tests on the real FEXCore. Each mutated production source must then fail for the named reason.
[CmdletBinding()]
param([switch]$NoMutations)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')
$root = $script:RepoRoot
$temp = New-SosTestDirectory 'native_hooks'
$result = 0
try {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $engine = 'src/sos_cheat_patch.c'
    $programs = @{
        engine = @('tests/hook_engine_tests.c', $engine)
        hooks = @('tests/hook_execution_tests.cpp', $engine, 'src/sos_skip_intro.c', 'src/sos_exit_game.c', 'src/sos_hermes_unlock.c',
            'src/sos_reveal_full_map.c', 'src/sos_reveal_map_points.c', 'src/sos_skip_dialogue.c', 'launcher/controller_prompts.c',
            'launcher/prompt_dialog.c', 'launcher/image_glyphs.c', 'src/runtime_cheats.cpp', 'src/sos_pit_online.cpp', 'src/sos_pit_stats.cpp')
        patches = @('tests/patch_execution_tests.cpp', 'src/sos_skip_intro.c', 'src/sos_hermes_unlock.c', 'src/sos_pit_unlock.c', 'src/sos_reveal_full_map.c',
            'launcher/controller_prompts.c', 'launcher/resolution.cpp', 'launcher/game_profile.cpp', 'third_party/trg-launcher/src/settings.cpp',
            'third_party/trg-launcher/src/platform.cpp')
    }
    $data = Join-Path $temp 'data'
    $null = New-Item -ItemType Directory -Path $data
    function Get-Object([string]$Source, [string]$Folder) { Join-Path $Folder (($Source -replace '[\\/.]', '_') + '.o') }
    function Build-Source([string]$Source, [string]$Folder, [string]$File = '') {
        $cpp = $Source.EndsWith('.cpp')
        $arguments = @('--target=x86_64-w64-mingw32', $(if ($Source.StartsWith('third_party/')) { '-std=gnu++17' } elseif ($cpp) { '-std=gnu++20' } else { '-std=gnu11' }), '-O1', '-Wall', '-Wextra', '-Werror',
            '-D_WIN32_WINNT=0x0A00', '-DNOMINMAX', (Get-StringDefine 'SOS_SOURCE_DIR' $root.Replace('\', '/')))
        if ($File) { $arguments += @('-iquote', (Split-Path (Join-Path $root $Source) -Parent)) } else { $File = Join-Path $root $Source }
        $arguments += 'src', 'launcher', 'gpu/shim', 'tests', 'third_party/trg-launcher/include' | ForEach-Object { '-I'; Join-Path $root $_ }
        if ($Source.StartsWith('third_party/')) { $arguments += '-w' }
        & (Join-Path $tc.Bin $(if ($cpp) { 'clang++.exe' } else { 'clang.exe' })) @arguments '-c' $File '-o' (Get-Object $Source $Folder)
        return $LASTEXITCODE -eq 0
    }
    function Build-Program([string]$Program, [string]$Folder, [string]$Changed = '') {
        $objects = @($programs[$Program] | ForEach-Object { Get-Object $_ $(if ($_ -eq $Changed) { $Folder } else { $temp }) })
        $exe = Join-Path $Folder "$Program.exe"
        & (Join-Path $tc.Bin 'clang++.exe') '--target=x86_64-w64-mingw32' @objects '-pthread' '-lshell32' '-lole32' '-lcomdlg32' '-o' $exe
        if ($LASTEXITCODE -ne 0) { throw "could not link the $Program test" }
        return $exe
    }
    foreach ($source in $programs.Values | ForEach-Object { $_ } | Select-Object -Unique) {
        if (-not (Build-Source $source $temp)) { throw "could not compile $source" }
    }
    foreach ($program in 'engine', 'hooks', 'patches') {
        $run = Invoke-TimedProgram (Build-Program $program $temp) 90 "`"$data`""
        $run.Text -split "`r?`n" | Where-Object { $_ } | ForEach-Object { Write-Host $_ }
        if ($run.Code -ne 0) { Write-Host "  [fail] the $program program (exit $($run.Code))"; $result = 1 }
    }
    $builds = @('CUSA57767-1.00', 'CUSA57767-1.01')
    $haveImages = -not @($builds | Where-Object { $run.Text -notmatch "EVIDENCE\|image\|$([regex]::Escape($_))\|(REAL|RESEARCH) IMAGE" }).Count

    $prompts = 'launcher/controller_prompts.c'
    $glyphs = 'launcher/image_glyphs.c'
    $mutations = @(
        @{ File = $engine; Program = 'engine'; Expect = 'plain stub'; Old = 'EMIT(&e, 0x48, 0x83, 0xe4, 0xe0);'; New = 'EMIT(&e, 0x0f, 0x1f, 0x40, 0x00);'
           What = 'the handler gets a misaligned stack' }
        @{ File = $engine; Program = 'engine'; Expect = 'return stub'; Old = '    EMIT(&e, 0x00);'; New = '    EMIT(&e, 0xff);'; What = 'the handler''s return value is ignored' }
        @{ File = $engine; Program = 'engine'; Expect = 'a removed hook no longer runs'; Old = 'const uint8_t *to = install ? detour->patched : detour->original;'
           New = 'const uint8_t *to = detour->patched;'; What = 'a removed hook keeps running' }
        @{ File = $engine; Program = 'engine'; Expect = 'a hook over foreign bytes writes nothing'; Old = 'if (!memcmp(expected + offset, from, detour->length)) {'; New = '(void)from; {'
           What = 'a hook is written over changed code' }
        @{ File = $engine; Program = 'hooks'; Expect = 'r14 differs'; Old = 'EMIT(&e, 0x41, 0x5f, 0x41, 0x5e, 0x41, 0x5d'; New = 'EMIT(&e, 0x41, 0x5e, 0x41, 0x5f, 0x41, 0x5d'
           What = 'two registers come back swapped' }
        @{ File = $engine; Program = 'hooks'; Expect = 'ymm differs'; Old = '    vectors(&e, 1);'; New = ''; What = 'the vector registers are not restored' }
        @{ File = $engine; Program = 'hooks'; Expect = 'the flags differ'; Old = 'EMIT(&e, 0x9d);                                     /* popfq */'
           New = 'EMIT(&e, 0x48, 0x8d, 0x64, 0x24, 0x08);'; What = 'the flags are not restored' }
        @{ File = $engine; Program = 'hooks'; Expect = 'the stack or the red zone differs'; Old = 'EMIT(&e, 0x48, 0x8d, 0x64, 0x24, 0x80);'
           New = 'EMIT(&e, 0x48, 0x8d, 0x64, 0x24, 0x80, 0x48, 0x89, 0x44, 0x24, 0x78);'; What = 'the stub writes into the red zone' }
        @{ File = $engine; Program = 'hooks'; Expect = 'its handler ran 0 times'; Old = 'EMIT(&e, 0xff, 0x15);       /* call [rip + slot] */'
           New = 'EMIT(&e, 0xeb, 0x06, 0xff, 0x15);'; What = 'a hook is installed and its handler never runs' }
        @{ File = $engine; Program = 'hooks'; Expect = 'turning the cheats Off restores'; Old = 'const uint8_t *to = install ? detour->patched : detour->original;'
           New = 'const uint8_t *to = detour->patched;'; What = 'a cheat turned Off leaves its hook in the game' }
        @{ File = $engine; Program = 'hooks'; Expect = '1\.01: .* installs:'; Old = 'if (!strcmp(kBuilds[i]->build, build_key)) return kBuilds[i];'
           New = 'if (!strcmp(kBuilds[i]->build, build_key)) return kBuilds[0];'; What = 'the 1.00 cheat sites used for 1.01' }
        @{ File = 'src/sos_pit_online.cpp'; Program = 'hooks'; Expect = '1\.01: .* installs:'; Old = 'std::strcmp(build_key, candidate->build) == 0) build = candidate;'
           New = 'std::strcmp(build_key, candidate->build) == 0) build = kPitOnlineBuilds[0];'; What = 'the 1.00 online Pit hooks used for 1.01' }
        @{ File = 'src/sos_pit_stats.cpp'; Program = 'hooks'; Expect = '1\.01: .* installs:'; Old = 'std::strcmp(build_key, candidate->build) == 0) build = candidate;'
           New = 'std::strcmp(build_key, candidate->build) == 0) build = kPitStatsBuilds[0];'; What = 'the 1.00 Pit statistics hooks used for 1.01' }
        @{ File = $prompts; Program = 'hooks'; Expect = 'Controller Prompts hook .*(rdx|rcx) differs'
           Old = '0x41, 0x59, 0x41, 0x58, 0x59, 0x5a, 0x5e, 0x5f};'; New = '0x41, 0x59, 0x41, 0x58, 0x5a, 0x59, 0x5e, 0x5f};'; What = 'the prompt hook swaps two arguments' }
        @{ File = $glyphs; Program = 'hooks'; Expect = 'Image Glyphs hook .*misaligned stack'
           Old = '0x57, 0x56, 0x52, 0x51, 0x41, 0x50, 0x41, 0x51, 0x48, 0x83, 0xec, 0x08, 0x48, 0xb8};'
           New = '0x57, 0x56, 0x52, 0x51, 0x41, 0x50, 0x41, 0x51, 0x48, 0x83, 0xec, 0x10, 0x48, 0xb8};'; Also = @{
               Old = '0xff, 0xd0, 0x48, 0x83, 0xc4, 0x08, 0x41, 0x59'; New = '0xff, 0xd0, 0x48, 0x83, 0xc4, 0x10, 0x41, 0x59' }
           What = 'the glyph stub calls its handler with a misaligned stack' }
        @{ File = 'src/sos_pit_unlock.c'; Program = 'patches'; Expect = 'The Pit: .*raises the events'; Old = 'memset(image + site->gate, 0x90, kJumpLength);'
           New = 'image[site->gate] = 0x75;'
           What = 'The Pit patch turns the branch round instead of removing it' }
        @{ File = 'src/sos_skip_intro.c'; Program = 'patches'; Expect = 'Title screen: the skip happens once'; Old = '!atomic_exchange(&armed, 0)'; New = '!atomic_load(&armed)'
           What = 'the title intro is claimed on every tick' }
        @{ File = 'src/sos_skip_intro.c'; Program = 'patches'; Expect = 'Skip Intro: the ending with the save system at stage 4'
           Old = '0x41, 0x80, 0xbd, 0xa2, 0x00, 0x00, 0x00, 0x00, 0x75, 0x05,'; New = '0x41, 0x80, 0xbd, 0xa2, 0x00, 0x00, 0x00, 0x00, 0x74, 0x05,'
           What = 'the startup wait leaves by the wrong exit' }
        @{ File = 'src/sos_reveal_full_map.c'; Program = 'patches'; Expect = 'Reveal Full Map: an altar'; Old = '{0xb8, 0x01,'; New = '{0xb8, 0x00,'; What = 'the altars stay unlisted' }
        @{ File = 'launcher/resolution.cpp'; Program = 'patches'; Expect = 'True Ultrawide: the game.s own resolution request'; Old = 'std::memcpy(at + 6, &height, 4);'
           New = 'std::memcpy(at + 6, &width, 4); (void)height;'; What = 'a resolution request gets the width as its height' }
        @{ File = $prompts; Program = 'patches'; Expect = 'Controller prompts: a DualSense gets'; Old = '*controller_used = state->game_value;'; New = '(void)*controller_used;'
           What = 'the Xbox icons stay after the controller is changed' }
    )
    if (-not $haveImages) {
        Write-Host '  DATA UNAVAILABLE: no boot image of both builds; the mutations that need the real code were not run'
        $mutations = @($mutations | Where-Object { $_.Program -eq 'engine' })
    }
    if ($NoMutations -or $env:SOS_TEST_NO_MUTATIONS -eq '1') { $mutations = @() }
    $detected = 0
    $index = 0
    foreach ($m in $mutations) {
        $index++
        $folder = Join-Path $temp "mutation$index"
        $copy = Copy-ToWorkspace $folder (Join-Path $root $m.File) $m.File
        Edit-WorkspaceText $copy $m.Old $m.New
        if ($m.ContainsKey('Also')) { Edit-WorkspaceText $copy $m.Also.Old $m.Also.New }
        if (-not (Build-Source $m.File $folder $copy)) { Write-Host "  [fail] mutation '$($m.What)' did not compile"; $result = 1; continue }
        $run = Invoke-TimedProgram (Build-Program $m.Program $folder $m.File) 90 "`"$data`""
        $seen = @($run.Text -split "`r?`n" | Where-Object { $_ -match '\[fail\]|FAIL' -and $_ -match $m.Expect }).Count
        if ($run.Code -ne 0 -and $seen) { $detected++; Write-Host "  mutation detected: $($m.What)" }
        else {
            Write-Host "  [fail] mutation '$($m.What)' was not detected for its reason (exit $($run.Code))"
            $run.Text -split "`r?`n" | Where-Object { $_ -match 'fail' } | Select-Object -First 4 | ForEach-Object { Write-Host "    $_" }
            $result = 1
        }
    }
    if ($mutations.Count) { Write-Host "Native hook mutations: $detected of $($mutations.Count) rejected for the expected reason" }
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}
exit $result
