# The startup overlay's life and drawing: shown while the game loads with Skip Intro on or off, never over an intro video, gone
# with the first title frame. The production overlay is rasterized on the CPU, so nothing opens a window or touches a GPU.
# -Android builds the same tests for ARM64, runs them on a connected device through adb shell (no Activity, install or launch)
# and compares its pictures with this computer's. Mutated copies must fail.
# -Present instead draws it with the production overlay, swapchain, video watch and Android surface handling on a Vulkan device
# (offscreen or a headless surface here, the activity's ANativeWindow on Android) and reads the pixels back. On Android it
# runs on the system driver and, where Automatic loads it, on the APK's bundled Turnip through the launcher's loader.
[CmdletBinding()]
param([switch]$Android, [switch]$Present, [string]$Serial = $env:ANDROID_SERIAL)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')
. (Join-Path $PSScriptRoot '_android_adb.ps1')
. (Join-Path $PSScriptRoot '_android_logs.ps1')
. (Join-Path $PSScriptRoot '_android_package.ps1')
$root = $script:RepoRoot
$AdbTimeoutSeconds = 150
$temp = New-SosTestDirectory 'startup_overlay'

$overlay = 'gpu/shim/dcp_overlay_generic.cpp'
$stateTest = 'tests/startup_overlay_tests.c'
$renderTest = 'tests/startup_overlay_render_tests.cpp'
$presentTest = 'tests/startup_overlay_present_tests.cpp'
$swapchain = 'gpu/shadps4/video_core/renderer_vulkan/vk_swapchain.cpp'
$watch = 'gpu/shim/dcp_startup_watch.cpp'
$androidWindow = 'android/native/gpu_window_android.cpp'
$imgui = 'imgui', 'imgui_draw', 'imgui_tables', 'imgui_widgets' | ForEach-Object { "gpu/third_party/imgui/$_.cpp" }
$common = @('src/sos_cheat_patch.c', 'src/runtime_cheats.cpp', 'src/online/protocol.cpp', 'src/online/json.cpp',
    'launcher/localization/ui_text.cpp') + $imgui

function New-Workspace([string]$Dir) {
    foreach ($name in 'startup_overlay.c', 'startup_overlay.h', 'startup_phase.h') {
        Copy-ToWorkspace $Dir (Join-Path $root "src/$name") "src/$name" | Out-Null
    }
    foreach ($name in $renderTest, $presentTest, 'tests/online_overlay_tests.cpp') { Copy-ToWorkspace $Dir (Join-Path $root $name) $name | Out-Null }
    New-Item -ItemType Directory -Force -Path (Join-Path $Dir 'gpu'), (Join-Path $Dir 'launcher') | Out-Null
    Copy-Item -LiteralPath (Join-Path $root 'gpu/shim') -Destination (Join-Path $Dir 'gpu') -Recurse
    Copy-Item -LiteralPath (Join-Path $root 'launcher/localization') -Destination (Join-Path $Dir 'launcher') -Recurse
}

# The sources of $Base the render test and its overlay come from, ahead of the repository's.
function Get-RenderArguments($Target, [string]$Base, [string]$Object) {
    $includes = @(@("$Base/gpu/shim", "$Base/launcher", "$Base/src") + @($Target.Includes) | ForEach-Object { '-I'; $_ })
    return @($Target.Flags) + @('-std=gnu++23') + $includes + @($Target.CppFlags) + @('-c', (Join-Path $Base $renderTest), '-o', $Object)
}

# Compiles the parts no mutation touches, once.
function Build-Common($Target, [string]$Dir) {
    New-Item -ItemType Directory -Force -Path $Dir | Out-Null
    $includes = @(@("$root/gpu/shim", "$root/launcher", "$root/src") + @($Target.Includes) | ForEach-Object { '-I'; $_ })
    $objects = @()
    $commands = foreach ($source in $common + @($Target.Sources)) {
        $object = Join-Path $Dir (($source -replace '[\\/.]', '_') + '.o')
        $objects += $object
        $cpp = $source.EndsWith('.cpp')
        $arguments = @($Target.Flags) + $(if ($cpp) { @('-std=gnu++23') + @($Target.CppFlags) } else { @('-std=gnu11') }) + $includes +
            @('-w', '-c', (Join-Path $root $source), '-o', $object)
        @{ Exe = $(if ($cpp) { $Target.Clangxx } else { $Target.Clang }); Arguments = $arguments; What = $source }
    }
    $problems = @(Invoke-CompilerJobs @($commands))
    if ($problems.Count) { $problems | ForEach-Object { Write-Host "  [fail] $_" }; throw 'the shared parts of the overlay test do not build' }
    return $objects
}

# The state test and the render test of the sources under $Base, into $Dir. Leaves $LASTEXITCODE for a mutation build.
function Build-State($Target, [string]$Base, [string]$Exe, [string[]]$Warnings = @('-Wall', '-Wextra', '-Werror')) {
    & $Target.Clang @($Target.Flags) '-std=gnu11' @Warnings '-I' (Join-Path $Base 'src') (Join-Path $root $stateTest) @($Target.StateLink) '-o' $Exe
}
function Build-Render($Target, [string]$Base, [string]$Dir, [string[]]$Objects, [string]$Exe) {
    $object = Join-Path $Dir 'render.o'
    $arguments = Get-RenderArguments $Target $Base $object
    & $Target.Clangxx @arguments
    if ($LASTEXITCODE -ne 0) { return }
    $overlayObject = Join-Path $Dir 'startup_overlay.o'
    & $Target.Clang @($Target.Flags) '-std=gnu11' '-I' (Join-Path $Base 'src') '-c' (Join-Path $Base 'src/startup_overlay.c') '-o' $overlayObject
    if ($LASTEXITCODE -ne 0) { return }
    & $Target.Clangxx @($Target.Flags) $object $overlayObject @Objects @($Target.Link) '-o' $Exe
}
# The units a mutation may change are compiled from $Base when it holds them, the others from the repository.
function Build-Present($Target, [string]$Base, [string]$Dir, [string[]]$Objects, [string]$Exe) {
    New-Item -ItemType Directory -Force -Path $Dir | Out-Null
    $includes = @(@("$root/tests/overlay_present", "$Base/gpu/shim", "$Base/launcher", "$Base/src") + @($Target.Includes) |
        ForEach-Object { '-I'; $_ })
    $units = @($presentTest, 'src/startup_overlay.c', $swapchain, $watch) + @($Target.PresentUnits)
    $built = @()
    $commands = foreach ($source in $units) {
        $object = Join-Path $Dir (($source -replace '[\\/.]', '_') + '.o')
        $built += $object
        $file = if (Test-Path -LiteralPath (Join-Path $Base $source)) { Join-Path $Base $source } else { Join-Path $root $source }
        $cpp = $source.EndsWith('.cpp')
        $arguments = @($Target.Flags) + $(if ($cpp) { @('-std=gnu++23') + @($Target.CppFlags) } else { @('-std=gnu11') }) + $includes +
            @('-w', '-c', $file, '-o', $object)
        @{ Exe = $(if ($cpp) { $Target.Clangxx } else { $Target.Clang }); Arguments = $arguments; What = $source }
    }
    $problems = @(Invoke-CompilerJobs @($commands))
    if ($problems.Count) { $problems | ForEach-Object { Write-Host "  [fail] $_" }; $global:LASTEXITCODE = 1; return }
    & $Target.Clangxx @($Target.Flags) @built @Objects @($Target.PresentLink) '-o' $Exe
}

$presentSources = @('gpu/third_party/imgui/backends/imgui_impl_vulkan.cpp', 'gpu/shadps4/video_core/renderer_vulkan/vk_compat_device.cpp',
    'gpu/shim/common/logging/log.cpp', 'gpu/shim/common/assert.cpp', 'gpu/shim/common/device_lost.cpp', 'gpu/shim/common/gpu_trace.cpp')
$presentMutations = @{
    frozen = @{ Name = 'the spinner waits for the game'; File = 'gpu/shim/dcp_startup_overlay.h'; Old = 'float(ms % 1600)'; New = 'float(ms % 1)' }
    idle = @{ Name = 'a load without new frames is not redrawn'; File = 'gpu/shim/dcp_present.h'; Old = 'return port_open && overlay_live && since_last >= kLiveOverlayPeriod;'; New = 'return false;' }
    missing = @{ Name = 'the overlay never draws the indicator'; File = $overlay; Old = 'if (startup_visible) {'; New = 'if (false) {' }
    video = @{ Name = 'a video starts without the overlay knowing'; File = $watch; Old = '        sos_startup_overlay_video();'; New = '' }
}

try {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $hostTarget = @{
        Clang = Join-Path $tc.Bin 'clang.exe'; Clangxx = Join-Path $tc.Bin 'clang++.exe'
        Flags = @('--target=x86_64-w64-mingw32', '-O1', '-ffunction-sections', '-fdata-sections')
        CppFlags = @('-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN', '-DIMGUI_IMPL_VULKAN_NO_PROTOTYPES', '-Wno-deprecated-declarations',
            '-DFMT_HEADER_ONLY', '-include', (Join-Path $root 'gpu/shim/dcp_win_compat.h'))
        Includes = @('src', 'launcher', 'gpu/shim', 'gpu/shadps4', 'gpu/third_party/gcn/include', 'gpu/third_party/half/include',
            'gpu/third_party/imgui', 'gpu/third_party/imgui/backends', 'gpu/third_party/robin-map/include' | ForEach-Object { Join-Path $root $_ })
        Sources = @('gpu/shim/dcp_png.cpp'); StateLink = @('-pthread')
        Link = @('-Wl,--gc-sections', '-pthread', '-lSDL3', '-lpng', '-lz')
    }
    $hostTarget.PresentUnits = @()
    $hostTarget.PresentLink = @('-Wl,--gc-sections', '-pthread', '-lSDL3', '-lpng', '-lz')
    $result = 0
    $base = Join-Path $temp 'host'
    if ($Present -and -not $Android) {
        $hostTarget.Sources += $presentSources
        $objects = Build-Common $hostTarget $base
        $exe = Join-Path $base 'present.exe'
        Build-Present $hostTarget $root $base $objects $exe
        if ($LASTEXITCODE -ne 0) { throw 'could not compile the startup overlay presentation test' }
        foreach ($mode in 'intro', 'skip', 'intro passes') {
            $run = Invoke-TimedProgram $exe 90 $mode
            Write-Host $run.Text.TrimEnd()
            if ($run.Code -eq 77) { Write-GroupSkipped 'no usable Vulkan device'; exit 0 }
            if ($run.Code -ne 0) { $result = 1; Write-Host "  [fail] $mode`: exit $($run.Code)" }
        }
        $mutations = @($presentMutations.missing, $presentMutations.frozen, $presentMutations.idle, $presentMutations.video,
            @{ Name = 'a pre-rotated image is drawn upright'; File = $overlay; Old = 'if (pre_transform == DcpPresent::kTransformIdentity || !DcpPresent::IsPlainRotation(pre_transform)) {'; New = 'if (true) {' })
        $detected = 0
        foreach ($mutation in $mutations) {
            $work = Join-Path $temp ('mut_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
            New-Workspace $work
            if ($mutation.File -eq $watch) { Copy-ToWorkspace $work (Join-Path $root $watch) $watch | Out-Null }
            Edit-WorkspaceText (Join-Path $work $mutation.File) $mutation.Old $mutation.New
            $mutated = Join-Path $work 'present.exe'
            if (Test-MutationDetected $mutation.Name { Build-Present $hostTarget $work (Join-Path $work 'obj') $objects $mutated }.GetNewClosure() $mutated) { $detected++ } else { $result = 1 }
        }
        Write-Host "startup-overlay-present mutations: $detected of $($mutations.Count) detected"
        exit $result
    }
    $objects = Build-Common $hostTarget $base
    $render = Join-Path $base 'render.exe'
    Build-Render $hostTarget $root $base $objects $render
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the startup overlay render test' }
    $dump = Join-Path $base 'host.bin'

    if (-not $Android) {
        $state = Join-Path $base 'state.exe'
        Build-State $hostTarget $root $state
        if ($LASTEXITCODE -ne 0) { throw 'could not compile startup overlay test' }
        foreach ($run in (Invoke-TimedProgram $state), (Invoke-TimedProgram $render 60 "intro `"$dump`""), (Invoke-TimedProgram $render 60 'skip')) {
            Write-Host $run.Text.TrimEnd()
            if ($run.Code -ne 0) { $result = 1 }
        }
        $mutations = @(
            @{ Name = 'nothing is shown while the game loads its intro'; Old = 'skip_intro ? SOS_OVERLAY_SKIPPING : SOS_OVERLAY_GAME'; New = 'skip_intro ? SOS_OVERLAY_SKIPPING : SOS_OVERLAY_DONE' },
            @{ Name = 'a close before the intro is not one during the load'; Old = 'now == SOS_OVERLAY_GAME || '; New = '' },
            @{ Name = 'the intro still counts as loading'; Old = '&expected, SOS_OVERLAY_INTRO);'; New = '&expected, SOS_OVERLAY_GAME);' },
            @{ Name = 'the overlay is drawn over the intro video'; Old = ' && (atomic_load(&skips_intro) || !atomic_load(&video_playing));'; New = ';' },
            @{ Name = 'the overlay never returns after a video'; Old = 'atomic_store(&video_playing, 0); }'; New = 'atomic_store(&video_playing, 1); }' },
            @{ Name = 'a video hides a skipped intro'; Old = '(atomic_load(&skips_intro) || !atomic_load(&video_playing))'; New = '!atomic_load(&video_playing)' },
            @{ Name = 'a build without the title marker stays loading for good'; Old = 'atomic_load(&title_followed) ? SOS_OVERLAY_LOADING : SOS_OVERLAY_DONE'; New = '1 ? SOS_OVERLAY_LOADING : SOS_OVERLAY_DONE' },
            @{ Name = 'the title menu dismisses a skipped intro before its claim'; Old = '!atomic_load(&skips_intro) && '; New = '' },
            @{ Name = 'the title menu never ends the load'; Old = 'sos_startup_overlay_ready();'; New = '(void)0;' },
            @{ Name = 'a close during the load goes unrecorded'; Old = 'if (sos_startup_overlay_loading())'; New = 'if (0)' },
            @{ Name = 'a close is only recorded while the indicator shows'; Old = 'if (sos_startup_overlay_loading())'; New = 'if (sos_startup_overlay_visible())' },
            @{ Name = 'any presented frame dismisses the overlay'; Old = 'if (!success || !title_frame) return;'; New = 'if (!success) return;' }
        )
        $detected = 0
        foreach ($mutation in $mutations) {
            $work = Join-Path $temp ('mut_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
            New-Workspace $work
            Edit-WorkspaceText (Join-Path $work 'src/startup_overlay.c') $mutation.Old $mutation.New
            $exe = Join-Path $work 'test.exe'
            if (Test-MutationDetected $mutation.Name { Build-State $hostTarget $work $exe @('-w') }.GetNewClosure() $exe) { $detected++ } else { $result = 1 }
        }
        $drawing = @(
            @{ Name = 'the overlay never draws the indicator'; File = $overlay; Old = 'if (startup_visible) {'; New = 'if (false) {' },
            @{ Name = 'the presenter is not told the indicator is up'; File = $overlay; Old = 'NoticeShown() || StartupOverlayVisible() ||'; New = 'NoticeShown() ||' },
            @{ Name = 'the indicator ignores the selected language'; File = $overlay; Old = 'sos::Tr(sos_startup_overlay_text(sos_startup_overlay_state())));'; New = 'sos_startup_overlay_text(sos_startup_overlay_state()));' },
            @{ Name = 'the spinner waits for the game'; File = 'gpu/shim/dcp_startup_overlay.h'; Old = 'float(ms % 1600)'; New = 'float(ms % 1)' },
            @{ Name = 'a load without new frames is not redrawn'; File = 'gpu/shim/dcp_present.h'; Old = 'return port_open && overlay_live && since_last >= kLiveOverlayPeriod;'; New = 'return false;' },
            @{ Name = 'the redraws do not wait'; File = 'gpu/shim/dcp_present.h'; Old = ' && since_last >= kLiveOverlayPeriod;'; New = ';' }
        )
        foreach ($mutation in $drawing) {
            $work = Join-Path $temp ('mut_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
            New-Workspace $work
            Edit-WorkspaceText (Join-Path $work $mutation.File) $mutation.Old $mutation.New
            $exe = Join-Path $work 'test.exe'
            if (Test-MutationDetected $mutation.Name { Build-Render $hostTarget $work $work $objects $exe }.GetNewClosure() $exe) { $detected++ } else { $result = 1 }
        }
        Write-Host "startup-overlay mutations: $detected of $($mutations.Count + $drawing.Count) detected"
        exit $result
    }

    $sdk = Get-AndroidSdk
    $ndk = [regex]::Match([IO.File]::ReadAllText((Join-Path $root 'android\gradle.properties')), '(?m)^sos\.ndkVersion=(\S+)').Groups[1].Value
    $llvm = if ($sdk) { Join-Path $sdk "ndk\$ndk\toolchains\llvm\prebuilt\windows-x86_64" }
    $headers = Join-Path $root 'build\android\gpu-deps\include'
    if (-not $llvm -or -not (Test-Path -LiteralPath (Join-Path $llvm 'bin\clang.exe'))) { Write-GroupSkipped "no Android NDK $ndk"; exit 0 }
    if (-not (Test-Path -LiteralPath $headers)) { Write-GroupSkipped 'no Android GPU headers (.\tools\build-android.ps1)'; exit 0 }
    $deviceTarget = @{
        Clang = Join-Path $llvm 'bin\clang.exe'; Clangxx = Join-Path $llvm 'bin\clang++.exe'
        Flags = @('--target=aarch64-none-linux-android30', "--sysroot=$(Join-Path $llvm 'sysroot')", '-O1', '-ffunction-sections', '-fdata-sections')
        CppFlags = @('-DIMGUI_IMPL_VULKAN_NO_PROTOTYPES', '-DSOS_ANDROID_GPU=1', '-DFMT_HEADER_ONLY', '-DXXH_INLINE_ALL', '-DBOOST_ASIO_STANDALONE',
            '-Wno-deprecated-declarations')
        Includes = @('android/native', 'src', 'launcher', 'gpu/shim', 'gpu/shadps4', 'gpu/third_party/gcn/include', 'gpu/third_party/half/include',
            'gpu/third_party/imgui', 'gpu/third_party/imgui/backends', 'gpu/third_party/magic_enum/include' | ForEach-Object { Join-Path $root $_ }) +
            @($headers, (Join-Path $headers 'vma'))
        Sources = @('android/native/gpu_sdl_android.cpp', 'android/native/gpu_png_android.cpp'); StateLink = @()
        Link = @('-static-libstdc++', '-Wl,--gc-sections', '-llog', '-landroid', '-ljnigraphics')
    }
    $deviceDir = Join-Path $temp 'arm64'
    if ($Present) {
        # The package build-android.ps1 -Gpu puts in the APK, and the libadrenotools it links.
        $pins = Read-DriverCatalog (Join-Path $root 'android\drivers')
        $turnip = @($pins | Where-Object { $_.role -eq 'bundled' })[0]
        $archive = Join-Path $root "build\android\driver-assets\drivers\$($turnip.id)\$($turnip.package)"
        $adrenotools = Join-Path $root 'build\android\adrenotools'
        $hooks = @($script:AdrenotoolsHooks | ForEach-Object { Join-Path $adrenotools "jni\arm64-v8a\$_" })
        $library = Get-ChildItem -Path (Join-Path $adrenotools 'build-arm64-*\libadrenotools.a') -ErrorAction SilentlyContinue |
            Sort-Object LastWriteTime | Select-Object -Last 1
        if (-not $library -or @(@($archive) + $hooks | Where-Object { -not (Test-Path -LiteralPath $_) }).Count) {
            Write-GroupSkipped 'no libadrenotools or bundled Turnip package (.\tools\build-android.ps1 -Gpu)'; exit 0
        }
        if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne $turnip.sha256) { throw "$archive is not the pinned package" }
        $problem = Test-DriverPackage $archive $turnip
        if ($problem) { throw "$archive`: $problem" }
        $turnipLibrary = Join-Path $temp $turnip.library
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $zip = [IO.Compression.ZipFile]::OpenRead($archive)
        try { [IO.File]::WriteAllBytes($turnipLibrary, (Read-ZipEntryBytes $zip $turnip.library)) } finally { $zip.Dispose() }

        $deviceTarget.Sources += $presentSources + @('gpu/shadps4/video_core/renderer_vulkan/vk_platform.cpp', 'android/native/game_surface.cpp',
            'android/native/vulkan_driver.cpp')
        $deviceTarget.CppFlags += '-DANDROID', '-DVK_USE_PLATFORM_ANDROID_KHR=', '-DSOS_ADRENOTOOLS=1'
        $deviceTarget.Includes += (Join-Path $adrenotools 'src\include'), (Join-Path $adrenotools 'src\src')
        $deviceTarget.PresentUnits = @($androidWindow)
        $deviceTarget.PresentLink = @($library.FullName, (Join-Path $library.DirectoryName 'lib\linkernsbypass\liblinkernsbypass.a'),
            '-static-libstdc++', '-Wl,--gc-sections', '-llog', '-landroid', '-ljnigraphics', '-lmediandk', '-ldl')
    }
    $deviceObjects = Build-Common $deviceTarget $deviceDir
    $devicePresent = Join-Path $deviceDir 'present'
    if ($Present) {
        Build-Present $deviceTarget $root $deviceDir $deviceObjects $devicePresent
        if ($LASTEXITCODE -ne 0) { throw 'the ARM64 presentation test does not build' }
        Write-Host 'Built the ARM64 overlay presentation test'
    }
    $deviceState = Join-Path $deviceDir 'state'
    $deviceRender = Join-Path $deviceDir 'render'
    if (-not $Present) {
        Build-State $deviceTarget $root $deviceState
        if ($LASTEXITCODE -ne 0) { throw 'the ARM64 state test does not build' }
        Build-Render $deviceTarget $root $deviceDir $deviceObjects $deviceRender
        if ($LASTEXITCODE -ne 0) { throw 'the ARM64 render test does not build' }
        Write-Host 'Built the ARM64 overlay tests'
    }

    $script:Adb = Get-Adb
    if (-not $script:Adb) { Write-GroupSkipped 'ARM64 tests built, not run: no adb'; exit 0 }
    $script:DeviceSerial = ''
    $listing = Invoke-Adb @('devices', '-l')
    $choice = Select-AdbDevice @(ConvertFrom-AdbDevices ([Text.Encoding]::UTF8.GetString($listing.Bytes))) $Serial $false
    if (-not $choice.Device) { Write-GroupSkipped "ARM64 tests built, not run: $($choice.Error)"; exit 0 }
    $script:DeviceSerial = $choice.Device.Serial

    $remote = '/data/local/tmp/sos_overlay_tests_' + [guid]::NewGuid().ToString('N')
    function Invoke-Device([string]$Command) {
        $run = Invoke-Adb @('shell', $Command)
        return [pscustomobject]@{ Code = $run.Code; Text = [Text.Encoding]::UTF8.GetString($run.Bytes).Trim() }
    }
    function Invoke-OnDevice([string]$File, [string]$Arguments = '', [string]$Environment = '') {
        $name = [guid]::NewGuid().ToString('N').Substring(0, 8)
        if ((Invoke-Adb @('push', $File, "$remote/$name")).Code -ne 0) { throw "could not copy $File to the device" }
        return Invoke-Device "cd $remote && chmod 700 $name && $Environment timeout 60 ./$name $Arguments 2>&1"
    }
    # The pictures the device drew, beside this computer's.
    function Compare-DevicePictures {
        $pulled = Join-Path $temp ('device_' + [guid]::NewGuid().ToString('N').Substring(0, 8) + '.bin')
        if ((Invoke-Adb @('pull', "$remote/device.bin", $pulled)).Code -ne 0) { return [pscustomobject]@{ Code = 1; Text = 'no pictures on the device' } }
        return Invoke-TimedProgram $render 60 "compare `"$dump`" `"$pulled`""
    }
    function Test-DeviceRender([string]$Program) {
        $intro = Invoke-OnDevice $Program 'intro device.bin'
        if ($intro.Code -ne 0) { return $intro }
        $compare = Compare-DevicePictures
        [void](Invoke-Device "rm -f $remote/device.bin")
        return [pscustomobject]@{ Code = $compare.Code; Text = "$($intro.Text)`n$($compare.Text.Trim())" }
    }
    if ((Invoke-Device "mkdir $remote").Code -ne 0) { throw 'could not create the device folder' }
    try {
        if ($Present) {
            foreach ($mode in 'intro', 'skip', 'intro passes') {
                $run = Invoke-OnDevice $devicePresent $mode
                Write-Host $run.Text.TrimEnd()
                if ($run.Code -eq 77) { Write-GroupSkipped 'no usable Vulkan device on the phone'; exit 0 }
                if ($run.Code -ne 0) { $result = 1; Write-Host "  [fail] on the device ($mode): exit $($run.Code)" }
            }
            if ((Invoke-Device "test -e /dev/kgsl-3d0 && [ `$(getprop ro.build.version.sdk) -ge $($turnip['min-api']) ]").Code -eq 0) {
                [void](Invoke-Device "mkdir $remote/hooks $remote/$($turnip.id)")
                foreach ($hook in $hooks) {
                    if ((Invoke-Adb @('push', $hook, "$remote/hooks/")).Code -ne 0) { throw "could not copy $hook to the device" }
                }
                if ((Invoke-Adb @('push', $turnipLibrary, "$remote/$($turnip.id)/")).Code -ne 0) { throw 'could not copy Turnip to the device' }
                $selection = "SOS_TURNIP_DIR=$remote/$($turnip.id)/ SOS_TURNIP_HOOKS=$remote/hooks/ SOS_TURNIP_ID=$($turnip.id) " +
                    "SOS_TURNIP_LIBRARY=$($turnip.library) SOS_TURNIP_MIN_API=$($turnip['min-api']) SOS_TURNIP_GENERATIONS='$($turnip.generations)'"
                foreach ($mode in 'intro', 'skip') {
                    $run = Invoke-OnDevice $devicePresent $mode $selection
                    Write-Host $run.Text.TrimEnd()
                    if ($run.Code -ne 0) { $result = 1; Write-Host "  [fail] on Turnip ($mode): exit $($run.Code)" }
                }
            } else {
                Write-Host "bundled Turnip $($turnip.version): Automatic does not load it on this device, not tested"
            }
            $mutations = @($presentMutations.missing, $presentMutations.frozen, $presentMutations.idle,
                @{ Name = 'the indicator is off on Android only'; File = 'src/startup_overlay.c'; Old = 'int sos_startup_overlay_visible(void) {'; New = "int sos_startup_overlay_visible(void) {`n#ifdef __ANDROID__`n    return 0;`n#endif" },
                @{ Name = 'a surface the activity replaced is kept'; File = $swapchain; Old = 'return surface && window.SurfaceGeneration() != surface_generation;'; New = 'return false;' },
                @{ Name = 'a paused game screen is not told to the renderer'; File = $androidWindow; Old = 'DcpBackground::background.store(background != 0, std::memory_order_release);'; New = '' })
            $detected = 0
            foreach ($mutation in $mutations) {
                $work = Join-Path $temp ('mut_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
                New-Workspace $work
                foreach ($unit in $swapchain, $androidWindow) { Copy-ToWorkspace $work (Join-Path $root $unit) $unit | Out-Null }
                Edit-WorkspaceText (Join-Path $work $mutation.File) $mutation.Old $mutation.New
                $exe = Join-Path $work 'present'
                Build-Present $deviceTarget $work (Join-Path $work 'obj') $deviceObjects $exe
                if ($LASTEXITCODE -ne 0) { Write-Host "  [fail] mutation '$($mutation.Name)' did not compile"; $result = 1; continue }
                $run = Invoke-OnDevice $exe 'intro'
                if ($run.Code -in 0, 124, 142 -or (Test-CrashOnly $run.Code $run.Text)) { Write-Host "  [fail] mutation '$($mutation.Name)' was not detected or timed out (exit $($run.Code))"; $result = 1 }
                else { Write-Host "  mutation detected on the device: $($mutation.Name)"; $detected++ }
            }
            Write-Host "android-startup-overlay-present mutations: $detected of $($mutations.Count) detected"
            exit $result
        }
        $hostRun = Invoke-TimedProgram $render 60 "intro `"$dump`""
        if ($hostRun.Code -ne 0) { Write-Host $hostRun.Text; throw 'the pictures of this computer could not be drawn' }
        foreach ($run in (Invoke-OnDevice $deviceState), (Test-DeviceRender $deviceRender), (Invoke-OnDevice $deviceRender 'skip')) {
            Write-Host $run.Text.TrimEnd()
            if ($run.Code -ne 0) { $result = 1; Write-Host "  [fail] on the device: exit $($run.Code)" }
        }

        $onDevice = @(
            @{ Name = 'the indicator is off on Android only'; File = 'src/startup_overlay.c'; Draws = $false; Old = 'int sos_startup_overlay_visible(void) {'; New = "int sos_startup_overlay_visible(void) {`n#ifdef __ANDROID__`n    return 0;`n#endif" },
            @{ Name = 'Android puts the indicator elsewhere'; File = $overlay; Draws = $true; Old = 'PlacePanel(label, 0, stack'; New = 'PlacePanel(label, DcpOverlayBox::kSizing.ui_scale > 1.0f ? 1 : 0, stack' },
            @{ Name = 'Android draws another panel'; File = $overlay; Draws = $true; Old = 'constexpr ImU32 panel_color = IM_COL32(20, 12, 10, 200);'; New = 'const ImU32 panel_color = DcpOverlayBox::kSizing.ui_scale > 1.0f ? IM_COL32(120, 112, 110, 200) : IM_COL32(20, 12, 10, 200);' }
        )
        $detected = 0
        foreach ($mutation in $onDevice) {
            $work = Join-Path $temp ('mut_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
            New-Workspace $work
            Edit-WorkspaceText (Join-Path $work $mutation.File) $mutation.Old $mutation.New
            $exe = Join-Path $work 'test'
            if ($mutation.Draws) { Build-Render $deviceTarget $work $work $deviceObjects $exe } else { Build-State $deviceTarget $work $exe @('-w') }
            if ($LASTEXITCODE -ne 0) { Write-Host "  [fail] mutation '$($mutation.Name)' did not compile"; $result = 1; continue }
            $run = if ($mutation.Draws) { Test-DeviceRender $exe } else { Invoke-OnDevice $exe }
            if ($run.Code -in 0, 124, 142 -or (Test-CrashOnly $run.Code $run.Text)) { Write-Host "  [fail] mutation '$($mutation.Name)' was not detected or timed out (exit $($run.Code))"; $result = 1 }
            else { Write-Host "  mutation detected on the device: $($mutation.Name)"; $detected++ }
        }
        Write-Host "android-startup-overlay mutations: $detected of $($onDevice.Count) detected"
    } finally {
        if ($remote -match '^/data/local/tmp/sos_overlay_tests_[0-9a-f]{32}$') { [void](Invoke-Device "rm -rf $remote") }
    }
    exit $result
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories -ClearReadOnly
}
