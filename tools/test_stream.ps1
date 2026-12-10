# Headless checks of the host's game stream: protocol framing, reassembly, packet loss and key frame recovery, bounded
# queues, playout and A/V sync, audio mixing, rate control; then H.264 encoding and decoding of synthetic frames on the pinned
# FFmpeg with measured latency. No game, window, GPU or audio device is started.
# The last step, the engine test, is the real-time benchmark and needs an unloaded machine; -DeterministicOnly leaves it out.
[CmdletBinding()]
param([string]$FFmpegPrefix = '', [switch]$DeterministicOnly)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')

function Test-FFmpegPrefix([string]$Prefix) {
    $stamp = Join-Path $Prefix 'share\licenses\ffmpeg\dcp-build.stamp'
    if (-not (Test-Path -LiteralPath $stamp)) { return $false }
    $expected = (Get-ContentSha256 (Join-Path $root 'gpu\ffmpeg.txt')).ToLowerInvariant() + '-' +
        (Get-ContentSha256 (Join-Path $root 'tools\build-ffmpeg.sh')).ToLowerInvariant()
    return ((Get-Content -LiteralPath $stamp -Raw).Trim() -eq $expected)
}

function Invoke-Bounded([string]$Exe, [string[]]$Arguments, [int]$Seconds) {
    $info = New-Object Diagnostics.ProcessStartInfo
    $info.FileName = $Exe
    $info.Arguments = ($Arguments -join ' ')
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $process = [Diagnostics.Process]::Start($info)
    $out = $process.StandardOutput.ReadToEndAsync()
    $err = $process.StandardError.ReadToEndAsync()
    if (-not $process.WaitForExit($Seconds * 1000)) {
        try { $process.Kill() } catch { $null = $_ }
        throw "$([IO.Path]::GetFileName($Exe)) did not finish in $Seconds s"
    }
    $process.WaitForExit()
    return [pscustomobject]@{ Code = $process.ExitCode; Output = $out.Result; Error = $err.Result }
}

$temp = New-SosTestDirectory 'stream'
try {
    $toolchain = Resolve-Toolchain 'auto'
    $env:PATH = "$($toolchain.Bin);$env:PATH"
    $clangxx = Join-Path $toolchain.Bin 'clang++.exe'
    $src = Join-Path $root 'src'
    $shim = Join-Path $root 'gpu\shim'
    $flags = @('--target=x86_64-w64-mingw32', '-std=gnu++20', '-Wall', '-Wextra', '-Werror', '-O2', '-I', $src, '-I', $shim)

    $exe = Join-Path $temp 'stream_tests.exe'
    & $clangxx @flags (Get-StringDefine 'SOS_SOURCE_ROOT' $root.Replace('\', '/')) (Join-Path $root 'tests\stream_tests.cpp') (Join-Path $src 'online\stream_protocol.cpp') '-o' $exe
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the stream tests' }
    $run = Invoke-Bounded $exe @() 120
    $run.Output.TrimEnd() | Write-Host
    if ($run.Code -ne 0) { throw "the stream tests failed: $($run.Error)" }

    $launcher = Join-Path $root 'launcher'
    $channel = Join-Path $temp 'peer_channel_tests.exe'
    & $clangxx @flags '-I' $launcher (Join-Path $root 'tests\peer_channel_tests.cpp') (Join-Path $src 'peer_channel.cpp') (Join-Path $src 'online/random.cpp') `
        (Join-Path $launcher 'crypto_win.cpp') '-lbcrypt' '-o' $channel
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the peer channel tests' }
    $run = Invoke-Bounded $channel @() 60
    $run.Output.TrimEnd() | Write-Host
    if ($run.Code -ne 0) { throw "the peer channel tests failed: $($run.Error)" }

    $clang = Join-Path $toolchain.Bin 'clang.exe'
    $tap = Join-Path $temp 'audio_tap_tests.exe'
    & $clang '--target=x86_64-w64-mingw32' '-std=gnu11' '-Wall' '-Wextra' '-Werror' '-O1' '-D_WIN32_WINNT=0x0A00' '-I' $src `
        (Join-Path $root 'tests\audio_tap_tests.c') (Join-Path $src 'runtime_audio.c') '-lSDL3' '-lpthread' '-o' $tap
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the audio tap tests' }
    $run = Invoke-Bounded $tap @() 60
    $run.Output.TrimEnd() | Write-Host
    if ($run.Code -ne 0) { throw "the audio tap tests failed: $($run.Error)" }

    # Linux: VA-API must stay optional. The Linux suite (tests/linux_optional_stub_tests.sh) runs under tools/build.sh.
    $apprun = Get-Content -LiteralPath (Join-Path $root 'packaging/linux/AppRun') -Raw
    $package = Get-Content -LiteralPath (Join-Path $root 'tools/package-linux.sh') -Raw
    $buildSh = Get-Content -LiteralPath (Join-Path $root 'tools/build.sh') -Raw
    $optional = @(
        @{ Name = 'AppRun offers a stand-in per missing library'; Ok = ($apprun -match 'host_has_soname' -and $apprun -match 'usr/lib/optional/') },
        @{ Name = 'AppRun does not announce that the game cannot start'; Ok = ($apprun -notmatch 'refuse to start') },
        @{ Name = 'the packager builds and verifies the stand-ins'; Ok = ($package -match 'linux-optional-stubs\.sh' -and $package -match 'no stand-in for it') },
        @{ Name = 'the Linux suite runs the stand-in tests'; Ok = ($buildSh -match 'linux_optional_stub_tests\.sh' -and (Test-Path -LiteralPath (Join-Path $root 'tests/linux_optional_stub_tests.sh'))) }
    )
    foreach ($case in $optional) {
        if (-not $case.Ok) { throw "optional VA-API: $($case.Name)" }
        Write-Host "  [ok  ] optional VA-API: $($case.Name)"
    }

    $pinned = @{ 'avcodec-62.dll' = @('avutil-60.dll', 'ole32.dll', 'kernel32.dll'); 'avformat-62.dll' = @('avcodec-62.dll', 'avutil-60.dll'); 'avutil-60.dll' = @('bcrypt.dll') }
    $dependencyCases = @(
        @{ Name = 'the pinned import set is accepted'; Imports = $pinned; Problems = 0 },
        @{ Name = 'a dynamic x264 is refused'; Imports = @{ 'avcodec-62.dll' = @('avutil-60.dll', 'libx264-165.dll') }; Problems = 1 },
        @{ Name = 'an MSYS2 runtime DLL is refused'; Imports = @{ 'avutil-60.dll' = @('bcrypt.dll', 'libwinpthread-1.dll', 'zlib1.dll') }; Problems = 2 }
    )
    foreach ($case in $dependencyCases) {
        $found = @(Get-FFmpegImportProblems $case.Imports)
        if ($found.Count -ne $case.Problems) { throw "FFmpeg dependencies: $($case.Name): $($found -join '; ')" }
        Write-Host "  [ok  ] FFmpeg dependencies: $($case.Name)"
    }
    $buildScript = Get-Content -LiteralPath (Join-Path $root 'tools\build-ffmpeg.sh') -Raw
    if ($buildScript -notmatch 'links x264 dynamically' -or $buildScript -notmatch '\[\[ \$platform == windows \]\] \|\| export LIBRARY_PATH') {
        throw 'FFmpeg dependencies: tools\build-ffmpeg.sh must keep LIBRARY_PATH away from the Windows link and refuse a dynamic x264'
    }
    Write-Host '  [ok  ] FFmpeg dependencies: the build script links x264 statically and refuses a dynamic one'

    $prefix = if ($FFmpegPrefix) { $FFmpegPrefix } else { Get-FFmpegPrefix }
    if (-not (Test-FFmpegPrefix $prefix)) {
        Write-Host '  [skip] stream codec: the FFmpeg of gpu\ffmpeg.txt is not built here (run tools\build.ps1 once); the H.264 measurements were not taken'
        return
    }
    $prefixProblems = @(Get-FFmpegFolderImportProblems (Join-Path $toolchain.Bin 'llvm-objdump.exe') (Join-Path $prefix 'bin')) +
        @(Get-FFmpegLicenseProblems (Join-Path $prefix 'share\licenses\ffmpeg'))
    if ($prefixProblems.Count -gt 0) { throw "FFmpeg dependencies of the built prefix: $($prefixProblems -join '; ')" }
    Write-Host '  [ok  ] FFmpeg dependencies: the built DLLs import system libraries and each other only, with every notice present'
    $codec = Join-Path $temp 'stream_codec_tests.exe'
    $env:PATH = "$(Join-Path $prefix 'bin');$env:PATH"
    & $clangxx @flags '-I' (Join-Path $prefix 'include') (Join-Path $root 'tests\stream_codec_tests.cpp') (Join-Path $shim 'dcp_stream_codec.cpp') `
        (Join-Path $src 'online\stream_protocol.cpp') "-L$(Join-Path $prefix 'lib')" '-lavcodec' '-lavutil' '-lswscale' '-lole32' '-o' $codec
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the stream codec tests' }
    # x264 is in every build, so automatic and software runs must pass; hardware-only runs skip on a machine without
    # codec engines and say so.
    $modes = @(
        @{ Args = @(); Skip = $false },
        @{ Args = @('--encoder', 'software', '--decoder', 'software'); Skip = $false },
        @{ Args = @('--encoder', 'hardware', '--decoder', 'hardware'); Skip = $true }
    )
    foreach ($mode in $modes) {
        $result = Invoke-Bounded $codec $mode.Args 300
        $result.Output.TrimEnd() | Write-Host
        if ($result.Code -eq 3 -and $mode.Skip) { Write-Host "  [skip] stream codec $($mode.Args -join ' '): no hardware H.264 engine here"; continue }
        if ($result.Code -ne 0) { throw "the stream codec tests failed ($($mode.Args -join ' ')): $($result.Error)" }
    }

    if ($DeterministicOnly) {
        Write-Host '  [skip] stream engine: the real-time benchmark was not run (-DeterministicOnly)'
        return
    }
    $engine = Join-Path $temp 'stream_engine_tests.exe'
    & $clangxx @flags '-DNOMINMAX' '-DWIN32_LEAN_AND_MEAN' '-I' (Join-Path $prefix 'include') (Join-Path $root 'tests\stream_engine_tests.cpp') (Join-Path $shim 'dcp_stream.cpp') `
        (Join-Path $shim 'dcp_stream_codec.cpp') (Join-Path $src 'online\stream_protocol.cpp') "-L$(Join-Path $prefix 'lib')" '-lavcodec' '-lavutil' '-lswscale' '-lole32' '-o' $engine
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the stream engine tests' }
    $result = Invoke-Bounded $engine @() 300
    $result.Output.TrimEnd() | Write-Host
    if ($result.Code -ne 0) { throw "the stream engine tests failed: $($result.Error)" }
} finally {
    Remove-SosTestDirectory $temp
}
