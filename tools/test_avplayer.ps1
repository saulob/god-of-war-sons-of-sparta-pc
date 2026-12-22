# Headless AvPlayer tests: the worker thread wrapper, then libSceAvPlayer through its import table with a small clip
# generated for the run. No game, launcher, window or audio device is used. The API tests need the pinned FFmpeg
# (tools\build.ps1 builds it into cache\deps\ffmpeg; DCP_FFMPEG_PREFIX overrides the folder) and are skipped without it.
# The API tests run twice: natively, and with SOS_GUEST_TEST_TRANSLATED, where every game callback must go through
# guest_call_full as on ARM64 (FEX) hosts; a copy of avplayer_impl.cpp that calls the open callback directly must fail,
# and so must a copy of avplayer_source.cpp whose loop seeks the byte stream to 0.
# -GuestCalls runs only that second build and its mutations (the android-avplayer group), -NativeOnly everything else.
[CmdletBinding()]
param([switch]$GuestCalls, [switch]$NativeOnly)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')

$temp = New-SosTestDirectory 'avplayer'
try {

$tc = Resolve-Toolchain 'auto'
$clang = Join-Path $tc.Bin 'clang++.exe'
$gpu = Join-Path $root 'gpu'
$common = @('--target=x86_64-w64-mingw32', '-std=gnu++23', '-Wall', '-Wextra')
$result = 0

function Invoke-Compile([string[]]$Arguments) {
    & $clang @Arguments
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the AvPlayer test' }
}

$env:PATH = "$($tc.Bin);$env:PATH"
if (-not $GuestCalls) {
    $threadExe = Join-Path $temp 'thread_tests.exe'
    Invoke-Compile ($common + @('-Werror', '-I', (Join-Path $gpu 'shadps4'), (Join-Path $PSScriptRoot 'avplayer_thread_tests.cpp'), '-pthread', '-o', $threadExe))
    Write-Host 'AvPlayer worker threads'
    & $threadExe
    if ($LASTEXITCODE -ne 0) { $result = 1 }
}

$prefix = if ($env:DCP_FFMPEG_PREFIX) { $env:DCP_FFMPEG_PREFIX } else { Get-FFmpegPrefix }
if (-not (Test-Path -LiteralPath (Join-Path $prefix 'lib\pkgconfig\libavformat.pc'))) {
    Write-Host "  [skip] the pinned FFmpeg is not built yet ($prefix): run tools\build.ps1 once; the API tests were skipped"
} else {
    $media = Join-Path $temp 'media'
    New-Item -ItemType Directory -Force -Path $media | Out-Null
    $generator = Join-Path $tc.Bin 'ffmpeg.exe'
    $env:AVPLAYER_TEST_MEDIA = $null
    if (Test-Path -LiteralPath $generator) {
        & $generator -hide_banner -loglevel error -y -f lavfi -i 'testsrc=size=128x96:rate=15' -f lavfi -i 'sine=frequency=440:sample_rate=48000' `
            -t 2 -c:v libx264 -pix_fmt yuv420p -g 15 -c:a aac -ac 1 -shortest (Join-Path $media 'tiny.mp4')
        $clip = $LASTEXITCODE -eq 0
        # Video only, exactly 30 frames with B-frames, so the decoder holds frames back until it is drained.
        & $generator -hide_banner -loglevel error -y -f lavfi -i 'testsrc=size=128x96:rate=15' -frames:v 30 -c:v libx264 `
            -pix_fmt yuv420p -g 15 -bf 2 (Join-Path $media 'video.mp4')
        $clip = $clip -and $LASTEXITCODE -eq 0
        # Width and height off the guest alignment: 192 pitch and 96 rows, the last row repeated.
        & $generator -hide_banner -loglevel error -y -f lavfi -i 'testsrc=size=136x90:rate=15' -frames:v 15 -c:v libx264 `
            -pix_fmt yuv420p -g 15 (Join-Path $media 'odd.mp4')
        $clip = $clip -and $LASTEXITCODE -eq 0
        # Larger than FFmpeg's probe buffer, as the game's videos are: a seek to byte 0 is not served from the buffer.
        $long = Join-Path $media 'long.mp4'
        & $generator -hide_banner -loglevel error -y -f lavfi -i 'testsrc2=size=640x360:rate=30,noise=alls=40:allf=t' `
            -f lavfi -i 'sine=frequency=440:sample_rate=48000' -t 3 -c:v libx264 -preset ultrafast -b:v 12M -maxrate 12M `
            -bufsize 12M -pix_fmt yuv420p -g 30 -c:a aac -ac 1 -shortest $long
        $clip = $clip -and $LASTEXITCODE -eq 0
        # The intro's shape: 60 fps with AAC, 480 frames, long enough for the demuxer to run seconds ahead.
        & $generator -hide_banner -loglevel error -y -f lavfi -i 'testsrc=size=128x96:rate=60' -f lavfi -i 'sine=frequency=440:sample_rate=48000' `
            -t 8 -c:v libx264 -pix_fmt yuv420p -g 60 -c:a aac -ac 1 (Join-Path $media 'queue.mp4')
        if ($clip -and $LASTEXITCODE -eq 0 -and (Get-Item -LiteralPath $long).Length -lt 2MB) {
            Write-Host "  [fail] long.mp4 is $((Get-Item -LiteralPath $long).Length) bytes, under the 2 MiB the loop test needs"
            $result = 1
        }
        if ($clip -and $LASTEXITCODE -eq 0) { $env:AVPLAYER_TEST_MEDIA = $media }
    }
    if (-not $env:AVPLAYER_TEST_MEDIA) { Write-Host '  [warn] no ffmpeg.exe to generate the test clip: only the media-free API tests run' }

    $avplayer = Join-Path $gpu 'shadps4\core\libraries\avplayer'
    $support = @(
        (Join-Path $gpu 'shadps4\core\libraries\videodec\video_utils.cpp'),
        (Join-Path $gpu 'shim\common\logging\log.cpp'), (Join-Path $gpu 'shim\common\assert.cpp'), (Join-Path $gpu 'shim\common\device_lost.cpp'),
        (Join-Path $gpu 'shim\common\gpu_trace.cpp'),
        (Join-Path $gpu 'shadps4\common\thread.cpp'), (Join-Path $gpu 'shadps4\common\error.cpp'), (Join-Path $gpu 'shadps4\common\string_util.cpp'))
    # One object per source and set of defines; $Replace maps a player source file name to the copy built in its place, which is
    # the only one compiled again.
    $apiFlags = $common + @('-O1', '-w', '-D_WIN32_WINNT=0x0A00', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN', '-DBOOST_ASIO_STANDALONE', '-DNDEBUG',
        '-include', (Join-Path $gpu 'shim\dcp_win_compat.h'),
        '-I', (Join-Path $gpu 'shim'), '-I', (Join-Path $gpu 'shadps4'), '-I', (Join-Path $root 'src'),
        '-I', (Join-Path $gpu 'third_party\magic_enum\include'), '-I', (Join-Path $gpu 'third_party\magic_enum\include\magic_enum'),
        '-I', (Join-Path $prefix 'include'))
    function Build-ApiTest([string]$Exe, [string[]]$Defines, [hashtable]$Replace = @{}) {
        $objects = Join-Path $temp ('objects_' + (($Defines -join '') -replace '\W', ''))
        $null = New-Item -ItemType Directory -Force -Path $objects
        $inputs = @()
        $compiles = @()
        foreach ($source in @(Join-Path $PSScriptRoot 'avplayer_tests.cpp') + @(Get-ChildItem -LiteralPath $avplayer -Filter '*.cpp' | ForEach-Object FullName) + $support) {
            $name = Split-Path $source -Leaf
            $object = Join-Path $objects "$name.o"
            if ($Replace.ContainsKey($name)) { $source = $Replace[$name]; $object = "$Exe.$name.o" }
            if (-not (Test-Path -LiteralPath $object)) {
                $compiles += @{ Exe = $clang; What = $name; Arguments = @($apiFlags + $Defines + @('-c', $source, '-o', $object)) }
            }
            $inputs += $object
        }
        foreach ($problem in @(Invoke-CompilerJobs $compiles 2)) { Write-Host "  [fail] $problem" }
        & $clang @($common + $inputs + @('-L', (Join-Path $prefix 'lib'), '-lavformat', '-lavcodec', '-lavutil', '-lswscale', '-lswresample', '-lfmt',
            '-pthread', '-lntdll', '-o', $Exe))
    }
    $env:PATH = "$(Join-Path $prefix 'bin');$env:PATH"

    if (-not $GuestCalls) {
        $apiExe = Join-Path $temp 'avplayer_tests.exe'
        Build-ApiTest $apiExe @()
        if ($LASTEXITCODE -ne 0) { throw 'could not compile the AvPlayer test' }
        Write-Host 'libSceAvPlayer'
        & $apiExe
        if ($LASTEXITCODE -ne 0) { $result = 1 }
    }

    if (-not $NativeOnly) {
        $translated = @('-DSOS_GUEST_TEST_TRANSLATED')
        $guestExe = Join-Path $temp 'avplayer_guest_call_tests.exe'
        Build-ApiTest $guestExe $translated
        if ($LASTEXITCODE -ne 0) { throw 'could not compile the AvPlayer guest call test' }
        Write-Host 'libSceAvPlayer with game callbacks run as guest code (ARM64 guest CPU path)'
        $run = Invoke-TimedProgram $guestExe 200
        Write-Host $run.Text
        if ($run.Code -ne 0) { $result = 1 }

        if (-not $env:AVPLAYER_TEST_MEDIA) {
            Write-Host '  [warn] without a test clip the game callbacks are never reached: the direct call mutation was not run'
            if ($GuestCalls) { $result = 1 }
        } else {
            $mutations = @(
                @{ File = 'avplayer_impl.cpp'; What = 'the open callback called directly as host code'; Expect = 'DIRECT GAME CALL'; Code = 3
                   Old = 'return CallGame(open, ptr, filename);'; New = 'return open(ptr, filename);' }
                @{ File = 'avplayer_source.cpp'; What = 'the loop seeks the byte stream to 0'; Expect = '[fail] the clip loops twice'
                   Old = '    bool seeked = true;'; New = "    avio_seek(m_avformat_context->pb, 0, SEEK_SET);`n    bool seeked = true;" }
                @{ File = 'avplayer_file_streamer.cpp'; What = 'a 4 KiB AVIO buffer'; Expect = '[fail] the whole clip takes'
                   Old = 'avio_alloc_context(avio_buffer, kAvioBufferSize,'; New = 'avio_alloc_context(avio_buffer, 4096,' }
                @{ File = 'avplayer_source.cpp'; What = 'the chroma padding rows are not repeated'; Expect = '[fail] odd.mp4:'
                   Old = '    RepeatLastRow(chroma, pitch,'; New = '    if (false) RepeatLastRow(chroma, pitch,' }
                @{ File = 'avplayer_source.cpp'; What = 'the shown buffer goes back to the decoder as soon as the game takes the next frame'; Expect = "[fail] the previous frame's buffer is not decoded into"
                   Old = '        HoldShownBuffer(std::move(m_current_video_frame->buffer));'; New = "        m_video_buffers.Push(std::move(m_current_video_frame->buffer));`n        m_video_buffers_cv.Notify();" }
                @{ File = 'avplayer_source.cpp'; What = 'the demuxer queues video packets without a limit while audio drains'; Expect = '[fail] with video held at its first frame audio stops'
                   Old = '    return video >= kMaxVideoPackets ||'; New = '    return false ||' }
                @{ File = 'avplayer_state.cpp'; What = 'Resume returns a Pause taken from Buffering to Buffering'; Expect = '[fail] Resume after a Pause taken from Buffering succeeds'
                   Old = 'state = m_previous_state == AvState::Buffering ? AvState::Play : m_previous_state.load();'; New = 'state = m_previous_state.load();' }
            )
            $index = 0
            foreach ($m in $mutations) {
                $index++
                $m.Exe = Join-Path $temp "avplayer_mutant_$index.exe"
                $copy = Copy-ToWorkspace $temp (Join-Path $avplayer $m.File) "mutation\$index\$($m.File)"
                Edit-WorkspaceText $copy $m.Old $m.New
                Build-ApiTest $m.Exe $translated @{ $m.File = $copy }
                if ($LASTEXITCODE -ne 0) { throw "could not compile the AvPlayer mutation '$($m.What)'" }
            }
            $runs = @(Invoke-TimedPrograms @($mutations | ForEach-Object { $_.Exe }) 200)
            for ($i = 0; $i -lt $mutations.Count; $i++) {
                $m = $mutations[$i]
                $failed = if ($m.ContainsKey('Code')) { $runs[$i].Code -eq $m.Code } else { $runs[$i].Code -ne 0 }
                if ($failed -and $runs[$i].Text.Contains($m.Expect)) { Write-Host "  mutation detected: $($m.What)" }
                else {
                    Write-Host "  [fail] mutation '$($m.What)' was not detected (exit $($runs[$i].Code))"
                    $result = 1
                }
            }
        }
    }
}
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories -ClearReadOnly
}
if ($GuestCalls) { exit $result }

Write-Host 'Decoded NV12 frame copy'
& (Join-Path $PSScriptRoot 'test_video_frame.ps1')
if ($LASTEXITCODE -ne 0) { $result = 1 }

$python = Get-Command python -ErrorAction SilentlyContinue
if ($python) {
    & $python.Source (Join-Path $root 'scripts\avplayer_check.py')
    if ($LASTEXITCODE -ne 0) { $result = 1 }
} else {
    Write-Host '  [warn] python is not installed; the AvPlayer import coverage check was skipped'
}
exit $result
