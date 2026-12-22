# The FFmpeg build must say what the host lacks before it downloads or compiles anything, keep VA-API enabled on Linux, and
# install nothing itself. Static contract of tools/build-ffmpeg.sh plus, where WSL is present, runs of its --preflight mode
# against a pkg-config stand-in in a disposable folder. Nothing is built, downloaded or installed.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')

$failures = 0
function Check([bool]$Ok, [string]$Name) {
    if ($Ok) { Write-Host "  [ok]   $Name" } else { Write-Host "  [fail] $Name"; $script:failures++ }
}

$scriptPath = Join-Path $root 'tools\build-ffmpeg.sh'
$text = ([IO.File]::ReadAllText($scriptPath)).Replace("`r`n", "`n")
$pin = ([IO.File]::ReadAllText((Join-Path $root 'gpu\ffmpeg.txt'))).Replace("`r`n", "`n")

function Position([string]$Pattern) {
    $match = [regex]::Match($text, $Pattern)
    if ($match.Success) { return $match.Index }
    return -1
}

Write-Host 'static contract'
$linuxLine = ($pin -split "`n" | Where-Object { $_ -match '^linux\s' } | Select-Object -First 1)
Check ($linuxLine -match '--enable-vaapi' -and $linuxLine -match 'h264_vaapi') 'gpu/ffmpeg.txt keeps VA-API enabled on Linux'
Check ($text -match "(?m)^preflight\(\) \{") 'build-ffmpeg.sh defines preflight()'
$call = Position '(?m)^preflight$'
$fetch = Position '(?m)^fetch "\$url"'
$work = Position '(?m)^if \[\[ -n \$\{2:-\} \]\]'
Check ($call -gt 0 -and $work -gt 0 -and $call -lt $work -and $call -lt $fetch) 'the host is checked before the work folder, any download or any compile'
Check ($text -match "--enable-vaapi" -and $text -match "pkg-config --exists 'libva >= 1\.0\.0' libva-drm") 'the VA-API requirement is checked by pkg-config, the way FFmpeg configure does'
Check ($text -match 'sudo apt install \$\{packages\[\*\]\}' -and $text -match 'packages\+=\(libva-dev\)') 'the message names the exact install command and libva-dev'
Check ($text -notmatch '(?m)^\s*(sudo\s+)?apt(-get)?\s+install' -and $text -notmatch '(?m)^\s*sudo\s') 'the script never installs anything itself'
Check ($text -notmatch '--disable-vaapi') 'VA-API is never switched off'
Check ($text -match '--preflight') 'the --preflight mode exists'

Write-Host 'preflight runs (WSL)'
$distro = Find-LinuxDistro
if (-not $distro) {
    Write-Host '  [n/a]  the WSL distribution UbuntuBuild is not registered: the runs are not applicable here, not a failure'
    exit $failures
}

$temp = New-SosTestDirectory 'ffmpeg_preflight'
try {
    $shims = Join-Path $temp 'shims'
    New-Item -ItemType Directory -Path $shims | Out-Null
    function Convert-ToWsl([string]$Path) {
        return (& wsl.exe -d $distro --exec wslpath -a ($Path.Replace('\', '/')) | Select-Object -First 1).Trim()
    }
    $shimsWsl = Convert-ToWsl $shims
    $scriptWsl = Convert-ToWsl $scriptPath

    function Invoke-Preflight([string]$PkgConfigBody) {
        [IO.File]::WriteAllText((Join-Path $shims 'pkg-config'), "#!/bin/sh`n$PkgConfigBody`n")
        & wsl.exe -d $distro --exec chmod +x "$shimsWsl/pkg-config" | Out-Null
        $output = & wsl.exe -d $distro --exec env "PATH=${shimsWsl}:/usr/local/bin:/usr/bin:/bin" bash $scriptWsl --preflight 2>&1
        return [pscustomobject]@{ Code = $LASTEXITCODE; Text = (($output | ForEach-Object { "$_" }) -join "`n") }
    }

    $missing = Invoke-Preflight 'exit 1'
    Check ($missing.Code -ne 0) 'without libva the preflight fails'
    Check ($missing.Text -match 'libva' -and $missing.Text -match 'sudo apt install .*libva-dev') 'it names libva and the install command'
    Check ($missing.Text -notmatch 'Fetching') 'it fails before fetching anything'

    $present = Invoke-Preflight 'exit 0'
    Check ($present.Text -notmatch 'libva') 'with libva present the preflight no longer reports it'
    if ($present.Code -eq 0) { Check ($present.Text -match 'build tools are present') 'and it passes when the other tools exist' }
    else { Write-Host "  [note] other host tools missing here: $(($present.Text -split "`n" | Select-Object -First 1))" }

    $noPkg = Invoke-Preflight 'exit 127'
    Check ($noPkg.Code -ne 0) 'a pkg-config that cannot find libva is a failure, not a silent skip'
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}
exit $failures
