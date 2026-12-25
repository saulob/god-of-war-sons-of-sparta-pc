# Android native library contracts without a build: the JNI exports match NativeBridge.java, every native source is in
# the CMake build, the SoS-specific replacements take the place of the desktop files and the FFmpeg build carries the
# host encoders (MediaCodec first, the pinned static x264 as fallback) that EncoderCandidates() reports.
param([Parameter(Mandatory = $true)][string]$Scratch)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$Scratch = [IO.Path]::GetFullPath($Scratch)
if (-not (Test-Path -LiteralPath $Scratch -PathType Container) -or @(Get-ChildItem -LiteralPath $Scratch -Force).Count) {
    Write-Output "FAIL  the scratch directory must exist and be empty: $Scratch"
    exit 2
}
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path

$script:Failures = 0
function Test-Case([bool]$Ok, [string]$Name) {
    if ($Ok) { Write-Output "PASS  $Name" } else { Write-Output "FAIL  $Name"; $script:Failures++ }
}
function Read-Source([string]$Relative) {
    $path = Join-Path $root $Relative
    if (Test-Path -LiteralPath $path -PathType Leaf) { return (Get-Content -LiteralPath $path -Raw) -replace "`r", '' }
    Write-Output "FAIL  missing $Relative"
    $script:Failures++
    return ''
}

$native = Join-Path $root 'android\native'
$bridge = Read-Source 'android\app\src\main\java\io\github\sonsofspartapc\NativeBridge.java'
$jni = Read-Source 'android\native\jni_bridge.cpp'
$cmake = Read-Source 'android\native\CMakeLists.txt'
$gpuCmake = Read-Source 'android\native\gpu.cmake'
$boot = Read-Source 'android\native\game_boot.c'
$loader = Read-Source 'src\loader.c'
$pad = Read-Source 'android\native\runtime_pad_android.c'
$ffmpeg = Read-Source 'tools\build-ffmpeg-android.sh'
$online = Read-Source 'src\runtime_online.cpp'
$topCmake = Read-Source 'CMakeLists.txt'

$declared = @([regex]::Matches($bridge, '(?m)\bnative\s+[\w\[\]<>]+\s+(\w+)\s*\(') | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
$exported = @([regex]::Matches($jni, 'Java_io_github_sonsofspartapc_NativeBridge_(\w+)\s*\(') | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
Test-Case ($declared.Count -gt 0) 'jni: NativeBridge.java declares native methods'
$missing = @($declared | Where-Object { $exported -notcontains $_ })
$extra = @($exported | Where-Object { $declared -notcontains $_ })
Test-Case (-not $missing.Count) "jni: every NativeBridge native method is exported$(if ($missing.Count) { ' (missing ' + ($missing -join ', ') + ')' })"
Test-Case (-not $extra.Count) "jni: no export without a NativeBridge declaration$(if ($extra.Count) { ' (extra ' + ($extra -join ', ') + ')' })"
$store = Read-Source 'android\app\src\main\java\io\github\sonsofspartapc\VulkanDriverStore.java'
function Compress-Space([string]$Text) { return ($Text -replace '\s+', ' ').Trim() }

# Items of a comma list, ignoring commas inside brackets and string literals.
function Split-TopLevel([string]$Text) {
    $items = New-Object System.Collections.Generic.List[string]
    $current = New-Object System.Text.StringBuilder
    $depth = 0
    $inString = $false
    for ($i = 0; $i -lt $Text.Length; $i++) {
        $c = [string]$Text[$i]
        if ($inString) {
            [void]$current.Append($c)
            if ($c -eq '\' -and $i + 1 -lt $Text.Length) { $i++; [void]$current.Append([string]$Text[$i]) }
            elseif ($c -eq '"') { $inString = $false }
            continue
        }
        if ($c -eq '"') { $inString = $true; [void]$current.Append($c); continue }
        if ($c -eq '(' -or $c -eq '{' -or $c -eq '[') { $depth++ }
        elseif ($c -eq ')' -or $c -eq '}' -or $c -eq ']') { $depth-- }
        if ($c -eq ',' -and $depth -eq 0) { $items.Add((Compress-Space $current.ToString())); [void]$current.Clear() }
        else { [void]$current.Append($c) }
    }
    $last = Compress-Space $current.ToString()
    if ($last) { $items.Add($last) }
    return , $items.ToArray()
}

# The driver descriptor Java writes and the native side reads: 16 fields in one order, in four places.
function Get-DescriptorContractProblems([string]$Store, [string]$Bridge, [string]$Jni, [string]$Header) {
    $problems = New-Object System.Collections.Generic.List[string]
    $members = @('dir:p', 'library:p', 'name:p', 'error:p', 'id:p', 'family:p', 'generations:p', 'min_api:int', 'version:p',
                 'library_sha256:p', 'page_size:long', 'models:p', 'memory_modes:p', 'sysmem_gpus:p', 'experimental_gpus:p', 'auto_gpus:p')

    $struct = [regex]::Match($Header, '(?s)typedef struct \{((?:(?!\} dcp_driver_).)*?)\} dcp_driver_package;')
    $declared = @()
    if ($struct.Success) {
        $declared = @([regex]::Matches($struct.Groups[1].Value, '(?m)^\s*(const char \*|int |long )(\w+);') | ForEach-Object {
            $type = $_.Groups[1].Value.Trim()
            $_.Groups[2].Value + ':' + $(if ($type -eq 'int') { 'int' } elseif ($type -eq 'long') { 'long' } else { 'p' }) })
    }
    if (($declared -join ' ') -cne ($members -join ' ')) { $problems.Add("dcp_driver_package members are '$($declared -join ' ')'") }

    if (-not $Jni.Contains('static constexpr jsize kFields = 16;')) { $problems.Add('jni kFields is not 16') }
    $package = [regex]::Match($Jni, '(?s)const auto package = \[\]\(const std::array<std::string, kFields>& f\) \{\s*return dcp_driver_package\{(.*?)\};')
    $read = @()
    if ($package.Success) { $read = Split-TopLevel $package.Groups[1].Value }
    if ($read.Count -ne $members.Count) { $problems.Add("jni reads $($read.Count) fields") }
    else {
        for ($i = 0; $i -lt $members.Count; $i++) {
            $kind = $members[$i].Split(':')[1]
            $want = if ($kind -eq 'int') { "std::atoi(f[$i].c_str())" } elseif ($kind -eq 'long') { "std::atol(f[$i].c_str())" } else { "f[$i].c_str()" }
            if ($read[$i] -cne $want) { $problems.Add("jni field $i reads '$($read[$i])', expected '$want'") }
        }
    }

    $selectionStruct = [regex]::Match($Header, '(?s)typedef struct \{((?:(?!\} dcp_driver_).)*?)\} dcp_driver_selection;')
    $selectionMembers = @()
    if ($selectionStruct.Success) {
        $selectionMembers = @([regex]::Matches($selectionStruct.Groups[1].Value, '(?m)^\s*(?:const char \*|dcp_driver_package )(\w+);') | ForEach-Object { $_.Groups[1].Value })
    }
    $wantMembers = 'request hook_dir health_dir blocked bundled legacy custom extra recommendation memory_mode'
    if (($selectionMembers -join ' ') -cne $wantMembers) { $problems.Add("dcp_driver_selection members are '$($selectionMembers -join ' ')'") }
    $selection = [regex]::Match($Jni, '(?s)const dcp_driver_selection selection\{(.*?)\};')
    $wantInit = 'request_text.c_str() hooks.c_str() health.c_str() failed.c_str() package(ours) package(old) package(theirs) package(chosen) recommended.c_str() memory.c_str()'
    if (-not $selection.Success -or ((Split-TopLevel $selection.Groups[1].Value) -join ' ') -cne $wantInit) { $problems.Add('jni fills dcp_driver_selection in another order') }
    foreach ($pair in @(@('ours', 'bundled'), @('old', 'legacy'), @('theirs', 'custom'), @('chosen', 'extra'))) {
        if (-not $Jni.Contains("const auto $($pair[0]) = fields($($pair[1]));")) { $problems.Add("jni reads $($pair[0]) from another array than $($pair[1])") }
    }
    $signature = [regex]::Match($Jni, '(?s)NativeBridge_nativeVulkanDriver\(\s*JNIEnv\* env, jclass, (.*?)\) \{')
    $wantNative = 'jstring request|jstring hook_dir|jstring health_dir|jstring blocked|jobjectArray bundled|jobjectArray legacy|jobjectArray custom|jobjectArray extra|jstring recommendation|jstring memory_mode'
    if (-not $signature.Success -or ((Split-TopLevel $signature.Groups[1].Value) -join '|') -cne $wantNative) { $problems.Add('jni nativeVulkanDriver parameters differ from the contract') }
    $declaration = [regex]::Match($Bridge, '(?s)static native String nativeVulkanDriver\((.*?)\);')
    $wantJava = 'String request|String hookDir|String healthDir|String blocked|String[] bundled|String[] legacy|String[] custom|String[] extra|String recommendation|String memoryMode'
    if (-not $declaration.Success -or ((Split-TopLevel $declaration.Groups[1].Value) -join '|') -cne $wantJava) { $problems.Add('NativeBridge.nativeVulkanDriver parameters differ from the contract') }
    $call = [regex]::Match($Store, '(?s)NativeBridge\.nativeVulkanDriver\((.*?)\);')
    $wantCall = 'selected.request|context.getApplicationInfo().nativeLibraryDir|root.getAbsolutePath()|blocked|fields(turnip.installed, turnip.error, turnip.pin)|fields(legacy.installed, legacy.error, legacy.pin)|custom|extra|recommendation|selected.memory'
    if (-not $call.Success -or ((Split-TopLevel $call.Groups[1].Value) -join '|') -cne $wantCall) { $problems.Add('VulkanDriverStore passes the driver arguments in another order') }

    $fieldsBody = [regex]::Match($Store, '(?s)static String\[\] fields\(DriverPackage\.Installed pkg, String error, DriverPackage\.Pin pin\) \{.*?\r?\n    \}')
    if (-not $fieldsBody.Success) { $problems.Add('VulkanDriverStore.fields not found'); return , $problems }
    $locals = @('String generations = pin == null ? "" : pin.generations;', 'String pageSize = pin == null ? "0" : Long.toString(pin.pageSize);',
                'String models = pin == null ? "" : pin.models;', 'String memoryModes = pin == null ? "" : pin.memoryModes;',
                'String sysmemGpus = pin == null ? "" : pin.sysmemGpus;', 'String experimentalGpus = pin == null ? "" : pin.experimentalGpus;',
                'String autoGpus = pin == null ? "" : pin.autoGpus;')
    foreach ($local in $locals) { if (-not $fieldsBody.Value.Contains($local)) { $problems.Add("fields() lost: $local") } }
    $patterns = @('^(""|pkg\.dir\.getAbsolutePath\(\))$', '^(""|pkg\.library)$', '^(name|pin == null \? "" : pin\.name \+ " " \+ pin\.version)$',
                  '^error$', '^(""|pkg\.id\(\))$', '^(pin == null \? "" : pin\.family\.key|pkg\.family\(\)\.key)$', '^generations$',
                  '^(pin == null \? "0" : Integer\.toString\(pin\.minApi\)|Integer\.toString\(pin != null \? pin\.minApi : pkg\.minApi\(\)\))$',
                  '^(pin == null \? "" : pin\.version|pin != null \? pin\.version : pkg\.version)$', '^(pin == null \? "" : pin\.librarySha256|pkg\.sha256)$',
                  '^pageSize$', '^models$', '^memoryModes$', '^sysmemGpus$', '^experimentalGpus$', '^autoGpus$')
    $arrays = @([regex]::Matches($fieldsBody.Value, '(?s)return new String\[\] \{(.*?)\};'))
    if ($arrays.Count -ne 2) { $problems.Add("fields() has $($arrays.Count) descriptor arrays") }
    foreach ($array in $arrays) {
        $items = Split-TopLevel $array.Groups[1].Value
        if ($items.Count -ne $patterns.Count) { $problems.Add("a Java descriptor has $($items.Count) fields"); continue }
        for ($i = 0; $i -lt $patterns.Count; $i++) {
            if ($items[$i] -cnotmatch $patterns[$i]) { $problems.Add("Java field $i is '$($items[$i])'") }
        }
    }
    return , $problems
}

$driverHeader = Read-Source 'android\native\vulkan_driver.h'
$descriptorProblems = Get-DescriptorContractProblems $store $bridge $jni $driverHeader
Test-Case ($descriptorProblems.Count -eq 0) "jni: driver descriptors carry the sixteen fields in the order the native side reads, with matching types, arrays and parameters$(if ($descriptorProblems.Count) { ' (' + ($descriptorProblems -join '; ') + ')' })"
$descriptorMutations = @(
    @{ Name = 'two Java fields swapped'; Pattern = 'memoryModes,\s+sysmemGpus'; With = 'sysmemGpus, memoryModes'; Target = 'store' },
    @{ Name = 'a Java field dropped'; Pattern = 'experimentalGpus, autoGpus\};'; With = 'experimentalGpus};'; Target = 'store' },
    @{ Name = 'a Java field added'; Pattern = 'models, memoryModes'; With = 'models, "", memoryModes'; Target = 'store' },
    @{ Name = 'the Java call passes custom and extra swapped'; Pattern = 'custom, extra, recommendation, selected\.memory'; With = 'extra, custom, recommendation, selected.memory'; Target = 'store' },
    @{ Name = 'the bridge declares the last two parameters swapped'; Pattern = 'String recommendation, String memoryMode'; With = 'String memoryMode, String recommendation'; Target = 'bridge' },
    @{ Name = 'two native fields read swapped'; Pattern = 'f\[12\]\.c_str\(\), f\[13\]\.c_str\(\)'; With = 'f[13].c_str(), f[12].c_str()'; Target = 'jni' },
    @{ Name = 'the page size is read as text'; Pattern = 'std::atol\(f\[10\]\.c_str\(\)\)'; With = 'f[10].c_str()'; Target = 'jni' },
    @{ Name = 'the native field count is stale'; Pattern = 'kFields = 16;'; With = 'kFields = 12;'; Target = 'jni' },
    @{ Name = 'the native packages are filled swapped'; Pattern = 'package\(old\), package\(theirs\)'; With = 'package(theirs), package(old)'; Target = 'jni' },
    @{ Name = 'the native legacy array is read from custom'; Pattern = 'const auto old = fields\(legacy\);'; With = 'const auto old = fields(custom);'; Target = 'jni' },
    @{ Name = 'two struct members swapped'; Pattern = 'const char \*sysmem_gpus;\s+const char \*experimental_gpus;'; With = "const char *experimental_gpus;`n    const char *sysmem_gpus;"; Target = 'header' }
)
foreach ($mutation in $descriptorMutations) {
    $texts = @{ store = $store; bridge = $bridge; jni = $jni; header = $driverHeader }
    $regex = New-Object System.Text.RegularExpressions.Regex($mutation.Pattern)
    $changed = $regex.Replace($texts[$mutation.Target], $mutation.With, 1)
    $texts[$mutation.Target] = $changed
    $found = Get-DescriptorContractProblems $texts.store $texts.bridge $texts.jni $texts.header
    Test-Case ($changed -cne $(@{ store = $store; bridge = $bridge; jni = $jni; header = $driverHeader }[$mutation.Target]) -and $found.Count -gt 0) "jni: the descriptor contract detects $($mutation.Name)"
}
Test-Case ($jni.Contains('"SOS_PORT_VERSION=" SOS_PORT_VERSION')) 'jni: the port version marker comes from SOS_PORT_VERSION'
Test-Case ($cmake -match 'SOS_PORT_VERSION="\$\{PROJECT_VERSION\}"' -and $cmake -notmatch 'SOS_ANDROID_VERSION' -and $jni -notmatch 'SOS_ANDROID_VERSION') 'version: SOS_PORT_VERSION is the top-level project version, the only version macro of the Android library'

$listed = $cmake + "`n" + $gpuCmake
$unlisted = @(Get-ChildItem -LiteralPath $native -File -Recurse | Where-Object { $_.Extension -in '.c', '.cpp' -and -not $listed.Contains($_.Name) } | ForEach-Object { $_.Name })
Test-Case (-not $unlisted.Count) "cmake: every android/native source is built$(if ($unlisted.Count) { ' (unlisted ' + ($unlisted -join ', ') + ')' })"
Test-Case ($cmake -match '(?s)if \(NOT SOS_ANDROID_GPU\).*?FATAL_ERROR') 'cmake: the package refuses a build without the video core'
Test-Case ($topCmake -match '(?s)if \(ANDROID\)\s*add_subdirectory\(android/native\)\s*return\(\)') 'cmake: the top-level project hands Android to android/native'
$desktopList = [regex]::Match($topCmake, '(?s)set\(SOS_RUNTIME_SOURCES(.*?)\)').Groups[1].Value
$desktopRuntime = @([regex]::Matches($desktopList, 'src/(\w+)\.c(pp)?\b') | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
$androidList = [regex]::Match($cmake, '(?s)set\(runtime_sources(.*?)\)').Groups[1].Value + ' ' +
    [regex]::Match($cmake, '(?s)set\(runtime_cpp_sources(.*?)\)').Groups[1].Value
$androidRuntime = @($androidList -split '\s+' | Where-Object { $_ -match '^\w+$' } | Sort-Object -Unique)
$replaced = @('runtime_pad', 'guest_cpu_native', 'guest_entry', 'runtime_redzone', 'redzone_analysis', 'redzone_cache')  # guest_cpu_*: chosen per ABI
$notOnAndroid = @($desktopRuntime | Where-Object { $androidRuntime -notcontains $_ -and $replaced -notcontains $_ })
Test-Case ($desktopRuntime.Count -gt 20 -and -not $notOnAndroid.Count) "cmake: the Android runtime is the desktop runtime$(if ($notOnAndroid.Count) { ' (missing ' + ($notOnAndroid -join ', ') + ')' })"
Test-Case ($cmake.Contains('runtime_pad_android.c') -and $androidRuntime -notcontains 'runtime_pad') 'cmake: libScePad is the Android adapter, not src/runtime_pad.c'
Test-Case ($cmake -match '\$\{root\}/src/guest_entry\.c') 'cmake: guest_entry is built (FEX entry on arm64)'
Test-Case ($cmake -match '(?s)x86_64.*?runtime_redzone\.c.*?else\(\).*?runtime_redzone_android\.c') 'cmake: red-zone rewriting only on the native x86_64 backend'
Test-Case (-not ($cmake -match '(?m)^\s*[^#]*miniz\.c')) 'cmake: miniz comes once, from the video core'

Test-Case ($loader -match '#define SOS_CHECK_IMPORTS_MISSING 3' -and $boot -match 'code == 3') 'load check: the missing-imports status matches between loader and boot'
Test-Case ($boot.Contains('"--check-imports"') -and $boot.Contains('"--cpu-only"')) 'load check: runs the loader import check without the GPU'
Test-Case ($loader -match '#if defined\(__x86_64__\) && !defined\(__ANDROID__\)') 'signals: the desktop fault handler stays off on Android'
Test-Case ($online -match '(?s)defined\(__ANDROID__\)\s*return "Android"') 'online: lobby platform label is Android'

Test-Case ($pad.Contains('static uint32_t skip_dialogue_bit = BTN_TRIANGLE;') -and $pad.Contains('uint32_t bit = sos_pad_button_ps4_bit(keys.skip_dialogue_button);') -and $pad.Contains('sos_keys_load(settings_file, &keys);')) 'pad: Skip Dialogue uses the saved gamepad button (North by default), read from sons_of_sparta.ini at boot'
$deviceReport = Read-Source 'android\app\src\main\java\io\github\sonsofspartapc\DeviceReport.java'
$recovery = Read-Source 'android\app\src\main\java\io\github\sonsofspartapc\DevLauncherActivity.java'
Test-Case (-not ($deviceReport -match 'http|Socket|URL|HttpURLConnection|nativeSend')) 'diagnostics: Share Device Diagnostics has no endpoint or network code'
Test-Case ($recovery.Contains('new Intent(Intent.ACTION_SEND).setType("text/plain")') -and $recovery.Contains('Intent.createChooser(send,') -and $recovery.Contains('v -> shareDeviceDiagnostics()')) 'diagnostics: the report leaves only through the share sheet the player opens from Recovery tools'
Test-Case (((Read-Source 'tests\android\java_test_sources.txt') -split "`r?`n") -contains 'main DeviceReport' -and
    (Read-Source 'tools\test_android.ps1').Contains("tests\android\java_test_sources.txt") -and
    (Read-Source 'tools\build.sh').Contains('tests/android/java_test_sources.txt')) 'diagnostics: DeviceReport is compiled with the Java tests on Windows and Linux'
$launcherJava = Read-Source 'android\app\src\main\java\io\github\sonsofspartapc\LauncherActivity.java'
$launcherHost = Read-Source 'android\native\launcher_host_android.cpp'
$padKeys = @([regex]::Matches($bridge, 'static final int LAUNCHER_(?:KEY|PAD)_\w+ = (\d+);') | ForEach-Object { [int]$_.Groups[1].Value })
$imguiKeys = [regex]::Matches([regex]::Match($launcherHost, 'kKeys\[\] = \{(?s:.*?)\};').Value, 'ImGuiKey_\w+').Count
Test-Case ($padKeys.Count -eq $imguiKeys -and ($padKeys | Measure-Object -Maximum).Maximum -eq $imguiKeys - 1) "launcher: every NativeBridge launcher key has its ImGui key ($($padKeys.Count) constants, $imguiKeys keys)"
Test-Case ($launcherJava.Contains('case KeyEvent.KEYCODE_BUTTON_Y: return NativeBridge.LAUNCHER_PAD_NORTH;') -and $launcherJava.Contains('case KeyEvent.KEYCODE_BUTTON_THUMBR: return NativeBridge.LAUNCHER_PAD_R3;') -and $launcherHost.Contains('ImGuiKey_GamepadFaceUp')) 'launcher: the Skip Dialogue capture row receives North, West, Start, L3 and R3 from a gamepad'
Test-Case ($pad.Contains("is not on Android controllers; North is used")) 'pad: a saved button Android controllers lack is reported, not dropped silently'
Test-Case ($pad.Contains('if (slot == 0 && game_read && (out->buttons & skip_dialogue_bit)) skip_dialogue_down |= RUNTIME_SKIP_FROM_GAMEPAD;') -and
    $pad.Contains('skip_dialogue_down |= RUNTIME_SKIP_FROM_SCREEN;')) 'pad: Skip Dialogue reads the merged gamepad buttons (keys and hat axes) and the on-screen controller'
Test-Case ($pad -notmatch 'void runtime_pad_set_settings\(const char \*settings_file\) \{ \(void\)settings_file; \}') 'pad: the settings file is no longer ignored'
Test-Case (-not ($pad -match '\bSDL_')) 'pad: no SDL in the Android libScePad'
Test-Case ($pad.Contains('dcp_touchscreen_tap_clicks(dcp_touchscreen_global(), !enabled);')) 'pad: a screen tap clicks the touchpad (the Map) only while the on-screen controller is hidden'
Test-Case ($pad.Contains('if (slot == 0) watch_map(d, &origin, refused_by);') -and $pad.Contains('if (count <= 16) return 1;')) 'pad: Map presses are logged with their source, bounded'

$buildScript = (Read-Source 'tools\build-android.ps1') + (Read-Source 'tools\_android_verify.ps1')
$buildInputs = @([regex]::Matches($buildScript, "Join-Path \`$root '(android\\[^']+)'") | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
$absentInputs = @($buildInputs | Where-Object { -not (Test-Path -LiteralPath (Join-Path $root $_)) })
Test-Case ($buildInputs -contains 'android\fex\dcp_flags.cmake' -and -not $absentInputs.Count) "build: every android\ input the build script names exists$(if ($absentInputs.Count) { ' (missing ' + ($absentInputs -join ', ') + ')' })"
Test-Case (@(Get-ChildItem -LiteralPath (Join-Path $root 'android\fex\patches') -Filter *.patch).Count -ge 5) 'build: the FEX patches are present'

Test-Case ($ffmpeg.Contains('pin=$root/gpu/ffmpeg.txt')) 'ffmpeg: the Android build uses the desktop pin'
Test-Case ($ffmpeg.Contains('--disable-everything') -and -not ($ffmpeg -match '--enable-(nvenc|network|vaapi|amf)')) 'ffmpeg: everything off except what Android needs'
Test-Case ($ffmpeg.Contains('--enable-encoder=libx264,h264_mediacodec') -and $ffmpeg.Contains('--enable-mediacodec') -and $ffmpeg.Contains('--enable-jni')) 'ffmpeg: the MediaCodec and x264 host encoders are built'
Test-Case ($ffmpeg.Contains('--enable-bsf=h264_metadata') -and $ffmpeg.Contains("|| die 'FFmpeg left out the h264_metadata filter")) 'ffmpeg: the filter MediaCodec needs for sizes that are no multiple of 16 is built, and the build stops without it'
Test-Case ($ffmpeg.Contains('$1 == "dep" && $2 == "x264"') -and $ffmpeg.Contains('--disable-cli')) 'ffmpeg: x264 is the pinned desktop dependency, library only'
Test-Case ($ffmpeg.Contains("grep -qxF 'License: GPL version 2 or later' configure.log")) 'ffmpeg: the build stops unless FFmpeg is GPL version 2 or later (never GPL-3.0)'
Test-Case ($ffmpeg.Contains('die "FFmpeg left out the $encoder encoder"')) 'ffmpeg: the build stops when an encoder was left out'
Test-Case ($ffmpeg.Contains('src/COPYING.GPLv2') -and $ffmpeg.Contains('x264-COPYING.txt')) 'ffmpeg: the GPL and x264 licences are staged with the notices'
$gpuCmake = Read-Source 'android\native\gpu.cmake'
Test-Case ($gpuCmake.Contains('foreach (lib avformat avcodec swscale swresample avutil x264)') -and $gpuCmake.Contains('target_link_libraries(sos_gpu_android PRIVATE mediandk android m)')) 'ffmpeg: libsos_android.so links the static x264 after libavcodec and the NDK media library'
$codec = Read-Source 'gpu\shim\dcp_stream_codec.cpp'
$androidEncoders = [regex]::Match($codec, '#elif defined\(__ANDROID__\)\s*\n(?s:.*?)#else').Value
Test-Case ($androidEncoders.IndexOf('"h264_mediacodec"') -ge 0 -and $androidEncoders.IndexOf('"h264_mediacodec"') -lt $androidEncoders.IndexOf('"libx264"')) 'encoders: Android tries MediaCodec before x264'
Test-Case ($codec.Contains('SetOption(context, "ndk_codec", "1");') -and $codec.Contains('context->gop_size = context->framerate.num;')) 'encoders: MediaCodec uses the NDK codec with one key frame a second'
Test-Case ($codec.Contains('output_wait_ms = name == "h264_mediacodec" ? 1000.0 / fps : 0.0;')) 'encoders: a frame waits up to one frame interval for MediaCodec output (the proof does not reject it)'
Test-Case ($codec.Contains('if (parameter_sets.empty() && HasNal(encoded.data, 7)) parameter_sets = ParameterSets(encoded.data);')) 'encoders: SPS and PPS handed over once are repeated on later key frames'
$overlay = Read-Source 'gpu\shim\dcp_overlay_generic.cpp'
Test-Case ($overlay.Contains('if (DcpStreamCodec::EncoderCandidates().empty()) {')) 'host: hosting is still refused only by a build without any encoder'
Test-Case ($ffmpeg.Contains('must not contain the repository')) 'ffmpeg: work and prefix folders may not contain the repository'
$hostPick = $ffmpeg.IndexOf('host_cc=$(command -v /clang64/bin/clang || command -v clang || command -v gcc)')
Test-Case ($hostPick -ge 0 -and $hostPick -lt $ffmpeg.IndexOf('export PATH=$bin:$PATH') -and $ffmpeg.Contains('--host-cc="$host_cc"')) 'ffmpeg: configure gets a host compiler chosen before the NDK is on PATH (MSYS2 has no gcc)'
Test-Case ($ffmpeg.Contains('ENCODER 1" config_components.h') -and $ffmpeg -notmatch 'ENCODER 1" config\.h') 'ffmpeg: the encoder check reads config_components.h, where FFmpeg defines its components'
Test-Case ((Read-Source 'tools\build-android.ps1').Contains("Join-Path `$toolchainRoot 'clang64\bin\clang.exe'")) 'ffmpeg: -Gpu requires the CLANG64 clang before building anything'
$policy = Read-Source 'android\native\vulkan_driver_policy.h'
Test-Case ($policy.Contains('{"MALI-", "IMMORTALIS-", "PANVK-"}')) 'driver policy: a PanVK device name (JimVulkan "PanVK-G715 MC11") still names the Mali model'

$unincluded = @(Get-ChildItem -LiteralPath (Join-Path $root 'src'), (Join-Path $root 'launcher') -File -Recurse | Where-Object { $_.Extension -in '.c', '.cpp' } | Where-Object {
        $text = [IO.File]::ReadAllText($_.FullName)
        $text -match '\bSOS_GUEST_(ARG|CALL_INTS)\b|\bsos_guest::' -and $text -notmatch '#include "(sos_guest_call|runtime_cheats_abi)\.h"'
    })
Test-Case ($unincluded.Count -eq 0) "guest ABI: every source making guest calls includes sos_guest_call.h $(@($unincluded | ForEach-Object { $_.Name }) -join ' ')"
Test-Case ($topCmake -match 'set\(SOS_RUNTIME_SOURCES\s+src/guest_cpu_native\.c') 'guest ABI: the desktop runtime links the native guest CPU backend it calls'
$thread = Read-Source 'src\runtime_thread.c'
Test-Case ($thread -notmatch '(?m)^\s*dtors\(\);|old->routine\(old->argument\)' -and $thread.Contains('guest_call((uintptr_t)dtors,NULL,0);') -and
    $thread.Contains('guest_call((uintptr_t)old->routine,&argument,1);')) 'guest ABI: thread destructors and pthread cleanup routines are guest code, never called directly'
Test-Case ($boot.Contains('if (n == 0) n = describe_host_branch_to_guest(context, out, size, n);') -and
    $boot.Contains('runtime_signal_describe_guest_address(pc, out, size, n)') -and $boot.Contains('uc->uc_mcontext.regs[30]')) 'guest ABI: a fault whose ARM64 PC is guest code names the guest module and offset and the host caller'
# FEX pops its call-return stack on every guest ret; each entry from the host ends with an unmatched one.
$fex = Read-Source 'src\guest_cpu_fex.cpp'
Test-Case ($fex -match 'mmap\(nullptr, kCallRetSize \+ 2 \* kCallRetGuard, PROT_NONE' -and $fex -match 'mprotect\(stack, kCallRetSize, PROT_READ \| PROT_WRITE\)' -and
    $fex -notmatch 'mmap\([^;]*CALLRET_STACK_SIZE, PROT_READ') 'FEX: the call-return stack has a PROT_NONE guard page on each side, as FEX''s own frontends map it'
Test-Case ($fex -match '(?s)sig == SIGSEGV && InCallRetGuard\(t, reinterpret_cast<uintptr_t>\(info->si_addr\)\) &&\s*g_context->IsAddressInCodeBuffer\(t\.fex, pc\) && IsCallRetAccess\(\*reinterpret_cast<const uint32_t\*>\(pc\)\)\) \{\s*context->uc_mcontext\.regs\[kCallRetSpRegister\] = CallRetHome\(t\);\s*g_callret_recentred\.fetch_add\(1, std::memory_order_relaxed\);\s*return 1;' -and
    $fex.Contains('return (instruction & 0xfc000000u) == 0xa8000000u && ((instruction >> 5) & 31u) == kCallRetSpRegister;') -and
    $fex.Contains('constexpr int kCallRetSpRegister = 25;') -and $jni -match 'OnFault\(int sig, siginfo_t\* info, void\* context\) \{\s*if \(guest_cpu_signal\(sig, info, context\)\) return;') 'FEX: only a JIT LDP/STP through x25 into a guard page of the call-return stack re-centres it (counted), before the fatal handler runs'
Test-Case ($fex -match '(?s)uint64_t CallOutermost\(.*?state\.callret_sp = PushEmptyCallRet\(CallRetHome\(t\)\);.*?ExecuteThread.*?if \(NoteGuestStop\(t, rsp \+ 8\) && !t\.left_early && state\.callret_sp != CallRetHome\(t\)\)\s*g_callret_unbalanced' -and
    $fex -match '(?s)uint64_t PushEmptyCallRet\(uint64_t callret_sp\) \{\s*const uint64_t top = callret_sp - 16;\s*std::memset\(reinterpret_cast<void\*>\(top\), 0, 16\);' -and
    $fex -match '(?s)saved_callret_sp = state\.callret_sp;.*?HandleCallback\(t\.fex, entry\);.*?if \(state\.callret_sp != saved_callret_sp\) g_callret_unbalanced.*?state\.callret_sp = saved_callret_sp;') 'FEX: an outermost entry pushes the empty entry its final ret pops (as FEX''s ExecuteJITCallback does), so a balanced call ends at home; nested entries are restored; imbalances are counted'
Test-Case ($fex -match '(?s)if \(t\.fex\) \{.{0,160}std::erase\(g_threads, t\.fex\);\s*\}\s*g_context->DestroyThread\(t\.fex\);\s*g_contexts_destroyed\.fetch_add' -and $fex -match 'g_contexts_created\.fetch_add\(1' -and
    $fex -match '(?s)void guest_cpu_stats\(GuestCpuStats\* out\)') 'FEX: an ending thread leaves the invalidation list before its context is destroyed, and both are counted'
Test-Case ($fex -match '(?s)if \(!t\.callret && !\(t\.callret = MapCallRetStack\(\)\)\) return false;\s*t\.fex = g_context->CreateThread') 'FEX: no FEX thread runs without its call-return stack'
$avThread = Read-Source 'gpu\shadps4\core\libraries\avplayer\avplayer_thread.h'
Test-Case ($avThread -match '(?s)~HostAttachment\(\) \{\s*runtime_thread_detach_host\(\);' -and $avThread.Contains('HostAttachment attachment("AvPlayer");') -and
    $avThread -notmatch 'runtime_thread_attach_host\("AvPlayer"\);' -and
    $thread -match '(?s)void runtime_thread_detach_host\(void\) \{\s*GuestThread \*t=current;\s*if \(!t \|\| t->transient!=1\) return;\s*release_guest_state\(t\);\s*current=NULL;' -and
    ([regex]::Matches($thread, 'release_guest_state\(t\);')).Count -eq 2) 'lifetime: AvPlayer workers release their guest TLS and FEX state when they end, through the same release as guest threads'
$demux = Read-Source 'gpu\shadps4\core\libraries\avplayer\avplayer_source.cpp'
Test-Case ($demux -notmatch 'avio_seek\(m_avformat_context->pb, 0' -and $demux -match 'm_is_looping && packets_since_start != 0 && SeekToStart\(\)') 'AvPlayer: a loop seeks through the demuxer index and a pass that read nothing ends the source'
$streamerSource = Read-Source 'gpu\shadps4\core\libraries\avplayer\avplayer_file_streamer.cpp'
$tuning = Read-Source 'gpu\shadps4\core\libraries\avplayer\avplayer_tuning.h'
Test-Case ($tuning.Contains('constexpr std::uint32_t kAvioBufferSize = 64 * 1024;') -and $streamerSource.Contains('avio_alloc_context(avio_buffer, kAvioBufferSize,') -and
    $streamerSource -match '(?s)av_freep\(&m_avio_context->buffer\);\s*avio_context_free\(&m_avio_context\);' -and
    $demux -match '(?s)thread_count = VideoDecoderThreads\(\s*std::thread::hardware_concurrency\(\),.*?avcodec_open2\(m_video_codec_context' -and
    $demux -match '(?s)m_demux_space_cv\.WaitFor\(stop, milliseconds\(50\)' -and $demux -notmatch 'sleep_for\(milliseconds\(5\)\)' -and
    $demux -match '(?s)if \(!ConvertVideoFrame\(\*up_frame, buffer\.value\(\)\)\)' -and $demux -notmatch 'av_frame_get_buffer') 'AvPlayer on Android: 64 KiB AVIO buffer freed with its context, decoder threads set before the codec opens, the demuxer waits on packet consumption instead of polling, frames convert straight into the guest buffer'


# Lines of a source file that are compiled for other hosts too (not inside #if/#elif defined(__x86_64__) or SIGNAL_NATIVE_GUEST).
function Get-UnguardedLines([string]$Text, [string]$Pattern) {
    $stack = [Collections.Generic.List[bool]]::new()
    $out = @()
    $number = 0
    foreach ($line in ($Text -split "`r?`n")) {
        ++$number
        $directive = $line.Trim()
        if ($directive -match '^#\s*if') { $stack.Add($directive -match 'defined\(__x86_64__\)|SIGNAL_NATIVE_GUEST' -and $directive -notmatch '!\s*defined\(__x86_64__\)|#\s*ifndef') }
        elseif ($directive -match '^#\s*elif' -and $stack.Count) { $stack[$stack.Count - 1] = $directive -match 'defined\(__x86_64__\)|SIGNAL_NATIVE_GUEST' }
        elseif ($directive -match '^#\s*else' -and $stack.Count) { $stack[$stack.Count - 1] = $false }
        elseif ($directive -match '^#\s*endif' -and $stack.Count) { $stack.RemoveAt($stack.Count - 1) }
        elseif ($line -match $Pattern -and -not $stack.Contains($true)) { $out += $number }
    }
    return $out
}
$signal = Read-Source 'src\runtime_signal.c'
$loader = Read-Source 'src\loader.c'
$signalHost = @(Get-UnguardedLines $signal 'gregs|REG_[A-Z0-9]+\]')
$loaderHost = @(Get-UnguardedLines $loader 'gregs|REG_[A-Z0-9]+\]')
Test-Case ($signalHost.Count -eq 0 -and $loaderHost.Count -eq 0) "signals: x86-64 ucontext registers are read only on x86-64 hosts$(if ($signalHost.Count + $loaderHost.Count) { ' (runtime_signal.c ' + ($signalHost -join ',') + '; loader.c ' + ($loaderHost -join ',') + ')' })"
Test-Case (@(Get-UnguardedLines "#if X`nint a;`n#else`nx = uc.gregs[REG_RIP];`n#endif" 'gregs').Count -eq 1 -and @(Get-UnguardedLines "#if defined(__x86_64__)`nx = uc.gregs[REG_RIP];`n#endif" 'gregs').Count -eq 0) 'signals: the x86-64 guard check finds an unguarded register read'
Test-Case ($signal.Contains('if (!guest_context_get(&g)) return;') -and $signal.Contains('guest_context_set(&g);') -and $signal.Contains('m->rip = g.rip;')) 'signals: on emulating hosts guest handlers see and may change the guest state of the delivering host call'
Test-Case ($signal.Contains("#if (defined(_WIN32) || defined(__x86_64__)) && !defined(SOS_GUEST_TEST_TRANSLATED)`n#define SIGNAL_NATIVE_GUEST`n#endif") -and
    ([regex]::Matches($signal, 'define SIGNAL_NATIVE_GUEST')).Count -eq 1) 'signals: only x86-64 hosts read the interrupted context as the guest''s'
Test-Case ($signal.Contains('if (!guest_cpu_interrupt(sig, uc_void, deliver_translated))') -and $signal.Contains('dispatch_pending(NULL, 0);') -and
    $fex.Contains('if (!guest_interrupt::AtCheck(t.interrupt, sig, machine.pc)) return 0;')) 'signals: a host interrupt inside translated code is delivered only at a check of the translator'
Test-Case (@(Get-UnguardedLines $loader 'static const char \*base_name\(').Count -eq 0) 'loader: base_name exists only where the x86-64 fault report uses it (no unused function on Android)'

$thread = Read-Source 'src\runtime_thread.c'
$guestFields = $thread.IndexOf('uint32_t guest_cancel_enable, guest_cancel_pending, guest_cancel_point, guest_cancel_async;')
Test-Case ($guestFields -gt 0 -and $thread.IndexOf('int exiting;') -gt $guestFields -and $thread.IndexOf('void *guest_stack;') -gt $guestFields -and
    $thread.Contains('_Static_assert(offsetof(GuestThread, guest_cancel_enable) == 0xd0,') -and $thread.Contains('_Static_assert(offsetof(GuestThread, exiting) == 0xe0,')) 'thread: host-only GuestThread fields follow the guest pthread fields at +0xd0..+0xdc'

$cache = Read-Source 'gpu\shadps4\video_core\cache_storage.cpp'
$storageEnd = $cache.IndexOf('} // namespace Storage')
$storage = $cache.Substring(0, [Math]::Max(0, $storageEnd))
$opened = ([regex]::Matches($storage, '(?m)^namespace(\s+\w+)?\s*\{')).Count
$closed = ([regex]::Matches($storage, '(?m)^\}\s*//\s*namespace\s*$')).Count
Test-Case ($storageEnd -gt 0 -and $opened -eq $closed + 1 -and $cache.LastIndexOf('DataBase::') -lt $storageEnd -and $cache.Contains('g_namespace')) "cache: every DataBase member is inside Storage and keeps its per-driver namespace ($opened opened, $closed closed)"

$rasterizer = Read-Source 'gpu\shadps4\video_core\renderer_vulkan\vk_rasterizer.cpp'
Test-Case ($rasterizer -notmatch '__rdtsc' -and $rasterizer.Contains('#include "dcp_cpu.h"') -and $rasterizer.Contains('DcpCpuTicks()')) 'timing: pipe statistics use the cross-platform cycle counter (cntvct_el0 on ARM64)'
$cpu = Read-Source 'gpu\shim\dcp_cpu.h'
Test-Case ($cpu.Contains('cntvct_el0') -and $cpu.Contains('__rdtsc')) 'timing: dcp_cpu.h has both host counters'

$textureHeader = Read-Source 'gpu\shadps4\video_core\texture_cache\texture_cache.h'
$texture = Read-Source 'gpu\shadps4\video_core\texture_cache\texture_cache.cpp'
$refresh = [regex]::Match($texture, '(?s)void TextureCache::RefreshImage\(.*?\n\}\r?\n').Value
Test-Case ($textureHeader -match 'void RefreshImage\(' -and $refresh -and $refresh -notmatch 'return (true|false);' -and $refresh -match '(?m)^\s+return;\s*$') 'texture cache: RefreshImage keeps its void contract and the compressed upload still ends early'

$dcpgpu = Read-Source 'gpu\shim\dcpgpu.cpp'
Test-Case (-not ($dcpgpu.Contains('Vulkan::Compat::') -or $dcpgpu.Contains('VulkanCompat::')) -or $dcpgpu.Contains('#include "video_core/renderer_vulkan/vk_compat_device.h"')) 'vulkan: dcpgpu.cpp includes the compatibility profile it reports'

$online = Read-Source 'src\runtime_online.h'
$onlineC = [regex]::Replace($online, '(?s)#ifdef __cplusplus.*?#endif', '')
Test-Case ($onlineC -notmatch '#include <c[a-z]+>|namespace|extern "C"|\bbool\b' -and $online.Contains('#include <stdint.h>')) 'C/C++: runtime_online.h is valid C outside its __cplusplus blocks (game_boot.c includes it)'

$aaudio = Read-Source 'android\native\aaudio_sink.c'
$audioOut = Read-Source 'src\runtime_audio.c'
Test-Case ((Test-Path -LiteralPath (Join-Path $root 'src\audio_frames.h')) -and $aaudio.Contains('#include "audio_frames.h"') -and $audioOut.Contains('audio_convert_frames(') -and $audioOut.Contains('audio_downmix_stereo(')) 'audio: AAudio and AudioOut share audio_frames.h'

$pkgHeader = Read-Source 'launcher\pkg_extract.h'
$launcherCmake = Read-Source 'launcher\CMakeLists.txt'
Test-Case ($pkgHeader.Contains('class InstallFileWriter') -and $pkgHeader.Contains('struct WriteChunkStats') -and $cmake.Contains('install_file_writer') -and $launcherCmake.Contains('install_file_writer.cpp')) 'installer: the direct file writer the storage benchmark measures is built on Android and desktop'

$onlineSocket = Read-Source 'src\online\websocket_posix.cpp'
$symbols = Read-Source 'android\native\openssl_symbols_android.cpp'
$taken = @([regex]::Matches($onlineSocket, 'take\(table\.(\w+), "(\w+)"\)') | ForEach-Object { $_.Groups[2].Value })
$missing = @($taken | Where-Object { -not $symbols.Contains("{`"$_`", Address(&$_)}") })
Test-Case ($taken.Count -ge 17 -and $missing.Count -eq 0 -and $cmake.Contains('openssl_symbols_android.cpp')) "online TLS: every libssl function the online client loads is in the Android table ($($taken.Count) functions$(if ($missing.Count) { ', missing ' + ($missing -join ' ') }))"
Test-Case ($onlineSocket.Contains('#include <netinet/in.h>') -and $onlineSocket.Contains('setsockopt(fd, IPPROTO_TCP, TCP_NODELAY')) 'online: TCP_NODELAY with the header that declares IPPROTO_TCP on bionic'
$netHeader = Read-Source 'src\net\websocket.h'
Test-Case ($netHeader.Contains('std::string system_ca_directory(') -and (Read-Source 'src\net\websocket.cpp').Contains('"/apex/com.android.conscrypt/cacerts"')) 'certificates: sos::net::system_ca_directory names the Android system CA directories'

# A picked document's /proc/self/fd/N cannot be reopened (EACCES on a real device): every reader takes the descriptor.
$installReaders = [ordered]@{
    'launcher\launcher.cpp' = @('InstallPackageDescriptor(descriptor, Utf8(source), roots, hooks)',
                                'AnalyzePick(std::make_shared<PickedDescriptor>(pick.fd), {}, 0, 0);',
                                'android::AnalyzePackage(descriptor->fd, {}, roots)',
                                'StartInstall("Selected package (Android picker)", offered_kind_, descriptor, descriptor->fd);')
    'launcher\game_install.cpp' = @('package.OpenDescriptor(fd, name)', 'InstallOpenedPackage(PathFromUtf8(name), package')
    'launcher\pkg_extract.cpp' = @('pread(fd, out, size, off_t(offset))', 'p.fd = dup(fd);', 'if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode))')
    'android\native\install_session.cpp' = @('package.OpenDescriptor(request.fd, request.name)',
                                             'InstallPackageDescriptor(request.fd, request.name, roots, hooks, builds)')
    'android\native\install_benchmark.cpp' = @('package.OpenDescriptor(request.fd, request.name)')
}
foreach ($file in $installReaders.Keys) {
    $text = Read-Source $file
    $absent = @($installReaders[$file] | Where-Object { -not $text.Contains($_) })
    Test-Case (-not $text.Contains('/proc/self/fd') -and -not $absent.Count) "picked package: $file reads the descriptor and never reopens /proc/self/fd$(if ($absent.Count) { ' (missing ' + ($absent -join '; ') + ')' })"
}
$installTests = Read-Source 'tests\install_tests.cpp'
Test-Case ($installTests.Contains('void TestDescriptors(const fs::path& temp, const std::string& source)') -and
    $installTests.Contains('by_path.fs.code == std::errc::permission_denied') -and
    $installTests.Contains("#ifndef _WIN32`n    TestDescriptors(g_sandbox, source);")) 'picked package: tests\install_tests.cpp installs from a descriptor whose path is unreadable (Linux run of tools\test_install.ps1)'

function Get-MethodBody([string]$Text, [string]$Signature) {
    [regex]::Match($Text, '(?s)' + [regex]::Escape($Signature) + '.*?\r?\n    }\r?\n').Value
}
# A picked source is only read until the player confirms a destination.
$launcherCpp = Read-Source 'launcher\launcher.cpp'
$pollPick = Get-MethodBody $launcherCpp 'void PollAndroidPick() {'
$readOnly = (Get-MethodBody $launcherCpp 'void AnalyzePick(') + (Get-MethodBody $launcherCpp 'void FinishAnalysis() {')
Test-Case ($pollPick.Contains('AnalyzePick(std::make_shared<PickedDescriptor>(pick.fd)') -and $pollPick.Contains('AnalyzePick(nullptr, pick.sfo') -and
    $readOnly.Contains('storage_->Offer(offer);') -and
    -not [regex]::IsMatch($readOnly, 'StartInstall\(|BeginInstall|CopyAndroidFolder\(Utf8|InstallPackage|InstallGame')) 'game storage: a picked source is only read until the player confirms'
$confirm = Get-MethodBody $launcherCpp 'void ConfirmOffer('
Test-Case ([regex]::IsMatch($confirm, '(?s)StorageDecision::kCancel\) \{.*?return;.*?!BeginInstallTarget\(volume_id\)\) \{\s*DropOffer\(\);\s*return;\s*\}.*?CopyAndroidFolder\(Utf8\(folder_root_\)\);\s*return;.*?StartInstall\(') -and
    [regex]::Matches($launcherCpp, 'CopyAndroidFolder\(Utf8\(').Count -eq 1) 'game storage: nothing is copied or installed before the destination is confirmed and accepted'
$beginTarget = Get-MethodBody $launcherCpp 'bool BeginInstallTarget('
$endTarget = Get-MethodBody $launcherCpp 'void EndInstallTarget('
Test-Case ([regex]::IsMatch($beginTarget, '(?s)android::storage::BeginInstall\(GameDir\(\), volumes, \*volume, error\);\s*if \(!target\) \{.*?return false;') -and
    [regex]::IsMatch($endTarget, '(?s)if \(installed && android::storage::CommitInstall\(.*?\} else \{.*?android::storage::AbortInstall\(') -and
    [regex]::Matches($launcherCpp, 'storage::CommitInstall\(').Count -eq 1 -and $launcherCpp.Contains('EndInstallTarget(outcome_ && outcome_->ok());') -and
    $launcherCpp.Contains('roots = InstallRoots()')) 'game storage: the destination is validated and becomes active only with a completed install'
$importer = Read-Source 'android\app\src\main\java\io\github\sonsofspartapc\GameImporter.java'
$folderImport = Get-MethodBody $importer 'String installFolder('
Test-Case ([regex]::IsMatch($folderImport, '(?s)File gameStorage = storageRoot\(\);\s*if \(gameStorage == null\) \{\s*return .*?privateChild\(gameStorage, TOOLS_SOURCE_COPY\)') -and
    $importer.Contains('NativeBridge.nativeGameStorageRoot(') -and
    (Read-Source 'android\native\install_session.cpp').Contains('const GameRoots roots = RootsOf(')) 'game storage: the recovery tools import on the active location or not at all'

function Get-UndefinedPageCalls([string]$Source) {
    $defined = @([regex]::Matches($Source, '(?m)^\s*(?:static\s+)?(?:void|bool|int)\s+(\w+)\(\s*(?:const\s+)?PageId\b') | ForEach-Object { $_.Groups[1].Value })
    ,@([regex]::Matches($Source, '(?<![\w.:>])([A-Za-z]\w*)\(\s*PageId::') | ForEach-Object { $_.Groups[1].Value } |
        Where-Object { $defined -notcontains $_ } | Sort-Object -Unique)
}
$syntheticSource = "void GoToPage(PageId page) {}`nvoid F() { GoToPage(PageId::kPlay); GoTo(PageId::kDisplay); x.Show(PageId::kPlay); }"
Test-Case (((Get-UndefinedPageCalls $syntheticSource) -join ',') -ceq 'GoTo') 'launcher navigation: a call to a page function that is not declared is found'
$undefinedPageCalls = Get-UndefinedPageCalls $launcherCpp
Test-Case (-not $undefinedPageCalls.Count -and $launcherCpp.Contains('GoToPage(PageId::kDisplay);')) "launcher navigation: every PageId call in launcher.cpp resolves to a declared function, including the Android-only code$(if ($undefinedPageCalls.Count) { ' (' + ($undefinedPageCalls -join ', ') + ')' })"

$powershellBlocks = (@([regex]::Matches((Read-Source 'docs\android\SIGNING.md'), '(?s)```powershell\n(.*?)```') | ForEach-Object { $_.Groups[1].Value }) -join "`n")
Test-Case ($powershellBlocks.Contains('keytool') -and -not [regex]::IsMatch($powershellBlocks, '(?m)^[^#\n]*\s-J-D|^[^#\n]*\s-\w+:env\b')) 'signing docs: PowerShell passes -J-D and -<option>:env arguments quoted, as it splits them at the dot and the colon otherwise'

if ($script:Failures) {
    Write-Output "FAIL  $($script:Failures) Android native contract check(s) failed"
    exit 1
}
Write-Output 'PASS  Android native contract tests'
exit 0
