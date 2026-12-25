# The native hooks and the guest CPU on the real FEXCore: the portable guest-code tests (hook engine, every hook and every
# instruction patch on both boot images, cheats, Skip Dialogue, Reveal Full Map points, the CPU self-test, the stop of
# translated loops by a signal) built for ARM64 with the NDK and the FEXCore of build-android.ps1 -Fex, then run on a connected Android device as plain command-line programs through adb shell. Nothing is
# installed, no Activity, launcher or game is started; everything lives in one new folder under /data/local/tmp that is
# removed at the end. Mutated copies of production sources must then fail on the same device.
#   FEX|test|PASS, FAIL, CRASH, TIMEOUT or BLOCKED|detail
[CmdletBinding()]
param([string[]]$Only = @(), [string]$Serial = $env:ANDROID_SERIAL, [switch]$BuildOnly, [switch]$NoMutations)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')
. (Join-Path $PSScriptRoot '_android_adb.ps1')
. (Join-Path $PSScriptRoot '_android_logs.ps1')
$root = $script:RepoRoot
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$AdbTimeoutSeconds = 150
$testSeconds = 120

$builds = @('CUSA57767-1.00', 'CUSA57767-1.01')
$engine = 'src/sos_cheat_patch.c'
$tests = @(
    @{ Name = 'selftest'; Sources = @('tests/fex_support.cpp', 'src/guest_selftest.c', $engine); Define = '-DSOS_FEX_SELFTEST' }
    @{ Name = 'interrupt'; Sources = @('tests/fex_interrupt_tests.cpp', 'src/runtime_signal.c') }
    @{ Name = 'hooks'; Sources = @('tests/hook_engine_tests.c', $engine) }
    @{ Name = 'map-points'; Sources = @('tests/reveal_map_points_model_tests.c', $engine) }
    @{ Name = 'skip-dialogue'; Sources = @('tests/skip_dialogue_tests.c', $engine, 'src/sos_skip_intro.c', 'src/sos_reveal_full_map.c'); Images = 'paths' }
    @{ Name = 'cheats'; Sources = @('tests/cheats_tests.cpp', 'src/runtime_cheats.cpp', $engine); Images = 'root'; Sandbox = $true }
    @{ Name = 'hook-execution'; Images = 'root'; Sources = @('tests/hook_execution_tests.cpp', 'src/runtime_cheats.cpp', 'src/sos_pit_online.cpp', 'src/sos_pit_stats.cpp',
            $engine, 'src/sos_skip_intro.c', 'src/sos_hermes_unlock.c', 'src/sos_exit_game.c', 'src/sos_reveal_full_map.c', 'src/sos_reveal_map_points.c',
            'src/sos_skip_dialogue.c', 'launcher/controller_prompts.c', 'launcher/prompt_dialog.c', 'launcher/image_glyphs.c') }
    @{ Name = 'patch-execution'; Images = 'root'; Sandbox = $true; Sources = @('tests/patch_execution_tests.cpp', 'src/sos_skip_intro.c', 'src/sos_hermes_unlock.c',
            'src/sos_pit_unlock.c', 'src/sos_reveal_full_map.c', 'launcher/controller_prompts.c', 'launcher/resolution.cpp', 'launcher/game_profile.cpp',
            'third_party/trg-launcher/src/settings.cpp', 'third_party/trg-launcher/src/platform.cpp') }
)
$mutations = @(
    @{ Test = 'interrupt'; File = 'src\guest_cpu_fex.cpp'; Old = 'FEXCore::Config::Set(FEXCore::Config::CONFIG_GDBSERVER, "1");'; New = ''
        What = 'translated code has no checks (v0.3.0)'; Expect = 'conditional back-edge: translated code without a host call is stopped'; Show = 'ns per turn' }
    @{ Test = 'interrupt'; File = 'src\guest_cpu_fex.cpp'; Old = 'state.gregs[i] = machine.regs[registers.SRAGPRMapping[i]];'; New = '(void)machine.regs[registers.SRAGPRMapping[i]];'
        What = 'the handler sees the registers of an earlier host call'; Expect = "the handler sees the guest's registers" }
    # bionic keeps the signals below SIGRTMIN for itself and never blocks them, so the stop is lost in the fault handler.
    @{ Test = 'interrupt'; File = 'src\runtime_signal.c'; Old = 'static int preempt_signal_num(void) { return SIGRTMIN + 1; }'; New = 'static int preempt_signal_num(void) { return SIGRTMIN - 2; }'
        What = 'the interrupt uses a signal bionic does not block'; Expect = 'a signal that is still pending does not hold the thread' }
    @{ Test = 'hooks'; File = 'src\sos_cheat_patch.c'; Old = 'if (result == SOS_CHEAT_WRITE_DONE) sos_guest_code_changed(block, SOS_CHEAT_ATOMIC_BLOCK);'; New = ''
        What = 'a written hook does not invalidate the translated code'; Expect = 'plain stub' }
    @{ Test = 'hooks'; File = 'src\guest_cpu_fex.cpp'; Old = 'for (auto* thread : g_threads) g_context'; New = 'for (auto* thread : g_threads) if (thread == t_host.fex) g_context'
        What = 'only the calling thread drops its translations'; Expect = 'a thread ran the old code after a toggle' }
    @{ Test = 'hooks'; File = 'src\sos_cheat_patch.c'; Old = 'EMIT(&e, 0x48, 0x8d, 0x64, 0x24, 0x80);'; New = 'EMIT(&e, 0x48, 0x89, 0x44, 0x24, 0xf8, 0x48, 0x8d, 0x64, 0x24, 0x80);'
        What = 'a stub writes into the red zone'; Expect = 'plain stub' }
    @{ Test = 'map-points'; File = 'src\sos_reveal_map_points.c'; Old = 'CALL(Place, kind == kTemple ? kPlaceTemple : kPlaceSave, manager, position, NULL);'
        New = '((void)call_Place, GAME(Place, kind == kTemple ? kPlaceTemple : kPlaceSave)(manager, position, NULL));'; With = @('tests\reveal_map_points_model_tests.c')
        What = 'the marker factory is called without the guest CPU'; Expect = 'CRASH: signal' }
    @{ Test = 'map-points'; File = 'src\sos_reveal_map_points.c'; Old = "memcpy(&xmm[0], &p.x, 8);`n    memcpy(&xmm[1], &p.z, 4);`n    return (void *)"
        New = "memcpy(&xmm[1], &p.z, 4);`n    return (void *)"; With = @('tests\reveal_map_points_model_tests.c')
        What = 'the marker position is lost on the way to the guest'; Expect = "the game's category selects its own prefab" }
    @{ Test = 'hook-execution'; File = 'launcher\prompt_dialog.c'
        Old = 'const uint64_t handler = sos_guest_handler((const void *)(index == 0 ? sos_prompt_menu_handler_save : sos_prompt_menu_handler_pit), "prompt menu hook");'
        New = 'const uint64_t handler = (uint64_t)(uintptr_t)(index == 0 ? sos_prompt_menu_handler_save : sos_prompt_menu_handler_pit);'
        What = 'a menu glyph stub calls its handler without a veneer'; Expect = 'its stub calls host code without a veneer' }
    @{ Test = 'patch-execution'; File = 'src\sos_pit_unlock.c'; Old = 'memset(image + site->gate, 0x90, kJumpLength);'; New = 'image[site->gate] = 0x75;'
        What = 'The Pit patch inverts the branch instead of removing it'; Expect = 'the title menu raises the events' }
    @{ Test = 'patch-execution'; File = 'src\guest_cpu_fex.cpp'; Old = 'for (auto* thread : g_threads) g_context'; New = 'if (size < 4096) for (auto* thread : g_threads) g_context'
        What = 'a page patched again keeps its old translation'; Expect = '[fail]' }
)

foreach ($test in $tests) { foreach ($key in 'Define', 'Images', 'Sandbox') { if (-not $test.ContainsKey($key)) { $test[$key] = '' } } }
foreach ($m in $mutations) { if (-not $m.ContainsKey('With')) { $m.With = @() }; if (-not $m.ContainsKey('Show')) { $m.Show = '' } }
foreach ($name in $Only) { if (-not @($tests | Where-Object { $_.Name -eq $name }).Count) { throw "unknown test '$name': $(($tests | ForEach-Object { $_.Name }) -join ', ')" } }
$selected = @($tests | Where-Object { -not $Only.Count -or $Only -contains $_.Name })

function Write-Blocked([string]$Reason) {
    foreach ($test in $selected) { Write-Host "FEX|$($test.Name)|BLOCKED|$Reason" }
    Write-GroupSkipped "real FEXCore tests not run: $Reason"
}

# ---- the toolchain and FEXCore of the Android build, read only ------------------------------------------------------------

$sdk = Get-AndroidSdk
$ndkVersion = [regex]::Match([IO.File]::ReadAllText((Join-Path $root 'android\gradle.properties')), '(?m)^sos\.ndkVersion=(\S+)').Groups[1].Value
$llvm = if ($sdk) { Join-Path $sdk "ndk\$ndkVersion\toolchains\llvm\prebuilt\windows-x86_64" }
$fexRoot = Join-Path $root 'build\android\fex'
$fexBuild = @(Get-ChildItem -LiteralPath $fexRoot -Directory -Filter 'build-arm64-*' -ErrorAction SilentlyContinue |
    Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'FEXCore\Source\libFEXCore.a') } | Sort-Object LastWriteTime -Descending | Select-Object -First 1)
if (-not $llvm -or -not (Test-Path -LiteralPath (Join-Path $llvm 'bin\clang.exe'))) { Write-Blocked "no Android NDK $ndkVersion"; exit 0 }
if (-not $fexBuild.Count) { Write-Blocked 'no FEXCore build (.\tools\build-android.ps1 -Fex)'; exit 0 }
$fexBuild = $fexBuild[0].FullName.Replace('\', '/')
$fexSource = (Join-Path $fexRoot 'src').Replace('\', '/')
$target = @('--target=aarch64-none-linux-android30', "--sysroot=$(Join-Path $llvm 'sysroot')")
$warnings = @('-O2', '-g', '-Wall', '-Wextra', '-Werror')
$includes = @('src', 'tests', 'gpu\shim', 'launcher', 'third_party\trg-launcher\include')
$fexIncludes = @($fexBuild, $fexSource, "$fexSource/Source", "$fexBuild/Source", "$fexBuild/generated", "$fexSource/Source/Tools/CommonTools",
    "$fexBuild/FEXCore/Source", "$fexSource/FEXCore/include", "$fexBuild/include", "$fexSource/External/unordered_dense/include",
    "$fexSource/External/fmt/include", "$fexSource/External/xxhash", "$fexSource/External/range-v3/include", "$fexSource/External/tiny-json",
    "$fexSource/FEXHeaderUtils", "$fexSource/CodeEmitter") | ForEach-Object { '-isystem'; $_ }
$fexFlags = @($fexIncludes) + @('-DARCHITECTURE_arm64=1', '-DFEXCORE_HAS_PRESERVE_ALL_ATTR=1', '-DFEXCORE_PRESERVE_ALL_ATTR=__attribute__((preserve_all))',
    '-DFEX_HAS_PRESERVE_ALL_ATTR=1', '-DFEX_PRESERVE_ALL_ATTR=__attribute__((preserve_all))', '-DFEX_DISABLE_TELEMETRY=1')
$fexLibraries = @('FEXCore/Source/libFEXCore.a', 'Source/Common/libCommon.a', 'Source/Tools/CommonTools/libCommonTools.a', 'FEXCore/Source/libJemallocLibs.a',
    'Source/Common/cpp-optparse/libcpp-optparse.a', 'External/tiny-json/libtiny-json.a', 'FEXCore/Source/libFEXCore_Base.a', 'External/fmt/libfmt.a',
    'External/xxhash/cmake_unofficial/libxxhash.a', 'External/cephes/libcephes_128bit.a', 'External/SoftFloat-3e/libsoftfloat_3e.a',
    'External/rpmalloc/librpmalloc.a') | ForEach-Object { "$fexBuild/$_" }

function Get-Compile([string]$Source, [string]$Object, [string]$Define = '', [string]$Base = '') {
    $cpp = $Source.EndsWith('.cpp')
    $arguments = @($target) + $warnings
    if ($Source -match 'guest_cpu_fex\.cpp$') { $arguments += @('-std=gnu++23') + $fexFlags }
    elseif ($cpp) { $arguments += $(if ($Source -match '[\\/]third_party[\\/]') { '-std=gnu++17' } else { '-std=gnu++20' }) } else { $arguments += '-std=gnu11' }
    if ($Base) { $arguments += @('-iquote', $Base) }
    $arguments += ($includes | ForEach-Object { '-I'; Join-Path $root $_ })
    if ($Define) { $arguments += $Define }
    if ($Source -match '[\\/]third_party[\\/]') { $arguments += '-w' }
    $arguments += @((Get-StringDefine 'SOS_SOURCE_DIR' '/data/local/tmp/no-source'), '-c', $Source, '-o', $Object)
    return @{ Exe = (Join-Path $llvm $(if ($cpp) { 'bin\clang++.exe' } else { 'bin\clang.exe' })); Arguments = $arguments; What = [IO.Path]::GetFileName($Source) }
}

function Get-Link([string[]]$Objects, [string]$Exe) {
    $arguments = @($target) + @('-s') + $Objects + @('-static-libstdc++', '-Wl,--start-group') + $fexLibraries + @('-Wl,--end-group', '-latomic', '-llog', '-Wl,-z,max-page-size=16384', '-o', $Exe)
    return @{ Exe = (Join-Path $llvm 'bin\clang++.exe'); Arguments = $arguments; What = [IO.Path]::GetFileName($Exe) }
}

function Get-ObjectName([string]$Source, [string]$Define) { ($Source -replace '[\\/.]', '_') + $(if ($Define) { '_' + ($Define -replace '\W', '') }) + '.o' }

# ---- the device ------------------------------------------------------------------------------------------------------------

function Invoke-Shell([string]$Command) {
    $run = Invoke-Adb @('shell', $Command)
    return [pscustomobject]@{ Code = $run.Code; Text = [Text.Encoding]::UTF8.GetString($run.Bytes).Trim(); Error = $run.Error }
}

function Find-Device {
    $script:Adb = Get-Adb
    if (-not $script:Adb) { return 'no adb (Android platform-tools)' }
    $script:DeviceSerial = ''
    $devices = @()
    for ($attempt = 0; $attempt -lt 2 -and -not $devices.Count; $attempt++) {
        if ($attempt) { Start-Sleep -Seconds 2 }
        $listing = Invoke-Adb @('devices', '-l')
        if ($listing.Code -ne 0) { return "adb devices failed: $($listing.Error)" }
        $devices = @(ConvertFrom-AdbDevices ([Text.Encoding]::UTF8.GetString($listing.Bytes)))
    }
    $choice = Select-AdbDevice $devices $Serial $false
    if (-not $choice.Device) { return $choice.Error }
    $script:DeviceSerial = $choice.Device.Serial
    $abi = (Invoke-Shell 'getprop ro.product.cpu.abi').Text
    $sdkLevel = (Invoke-Shell 'getprop ro.build.version.sdk').Text
    if ($abi -ne 'arm64-v8a' -or [int]"0$sdkLevel" -lt 30) { return "the device is $abi API $sdkLevel, not arm64-v8a API 30 or later" }
    Write-Host "Device: $((Invoke-Shell 'getprop ro.product.model').Text), API $sdkLevel, $((Invoke-Shell 'getprop ro.soc.model').Text)"
    return ''
}

$remote = ''
function Assert-Remote { if ($remote -notmatch '^/data/local/tmp/sos_fex_tests_[0-9a-f]{32}$') { throw "unsafe device folder: '$remote'" } }

function Send-File([string]$Path, [string]$Name) {
    Assert-Remote
    $run = Invoke-Adb @('push', $Path, "$remote/$Name")
    if ($run.Code -ne 0) { throw "could not copy $Name to the device: $($run.Error)" }
}

# Runs one program of the device folder; the device's own `timeout` ends it even when adb is gone.
function Invoke-DeviceTest($Test, [string]$Program, [bool]$Images) {
    Assert-Remote
    $arguments = ''
    if ($Test.Sandbox) { $arguments = "$remote/sos_cheats_data" }
    elseif ($Images -and $Test.Images -eq 'paths') { $arguments = ($builds | ForEach-Object { "$remote/build/image/$_/boot.bin" }) -join ' ' }
    $run = Invoke-Shell "cd $remote && chmod 700 $Program && SOS_EVIDENCE_ROOT=$remote timeout $testSeconds ./$Program $arguments 2>&1"
    $text = $run.Text
    $state = if ($run.Code -eq 0) { 'PASS' } elseif ($run.Code -in -1, 124, 142) { 'TIMEOUT' } elseif ($run.Code -ge 128) { 'CRASH' } else { 'FAIL' }
    if ($state -eq 'PASS' -and $text -notmatch '\d') { $state = 'FAIL'; $text = 'the program printed nothing' }
    return [pscustomobject]@{ State = $state; Code = $run.Code; Text = $text; Error = $run.Error }
}

# ----------------------------------------------------------------------------------------------------------------------------

$result = 0
$temp = New-SosTestDirectory 'android_fex'
try {
    $fexObjects = @('src/guest_cpu_fex.cpp', 'tests/fex_support.cpp')
    $compiles = [ordered]@{}
    foreach ($test in $selected) {
        foreach ($source in @($test.Sources) + $fexObjects) {
            $define = if ($source -eq 'tests/fex_support.cpp' -and $test.Define) { $test.Define } else { '' }
            $object = Get-ObjectName $source $define
            if (-not $compiles.Contains($object)) { $compiles[$object] = Get-Compile (Join-Path $root $source) (Join-Path $temp $object) $define }
        }
    }
    function Get-TestObjects($Test) {
        @(@($Test.Sources) + $fexObjects | Select-Object -Unique | ForEach-Object {
                Join-Path $temp (Get-ObjectName $_ $(if ($_ -eq 'tests/fex_support.cpp' -and $Test.Define) { $Test.Define } else { '' })) })
    }
    $problems = @(Invoke-CompilerJobs @($compiles.Values))
    if (-not $problems.Count) { $problems = @(Invoke-CompilerJobs @($selected | ForEach-Object { Get-Link (Get-TestObjects $_) (Join-Path $temp "fex_$($_.Name)") })) }
    if ($problems.Count) {
        $problems | ForEach-Object { Write-Host "  [fail] $_" }
        throw 'the ARM64 tests do not build'
    }
    Write-Host "Built $($selected.Count) ARM64 test programs with FEXCore ($($compiles.Count) objects, 0 warnings)"
    $noDevice = if ($BuildOnly) { 'built only' } else { Find-Device }
    if ($noDevice) {
        Write-Blocked $noDevice
    } else {
        $remote = '/data/local/tmp/sos_fex_tests_' + [guid]::NewGuid().ToString('N')
        Assert-Remote
        if ((Invoke-Shell "mkdir $remote && mkdir $remote/sos_cheats_data").Code -ne 0) { throw 'could not create the device folder' }
        # The boot images give the tests the real instructions; a build without one is NO DATA in their output.
        $images = @()
        if (@($selected | Where-Object { $_.Images }).Count) {
            foreach ($build in $builds) {
                $folder = Join-Path $root "build\image\$build"
                if (-not (Test-Path -LiteralPath (Join-Path $folder 'boot.bin')) -or -not (Test-Path -LiteralPath (Join-Path $folder 'image.json'))) { continue }
                [void](Invoke-Shell "mkdir -p $remote/build/image/$build")
                foreach ($file in 'boot.bin', 'image.json') { Send-File (Join-Path $folder $file) "build/image/$build/$file" }
                $images += $build
            }
        }
        $passed = @()
        foreach ($test in $selected) {
            Send-File (Join-Path $temp "fex_$($test.Name)") "fex_$($test.Name)"
            $run = Invoke-DeviceTest $test "fex_$($test.Name)" ($images.Count -eq $builds.Count)
            Write-Host "==> $($test.Name)"
            $run.Text -split "`r?`n" | ForEach-Object { Write-Host "  $_" }
            $last = @($run.Text -split "`r?`n" | Where-Object { $_ -match 'checks?,|passed' } | Select-Object -Last 1)
            $detail = if ($run.State -eq 'PASS') { "$last" } else { "exit $($run.Code) $($run.Error)" }
            Write-Host "FEX|$($test.Name)|$($run.State)|$($detail.Trim())"
            if ($run.State -ne 'PASS') { Write-Host "  [fail] $($test.Name) on the real FEXCore: $($run.State)"; $result = 1 } else { $passed += $test.Name }
        }
        $index = 0
        $detected = 0
        $chosen = @($mutations | Where-Object { -not $NoMutations -and (-not $Only.Count -or $Only -contains $_.Test) })
        $mutants = @()
        foreach ($m in @($chosen | Where-Object { $passed -notcontains $_.Test })) {
            Write-Host "  [fail] FEX mutation '$($m.What)' not judged: $($m.Test) does not pass unchanged"
            $result = 1
        }
        foreach ($m in @($chosen | Where-Object { $passed -contains $_.Test })) {
            $index++
            $folder = Join-Path $temp "mutation$index"
            $copy = Copy-ToWorkspace $folder (Join-Path $root $m.File) $m.File
            Edit-WorkspaceText $copy $m.Old $m.New
            $source = $m.File.Replace('\', '/')
            $replaced = @{ $source = $copy }
            foreach ($with in @($m.With)) { $replaced[$with.Replace('\', '/')] = Copy-ToWorkspace $folder (Join-Path $root $with) $with }
            $test = @($tests | Where-Object { $_.Name -eq $m.Test })[0]
            $commands = @()
            $objects = @()
            foreach ($used in @($test.Sources) + $fexObjects) {
                if ($replaced.ContainsKey($used)) {
                    $object = Join-Path $folder (Get-ObjectName $used '')
                    $commands += Get-Compile $replaced[$used] $object '' (Split-Path (Join-Path $root $used) -Parent)
                    $objects += $object
                } else {
                    $objects += Join-Path $temp (Get-ObjectName $used '')
                }
            }
            $mutants += @{ Mutation = $m; Test = $test; Commands = $commands; Link = (Get-Link $objects (Join-Path $folder 'mutant')); Exe = (Join-Path $folder 'mutant') }
        }
        if ($mutants.Count) {
            $problems = @(Invoke-CompilerJobs @($mutants | ForEach-Object { $_.Commands }))
            if (-not $problems.Count) { $problems = @(Invoke-CompilerJobs @($mutants | ForEach-Object { $_.Link })) }
            if ($problems.Count) { $problems | ForEach-Object { Write-Host "  [fail] mutation does not compile: $_" }; $result = 1 }
            else {
                foreach ($mutant in $mutants) {
                    $m = $mutant.Mutation
                    Send-File $mutant.Exe 'mutant'
                    $run = Invoke-DeviceTest $mutant.Test 'mutant' ($images.Count -eq $builds.Count)
                    $expected = @($run.Text -split "`r?`n" | Where-Object { $_ -match '\[fail\]|FAIL|^CRASH' -and $_.Contains($m.Expect) }).Count
                    if ($run.State -eq 'PASS') { Write-Host "  [fail] FEX mutation '$($m.What)' was not detected"; $result = 1 }
                    elseif ($run.State -eq 'TIMEOUT') { Write-Host "  [fail] FEX mutation '$($m.What)' timed out: not a detection"; $result = 1 }
                    elseif (-not $expected) {
                        Write-Host "  [fail] FEX mutation '$($m.What)' failed for another reason ($($run.State))"
                        $run.Text -split "`r?`n" | Select-Object -Last 12 | ForEach-Object { Write-Host "    $_" }
                        $result = 1
                    } else {
                        Write-Host "  FEX mutation detected: $($m.What)"
                        if ($m.Show) { $run.Text -split "`r?`n" | Where-Object { $_.Contains($m.Show) } | ForEach-Object { Write-Host "    mutant: $($_.Trim())" } }
                        $detected++
                    }
                }
            }
        }
        if ($chosen.Count) { Write-Host "FEX mutations: $detected of $($chosen.Count) rejected for the expected reason" }
        Write-Host "Real FEXCore: $($selected.Count) programs on $($images -join ' and ') boot images"
    }
} finally {
    if ($remote) {
        Assert-Remote
        $null = Invoke-Shell "rm -rf $remote"
        if ((Invoke-Shell "ls -d $remote").Code -eq 0) { Write-Host "CLEANUP|FAILED|$remote|the device folder could not be removed"; $result = 1 }
    }
    Remove-SosTestDirectory $temp -AllowSubdirectories
}
exit $result
