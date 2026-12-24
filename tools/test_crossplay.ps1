# Crossplay between Windows, Linux and Android, host and guest, on the real online runtimes: tests/crossplay builds the game
# process's online side (session, sealed channel, H.264 stream, pads, Leaderboards) and the launcher's online settings from the
# production sources for this PC, WSL (UbuntuBuild) and ARM64, and runs them as simultaneous processes against the lobby server
# of server/lobby on this computer. The Android side runs through adb shell: nothing is installed and no Activity, launcher,
# game, window or audio device is started. This proves the network integration, not the gameplay.
# Mutated Android copies that cannot be online, host or join must then be rejected.
#   CROSSPLAY|area|case|PASS, FAIL or BLOCKED|detail
[CmdletBinding()]
param([string[]]$Only = @(), [string]$AndroidFFmpeg = '', [string[]]$Platforms = @('windows', 'linux', 'android'), [string]$Serial = $env:ANDROID_SERIAL, [switch]$BuildOnly,
    [switch]$NoMutations, [switch]$RequireAll)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')
. (Join-Path $PSScriptRoot '_android_adb.ps1')
. (Join-Path $PSScriptRoot '_android_logs.ps1')
$root = $script:RepoRoot
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$Platforms = @($Platforms | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$AdbTimeoutSeconds = 60
$runSeconds = 420
$version = [regex]::Match([IO.File]::ReadAllText((Join-Path $root 'CMakeLists.txt')), 'project\(sons_of_sparta_pc VERSION (\d+\.\d+\.\d+)').Groups[1].Value

# ---- the programs --------------------------------------------------------------------------------------------------------

$online = @(Get-ChildItem -LiteralPath (Join-Path $root 'src\online') -Filter '*.cpp' | ForEach-Object { "src/online/$($_.Name)" })
$peer = @('tests/crossplay/crossplay_peer.cpp', 'src/pit_telemetry_sender.cpp', 'src/pit_history.cpp', 'src/pit_telemetry_service.cpp', 'src/peer_channel.cpp',
    'src/net/json.cpp', 'gpu/shim/dcp_stream.cpp', 'gpu/shim/dcp_stream_codec.cpp', 'src/runtime_users.c', 'src/pit_telemetry.c') + $online
$codec = @('tests/stream_codec_tests.cpp', 'gpu/shim/dcp_stream_codec.cpp', 'src/online/stream_protocol.cpp')
$launcher = @('tests/crossplay/crossplay_launcher.cpp', 'launcher/online_settings.cpp', 'launcher/online_view.cpp', 'launcher/settings.cpp', 'launcher/options.cpp',
    'launcher/game_process.cpp', 'launcher/game_files.cpp', 'launcher/game_profile.cpp', 'launcher/resolution.cpp', 'launcher/save_integrity.cpp',
    'launcher/save_lineage.cpp', 'launcher/localization/ui_text.cpp', 'third_party/trg-launcher/src/settings.cpp', 'third_party/trg-launcher/src/platform.cpp',
    'src/net/json.cpp', 'src/sos_keys.c', 'src/sos_hermes_unlock.c', 'src/sos_pit_unlock.c', 'launcher/controller_prompts.c') + $online

function Get-Sources([string]$Platform, [string[]]$Sources, [bool]$Pads) {
    $own = switch ($Platform) {
        'windows' { @('launcher/crypto_win.cpp') + $(if ($Pads) { 'tests/crossplay/crossplay_pad_desktop.cpp' }) }
        'linux' { @('launcher/crypto_openssl.cpp') + $(if ($Pads) { 'tests/crossplay/crossplay_pad_desktop.cpp' }) }
        'android' { @('launcher/crypto_openssl.cpp', 'android/native/openssl_symbols_android.cpp', 'src/net/websocket.cpp') + $(if ($Pads) { 'tests/crossplay/crossplay_pad_android.c', 'android/native/dcp_pad_owner.c', 'android/native/dcp_pad_assign.c', 'android/native/dcp_touchscreen.c' } else { 'android/native/gpu_sdl_android.cpp' }) }
    }
    $foreign = if ($Platform -eq 'windows') { 'src/online/websocket_posix.cpp' } else { 'src/online/websocket_win.cpp' }
    return @(@($Sources | Where-Object { $_ -ne $foreign }) + $own)
}

$includes = @('src', 'launcher', 'gpu/shim', 'android/native', 'third_party/trg-launcher/include')
$common = @('-O2', '-Wall', '-Wextra', '-Werror', '-ffunction-sections', '-fdata-sections', '-pthread', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN')

# A program for this PC or the device; $Replaced maps a source to its mutated copy.
function Build-Program($Kit, [string[]]$Sources, [string]$Exe, [string[]]$Libraries, [hashtable]$Replaced = @{}, [string]$Overlay = '') {
    $flags = @($Kit.Flags) + $common + @((Get-StringDefine 'SOS_PORT_VERSION' $version))
    if ($Overlay) { $flags += @('-iquote', (Join-Path $Overlay 'launcher'), '-iquote', (Join-Path $Overlay 'src')) }
    $flags += @($includes | ForEach-Object { '-I'; Join-Path $root $_ }) + @($Kit.Includes | ForEach-Object { '-isystem'; $_ })
    $folder = Join-Path (Split-Path $Exe -Parent) ('c_' + [IO.Path]::GetFileNameWithoutExtension($Exe))
    New-Item -ItemType Directory -Force -Path $folder | Out-Null
    $objects = @()
    $cpp = @()
    foreach ($source in $Sources) {
        $path = if ($Replaced.ContainsKey($source)) { $Replaced[$source] } else { Join-Path $root $source }
        $c = $source -match '\.c$'
        $foreign = $source -match '^third_party/'
        if (-not $c -and -not $foreign) { $cpp += $path; continue }
        $object = Join-Path $folder (($source -replace '[\\/.]', '_') + '.o')
        $language = if ($c) { @('-std=gnu11') } else { @('-std=gnu++17', '-w') }
        if (-not (Invoke-ClangBuild $(if ($c) { $Kit.C } else { $Kit.Cxx }) ($flags + $language + @('-c', $path, '-o', $object)) @($work) | Select-Object -Last 1)) { throw "could not compile $source" }
        $objects += $object
    }
    if (-not (Invoke-ClangBuild $Kit.Cxx ($flags + @('-std=gnu++20') + $cpp + $objects + @($Kit.Link) + $Libraries + @('-o', $Exe)) @($work) | Select-Object -Last 1)) {
        throw "could not build $([IO.Path]::GetFileName($Exe))"
    }
}

function Get-WindowsKit {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $ffmpeg = Get-FFmpegPrefix
    if (-not (Test-Path -LiteralPath (Join-Path $ffmpeg 'lib'))) { return @{ Blocked = 'the pinned FFmpeg is not built (.\tools\build.ps1)' } }
    return @{ C = (Join-Path $tc.Bin 'clang.exe'); Cxx = (Join-Path $tc.Bin 'clang++.exe'); Flags = @('--target=x86_64-w64-mingw32', '-D_WIN32_WINNT=0x0A00')
        Includes = @(Join-Path $ffmpeg 'include'); Link = @('-Wl,--gc-sections', "-L$(Join-Path $ffmpeg 'lib')")
        Stream = @('-lavcodec', '-lavutil', '-lswscale'); Libraries = @('-lws2_32', '-lbcrypt', '-lwinhttp', '-lole32', '-lshell32', '-lcomdlg32')
        Runtime = @(Get-ChildItem -LiteralPath (Join-Path $ffmpeg 'bin') -Filter '*.dll' | ForEach-Object FullName) +
            @('libc++.dll', 'libunwind.dll', 'libwinpthread-1.dll', 'SDL3.dll' | ForEach-Object { Join-Path $tc.Bin $_ } | Where-Object { Test-Path -LiteralPath $_ }) }
}

function Get-AndroidKit {
    $sdk = Get-AndroidSdk
    $ndk = [regex]::Match([IO.File]::ReadAllText((Join-Path $root 'android\gradle.properties')), '(?m)^sos\.ndkVersion=(\S+)').Groups[1].Value
    $llvm = if ($sdk) { Join-Path $sdk "ndk\$ndk\toolchains\llvm\prebuilt\windows-x86_64" }
    if (-not $llvm -or -not (Test-Path -LiteralPath (Join-Path $llvm 'bin\clang.exe'))) { return @{ Blocked = "no Android NDK $ndk" } }
    $ffmpeg = if ($AndroidFFmpeg) { $AndroidFFmpeg } else { Join-Path $root 'build\android\ffmpeg\arm64-v8a' }
    $openssl = @(Get-ChildItem -LiteralPath (Join-Path $root 'build\android\openssl') -Directory -Filter 'arm64-v8a-*' -ErrorAction SilentlyContinue |
        Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'libssl.a') } | Sort-Object LastWriteTime -Descending | Select-Object -First 1)
    if (-not $openssl.Count -or -not (Test-Path -LiteralPath (Join-Path $ffmpeg 'lib\libavcodec.a'))) { return @{ Blocked = 'no ARM64 FFmpeg and OpenSSL (.\tools\build.ps1 -Android)' } }
    $stamp = Join-Path $ffmpeg 'sos-ffmpeg-android.txt'
    $recipe = 'script=' + (Get-FileHash -LiteralPath (Join-Path $root 'tools\build-ffmpeg-android.sh') -Algorithm SHA256).Hash.ToLowerInvariant()
    if (-not (Test-Path -LiteralPath $stamp) -or -not [IO.File]::ReadAllText($stamp).Contains($recipe)) {
        return @{ Blocked = 'the ARM64 FFmpeg is not the one tools\build-ffmpeg-android.sh makes now (.\tools\build.ps1 -Android builds it)' }
    }
    $openssl = $openssl[0].FullName
    return @{ C = (Join-Path $llvm 'bin\clang.exe'); Cxx = (Join-Path $llvm 'bin\clang++.exe')
        Flags = @('--target=aarch64-none-linux-android30', "--sysroot=$(Join-Path $llvm 'sysroot')"); Includes = @((Join-Path $ffmpeg 'include'), (Join-Path $openssl 'include'), (Join-Path $root 'build\android\gpu-deps\include'))
        Link = @('-Wl,-s', '-static-libstdc++', '-Wl,--gc-sections', '-Wl,-z,max-page-size=16384')
        Stream = @('avcodec', 'swscale', 'swresample', 'avutil', 'x264' | ForEach-Object { Join-Path $ffmpeg "lib\lib$_.a" }) + @('-lmediandk')
        Libraries = @((Join-Path $openssl 'libssl.a'), (Join-Path $openssl 'libcrypto.a'), '-landroid', '-llog', '-ldl', '-lm', '-lz') }
}

$linuxBuild = $script:WslCompilers + @'
set -e
repo="$1"; out="$2"; version="$3"
ffmpeg=
for prefix in "$repo/cache/deps/ffmpeg/$4/linux" "/var/lib/ubuntu-build/work/gow/release/cache/deps/ffmpeg/$4/linux"; do
    [ -f "$prefix/lib/libavcodec.so" ] && ffmpeg="$prefix" && break
done
[ -n "$ffmpeg" ] || { echo 'no FFmpeg'; exit 96; }
cd "$out"
mkdir -p obj tmp
export TMPDIR="$out/tmp" CC="$GCC" CXX="$GXX"
export FLAGS="-O2 -Wall -Wextra -Werror -ffunction-sections -fdata-sections -pthread -I$repo/src -I$repo/launcher -I$repo/gpu/shim -I$repo/third_party/trg-launcher/include -isystem $ffmpeg/include $(pkg-config --cflags openssl sdl3)"
export VERSION="$version" REPO="$repo"
cat peer.txt launcher.txt | sort -u | xargs -P 4 -I{} sh -c '
    object="obj/$(echo "{}" | tr "/." "__").o"
    case "{}" in
        *.c) $CC -std=gnu11 $FLAGS -c "$REPO/{}" -o "$object" ;;
        third_party/*) $CXX -std=gnu++17 $FLAGS -w -c "$REPO/{}" -o "$object" ;;
        *) $CXX -std=gnu++20 $FLAGS "-DSOS_PORT_VERSION=\"$VERSION\"" -c "$REPO/{}" -o "$object" ;;
    esac || { echo "could not compile {}"; exit 255; }' || exit 97
objects() { while read -r source; do printf 'obj/%s.o ' "$(echo "$source" | tr "/." "__")"; done < "$1"; }
$GXX -pthread $(objects peer.txt) -Wl,--gc-sections -L"$ffmpeg/lib" -Wl,-rpath,"$ffmpeg/lib" -Wl,-rpath-link,"$ffmpeg/lib" -lavcodec -lavutil -lswscale $(pkg-config --libs openssl) -ldl -o crossplay_peer || exit 97
$GXX -pthread $(objects launcher.txt) -Wl,--gc-sections $(pkg-config --libs openssl sdl3) -ldl -o crossplay_launcher || exit 97
'@

# ---- where they run --------------------------------------------------------------------------------------------------------

$linuxFolder = ''
function Assert-LinuxFolder { if ($linuxFolder -notmatch '^/tmp/sos_crossplay_[0-9a-f]{32}$') { throw "unsafe WSL folder: '$linuxFolder'" } }
function Invoke-Linux([string]$Command, [string[]]$Arguments = @()) {
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { return @(& wsl.exe -d UbuntuBuild -e sh -c $Command sh @Arguments 2>&1 | ForEach-Object { "$_" }) } finally { $ErrorActionPreference = $previous }
}

$remote = ''
function Assert-Remote { if ($remote -notmatch '^/data/local/tmp/sos_crossplay_[0-9a-f]{32}$') { throw "unsafe device folder: '$remote'" } }
function Invoke-Shell([string]$Command) {
    $run = Invoke-Adb @('shell', $Command)
    return [pscustomobject]@{ Code = $run.Code; Text = [Text.Encoding]::UTF8.GetString($run.Bytes).Trim(); Error = $run.Error }
}

function Find-Device {
    $script:Adb = Get-Adb
    if (-not $script:Adb) { return 'no adb (Android platform-tools)' }
    $script:DeviceSerial = ''
    $listing = Invoke-Adb @('devices', '-l')
    if ($listing.Code -ne 0) { return "adb devices failed: $($listing.Error)" }
    $choice = Select-AdbDevice @(ConvertFrom-AdbDevices ([Text.Encoding]::UTF8.GetString($listing.Bytes))) $Serial $false
    if (-not $choice.Device) { return $choice.Error }
    $script:DeviceSerial = $choice.Device.Serial
    $abi = (Invoke-Shell 'getprop ro.product.cpu.abi').Text
    $level = (Invoke-Shell 'getprop ro.build.version.sdk').Text
    if ($abi -ne 'arm64-v8a' -or [int]"0$level" -lt 30) { return "the device is $abi API $level, not arm64-v8a API 30 or later" }
    Write-Host "Device: $((Invoke-Shell 'getprop ro.product.model').Text), API $level"
    return ''
}

# ---- mutations: an Android build that lost part of online play ---------------------------------------------------------------

$mutations = @(
    @{ Name = 'the Android runtime ignores the saved Online Play'; Program = 'peer'; Role = 'guest'; Expect = 'the online runtime starts from the settings file'
        File = 'src/runtime_online.cpp'; Old = 'EnvBool("SOS_ONLINE", IniBool("online_enabled", false))'; New = 'EnvBool("SOS_ONLINE", false)' }
    @{ Name = 'PLAY locks Online Play in the Android launcher'; Program = 'launcher'; Role = 'guest'; Expect = 'Online Play is locked'
        File = 'launcher/online_settings.h'; Old = 'kGameInheritsEnvironment = false'; New = 'kGameInheritsEnvironment = true' }
    @{ Name = 'Android has no encoder to host with'; Program = 'peer'; Role = 'host'; Expect = "the guest watches the host's game"
        File = 'gpu/shim/dcp_stream_codec.cpp'; Old = "{`"h264_mediacodec`", AV_HWDEVICE_TYPE_NONE},`n    {`"libx264`", AV_HWDEVICE_TYPE_NONE}"; New = '{"none", AV_HWDEVICE_TYPE_NONE}' }
    @{ Name = 'an Android host starts its stream without a key frame'; Program = 'codec'; Role = 'host'; Expect = 'every produced unit decodes to a picture'
        File = 'gpu/shim/dcp_stream_codec.cpp'; Old = 'return std::string_view(backend.name) == "h264_mediacodec";'; New = 'return std::string_view(backend.name) == "none";' }
    @{ Name = 'Android never accepts an invitation'; Program = 'peer'; Role = 'guest'; Expect = "the guest watches the host's game"
        File = 'src/runtime_online.cpp'; Old = 'int runtime_online_accept_invite(const char *invite) {'; New = "int runtime_online_accept_invite(const char *invite) {`n    if (invite) return 0;" }
    @{ Name = "the Android guest's controls are not sent"; Program = 'peer'; Role = 'guest'; Expect = "the guest's buttons, stick and trigger reach the host's game"
        File = 'src/runtime_online.cpp'; Old = 'pad.buttons = state.buttons;'; New = 'pad.buttons = 0;' }
    @{ Name = 'Android announces another online build'; Program = 'peer'; Role = 'guest'; Expect = 'the same build is shown as incompatible'
        File = 'src/runtime_online.cpp'; Old = 'config.build = sos::online::kBuildNumber;'; New = 'config.build = sos::online::kBuildNumber + 1;' }
)

# ----------------------------------------------------------------------------------------------------------------------------

if (-not (Get-Command node -ErrorAction SilentlyContinue)) { Write-GroupSkipped 'Node.js is not installed; the local lobby server cannot run'; exit 0 }
$result = 1
$work = New-SosTestDirectory 'crossplay'
$machines = @{}
try {
    if ($Platforms -contains 'windows') {
        $kit = Get-WindowsKit
        if ($kit['Blocked']) { $machines.windows = @{ blocked = $kit['Blocked'] } } else {
            $folder = Join-Path $work 'windows'
            New-Item -ItemType Directory -Force -Path $folder | Out-Null
            Build-Program $kit (Get-Sources 'windows' $peer $true) (Join-Path $folder 'crossplay_peer.exe') ($kit.Stream + $kit.Libraries)
            Build-Program $kit (Get-Sources 'windows' $launcher $false) (Join-Path $folder 'crossplay_launcher.exe') ($kit.Libraries + @('-lSDL3'))
            $kit.Runtime | ForEach-Object { Copy-Item -LiteralPath $_ -Destination $folder }
            $machines.windows = @{ folder = $folder.Replace('\', '/') }
        }
    }
    $mutants = @()
    if ($Platforms -contains 'android') {
        $kit = Get-AndroidKit
        $blocked = if ($kit['Blocked']) { $kit['Blocked'] } elseif ($BuildOnly) { '' } else { Find-Device }
        if ($blocked) { $machines.android = @{ blocked = $blocked } } else {
            $folder = Join-Path $work 'android'
            New-Item -ItemType Directory -Force -Path $folder | Out-Null
            Build-Program $kit (Get-Sources 'android' $peer $true) (Join-Path $folder 'crossplay_peer') ($kit.Stream + $kit.Libraries)
            Build-Program $kit (Get-Sources 'android' $launcher $false) (Join-Path $folder 'crossplay_launcher') $kit.Libraries
            Build-Program $kit $codec (Join-Path $folder 'crossplay_codec') ($kit.Stream + $kit.Libraries)
            $programs = @('crossplay_peer', 'crossplay_launcher', 'crossplay_codec')
            if (-not $NoMutations) {
                foreach ($m in $mutations) {
                    $name = "mutant$($mutants.Count + 1)"
                    $overlay = Join-Path $work $name
                    $copy = Copy-ToWorkspace $overlay (Join-Path $root $m.File) $m.File
                    Edit-WorkspaceText $copy $m.Old $m.New
                    $replaced = @{ $m.File = $copy }
                    $sources = if ($m.Program -eq 'codec') { $codec } else { Get-Sources 'android' $(if ($m.Program -eq 'peer') { $peer } else { $launcher }) ($m.Program -eq 'peer') }
                    if ($m.File -eq 'src/runtime_online.cpp') {
                        foreach ($file in 'crossplay_peer.cpp', 'crossplay_pad.h') {
                            $replaced["tests/crossplay/$file"] = Copy-ToWorkspace $overlay (Join-Path $root "tests\crossplay\$file") "tests\crossplay\$file"
                        }
                    }
                    if ($m.File -match '\.h$') { foreach ($file in 'launcher/online_settings.cpp') { $replaced[$file] = Copy-ToWorkspace $overlay (Join-Path $root $file) $file } }
                    $libraries = if ($m.Program -eq 'launcher') { $kit.Libraries } else { $kit.Stream + $kit.Libraries }
                    Build-Program $kit $sources (Join-Path $folder $name) $libraries $replaced $overlay
                    $programs += $name
                    $mutants += @{ name = $m.Name; exe = $name; program = $m.Program; role = $m.Role; expect = $m.Expect }
                }
            }
            if ($BuildOnly) { $machines.android = @{ folder = '' } } else {
                $remote = '/data/local/tmp/sos_crossplay_' + [guid]::NewGuid().ToString('N')
                Assert-Remote
                if ((Invoke-Shell "mkdir $remote").Code -ne 0) { throw 'could not create the device folder' }
                foreach ($name in $programs) {
                    $push = Invoke-Adb @('push', (Join-Path $folder $name), "$remote/$name")
                    if ($push.Code -ne 0) { throw "could not copy $name to the device: $($push.Error)" }
                }
                [void](Invoke-Shell "chmod 700 $remote/*")
                $machines.android = @{ adb = $script:Adb; serial = $script:DeviceSerial; folder = $remote }
            }
        }
    }
    if ($Platforms -contains 'linux') {
        if (-not (Test-WslCompiler openssl, sdl3)) { $machines.linux = @{ blocked = 'no WSL UbuntuBuild with a C++ compiler, OpenSSL and SDL3' } } else {
            $linuxFolder = '/tmp/sos_crossplay_' + [guid]::NewGuid().ToString('N')
            Assert-LinuxFolder
            $lists = Join-Path $work 'linux'
            New-Item -ItemType Directory -Force -Path $lists | Out-Null
            $files = @{ 'peer.txt' = (Get-Sources 'linux' $peer $true) -join "`n"; 'launcher.txt' = (Get-Sources 'linux' $launcher $false) -join "`n"; 'build.sh' = $linuxBuild.Replace("`r`n", "`n") }
            foreach ($name in $files.Keys) { [IO.File]::WriteAllText((Join-Path $lists $name), $files[$name] + "`n") }
            $source, $repo = @($lists, $root | ForEach-Object { "$(Invoke-Linux 'wslpath -a "$1"' @($_.Replace('\', '/')))".Trim() })
            if ($source -notmatch '^/mnt/./.+/linux$' -or $repo -notmatch '^/.+') { throw "unexpected WSL paths: '$source', '$repo'" }
            $lines = Invoke-Linux 'mkdir "$2" && cp "$1"/build.sh "$1"/peer.txt "$1"/launcher.txt "$2"/ && exec timeout 300 sh "$2/build.sh" "$3" "$2" "$4" "$5"' @($source, $linuxFolder, $repo, $version, (Read-FFmpegPin).version)
            $code = $LASTEXITCODE
            if ($code -eq 96) { $machines.linux = @{ blocked = 'the pinned Linux FFmpeg is not built (tools/build.sh)' } }
            elseif ($code -ne 0) { $lines | Select-Object -Last 40 | ForEach-Object { Write-Host "  $_" }; throw 'the Linux programs do not build' }
            else { $machines.linux = @{ distro = 'UbuntuBuild'; folder = $linuxFolder; repo = $repo } }
        }
    }
    $built = @($machines.Keys | Where-Object { -not $machines[$_]['blocked'] })
    Write-Host "Built the crossplay programs: $($built -join ', ')$(if ($mutants.Count) { "; $($mutants.Count) mutated Android copies" })"
    if ($BuildOnly) { Write-GroupSkipped 'built only (-BuildOnly)'; $result = 0 }
    else {
        $config = Join-Path $work 'crossplay.json'
        [IO.File]::WriteAllText($config, (ConvertTo-Json -Depth 5 @{ work = $work.Replace('\', '/'); seconds = $runSeconds; machines = $machines; only = $Only; mutations = $mutants
                    builds = @('CUSA57767-1.00', 'CUSA57767-1.01') }))
        $output = New-Object System.Collections.Generic.List[string]
        & node (Join-Path $root 'tests\crossplay\crossplay.mjs') $config 2>&1 | ForEach-Object { $output.Add("$_"); Write-Host "$_" }
        $result = $LASTEXITCODE
        $blockedCases = @($output | Where-Object { $_ -match '^CROSSPLAY\|[^|]*\|[^|]*\|BLOCKED\|' })
        if (-not @($output | Where-Object { $_ -match '^CROSSPLAY\|[^|]*\|[^|]*\|PASS\|' }).Count -and $result -eq 0) {
            Write-GroupSkipped 'no crossplay case could run'
            if ($RequireAll) { $result = 1 }
        }
        elseif ($blockedCases.Count) {
            $reasons = @($blockedCases | ForEach-Object { ($_ -split '\|', 5)[4] } | Sort-Object -Unique) -join '; '
            Write-GroupSkipped "$($blockedCases.Count) of $(@($output | Where-Object { $_ -match '^CROSSPLAY\|' }).Count) crossplay cases were blocked ($reasons)"
            if ($RequireAll) { $result = 1 }
        }
    }
} finally {
    if ($linuxFolder) { Assert-LinuxFolder; [void](Invoke-Linux 'rm -rf -- "$1"' @($linuxFolder)) }
    if ($remote) { Assert-Remote; [void](Invoke-Shell "rm -rf $remote") }
    Remove-SosTestDirectory $work -AllowSubdirectories
}
exit $result
