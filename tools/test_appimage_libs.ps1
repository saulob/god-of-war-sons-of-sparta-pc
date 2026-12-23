# The AppImage's library policy (tools/package-linux.sh is_host_lib), run as written under WSL bash: the host's glibc,
# Vulkan loader, GL/EGL, display server and driver stacks (Mesa RADV on a Steam Deck, NVIDIA, VA-API, VDPAU, OpenCL) are
# never bundled, so the system's graphics drivers are always the ones used; ordinary libraries are bundled, including
# libselinux, libpcre2 and libcap, which SteamOS (Arch) may lack. The closure walk, the AppDir check and --package-only
# run in tests/linux_appimage_closure_tests.sh. Mutated copies must fail. Reports as not applicable without WSL bash.
# Nothing is packaged.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')

$failures = 0
$wsl = Get-Command wsl.exe -ErrorAction SilentlyContinue
$probe = if ($wsl) { (& wsl.exe -d UbuntuBuild -e sh -c 'command -v bash >/dev/null 2>&1 && echo bash' 2>$null) -join '' } else { '' }
if ($probe.Trim() -ne 'bash') {
    Write-GroupSkipped 'AppImage library policy: this host has no WSL bash'
    exit 0
}

$cases = [ordered]@{
    'libc.so.6' = 'host'; 'libm.so.6' = 'host'; 'libmvec.so.1' = 'host'; 'libnss_files.so.2' = 'host'
    'libvulkan.so.1' = 'host'; 'libGL.so.1' = 'host'; 'libEGL.so.1' = 'host'; 'libOpenGL.so.0' = 'host'; 'libdrm.so.2' = 'host'
    'libgbm.so.1' = 'host'; 'libwayland-client.so.0' = 'host'; 'libX11.so.6' = 'host'; 'libxcb.so.1' = 'host'
    'libXrender.so.1' = 'host'; 'libva.so.2' = 'host'; 'libva-drm.so.2' = 'host'; 'libvdpau.so.1' = 'host'
    'libnvidia-glcore.so.550.54' = 'host'; 'libcuda.so.1' = 'host'; 'libOpenCL.so.1' = 'host'; 'libasound.so.2' = 'host'
    'libpipewire-0.3.so.0' = 'host'; 'libudev.so.1' = 'host'
    'libSDL3.so.0' = 'bundle'; 'libavcodec.so.61' = 'bundle'; 'libfreetype.so.6' = 'bundle'; 'libstdc++.so.6' = 'bundle'
    'libselinux.so.1' = 'bundle'; 'libpcre2-8.so.0' = 'bundle'; 'libcap.so.2' = 'bundle'; 'libssl.so.3' = 'bundle'
}

$temp = New-SosTestDirectory 'appimage_libs'

function Convert-ToWslPath([string]$Path) {
    return ((& wsl.exe -d UbuntuBuild -e wslpath -a ($Path.Replace('\', '/')) 2>$null) | Select-Object -First 1).Trim()
}

function Invoke-Policy([string]$Script) {
    $names = ($cases.Keys | ForEach-Object { "'$_'" }) -join ' '
    $body = @"
set -e
eval "`$(sed -n '/^is_host_lib() {/,/^}/p' '$(Convert-ToWslPath $Script)')"
for name in $names; do
    if is_host_lib "`$name"; then echo "`$name host"; else echo "`$name bundle"; fi
done
"@
    $runner = Join-Path $temp ('run_' + [guid]::NewGuid().ToString('N').Substring(0, 8) + '.sh')
    [IO.File]::WriteAllText($runner, $body.Replace("`r`n", "`n"), (New-Object Text.UTF8Encoding($false)))
    $output = & wsl.exe -d UbuntuBuild --exec bash (Convert-ToWslPath $runner) 2>&1
    $answers = @{}
    foreach ($line in $output) {
        $parts = "$line".Trim() -split ' '
        if ($parts.Count -eq 2) { $answers[$parts[0]] = $parts[1] }
    }
    return $answers
}

# The fixtures live in WSL: drvfs has neither the links nor the modes they need. The script removes its folder.
function Invoke-Closure([string]$Script) {
    $folder = '/tmp/sos-appimage-closure-' + [guid]::NewGuid().ToString('N')
    $test = Convert-ToWslPath (Join-Path $root 'tests\linux_appimage_closure_tests.sh')
    $output = @(& wsl.exe -d UbuntuBuild --exec timeout 120 bash $test $folder (Convert-ToWslPath $Script) | ForEach-Object { "$_" })
    $code = $LASTEXITCODE
    $summary = [regex]::Match(($output -join "`n"), '(?m)^appimage closure: (\d+) cases, (\d+) failed$')
    return [pscustomobject]@{ Code = $code; Lines = $output; Complete = $summary.Success; Cases = [int]$summary.Groups[1].Value; Failed = [int]$summary.Groups[2].Value }
}

function Test-Policy([hashtable]$Answers, [switch]$Quiet) {
    $bad = 0
    foreach ($name in $cases.Keys) {
        $ok = $Answers[$name] -eq $cases[$name]
        if (-not $ok) { $bad++ }
        if (-not $Quiet) {
            $state = if ($ok) { 'ok' } else { 'fail' }
            Write-Host ("  [{0,-4}] {1} is {2} (expected {3})" -f $state, $name, $Answers[$name], $cases[$name])
        }
    }
    return $bad
}

try {
    $script = Join-Path $root 'tools\package-linux.sh'
    $failures += Test-Policy (Invoke-Policy $script)
    Write-Host "AppImage library policy: $($cases.Count) libraries checked"

    $mutations = @(
        @{ Name = 'libselinux never bundled again (breaks SteamOS)'; Old = 'libmvec.so.*|libnss_*.so.*)'; New = 'libmvec.so.*|libnss_*.so.*|libselinux.so.*)' },
        @{ Name = 'VA-API bundled (would shadow the host driver)'; Old = '|libva*.so.*|'; New = '|' },
        @{ Name = 'the Vulkan loader bundled'; Old = 'libEGL.so.*|libGLESv2.so.*|libvulkan.so.*|'; New = 'libEGL.so.*|libGLESv2.so.*|' }
    )
    $detected = 0
    foreach ($mutation in $mutations) {
        $work = Join-Path $temp ('mut_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
        $copy = Copy-ToWorkspace $work $script 'package-linux.sh'
        Edit-WorkspaceText $copy $mutation.Old $mutation.New
        if ((Test-Policy (Invoke-Policy $copy) -Quiet) -gt 0) { Write-Host "  mutation detected: $($mutation.Name)"; $detected++ }
        else { Write-Host "  [fail] mutation was not detected: $($mutation.Name)"; $failures++ }
    }


    $closure = Invoke-Closure $script
    $closure.Lines | ForEach-Object { Write-Host $_ }
    if ($closure.Code -ne 0 -or -not $closure.Complete) { $failures++ }
    $closureMutations = @(
        @{ Name = 'bundled copies no longer search the pinned FFmpeg'; Old = 'search=$ff_prefix/lib'; New = 'search=' },
        @{ Name = 'the binary also searches the pinned folder'; Old = '[[ $1 != "$appdir"/usr/lib/* ]] || '; New = '' },
        @{ Name = "the caller's LD_LIBRARY_PATH reaches the walk"; Old = 'env -u LD_LIBRARY_PATH ${search'; New = 'env ${search' },
        @{ Name = 'a library the AppImage lacks is accepted'; Old = 'die "$name needs $needed, which the AppImage does not carry"'; New = 'true' },
        @{ Name = 'RUNPATH or no RPATH is accepted'; Old = 'die "$name lacks DT_RPATH $want"'; New = 'true' },
        @{ Name = 'a search path outside the AppImage is accepted'; Old = 'die "$name searches $entry, outside the AppImage"'; New = 'true' },
        @{ Name = 'another SONAME is accepted'; Old = 'die "$name has another SONAME"'; New = 'true' },
        @{ Name = 'symbolic links are accepted'; Old = 'die "Symbolic link in the AppDir: $entry"'; New = 'true' },
        @{ Name = 'the loader is not asked'; Old = 'die "$name does not load $needed from the AppImage"'; New = 'true' },
        @{ Name = 'check_appdir skips the closure check'; Old = '    check_closure "$dir"'; New = '    true' }
    )
    foreach ($mutation in $closureMutations) {
        $work = Join-Path $temp ('mut_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
        $copy = Copy-ToWorkspace $work $script 'package-linux.sh'
        Edit-WorkspaceText $copy $mutation.Old $mutation.New
        $run = Invoke-Closure $copy
        # A run that did not report every case is broken, not a detection.
        if ($run.Complete -and $run.Cases -eq $closure.Cases -and $run.Code -eq 1 -and $run.Failed -gt 0) { Write-Host "  mutation detected: $($mutation.Name)"; $detected++ }
        else { Write-Host "  [fail] mutation was not detected: $($mutation.Name)"; $failures++ }
    }
    Write-Host "appimage-libs mutations: $detected of $($mutations.Count + $closureMutations.Count) detected"
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories -ClearReadOnly
}
exit $failures
