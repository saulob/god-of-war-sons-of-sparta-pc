<#
.SYNOPSIS
  Starts one isolated Sons of Sparta PC instance for online testing on one PC, against the production Worker.
.DESCRIPTION
  Instance "a" uses user\test-client-a and build\logs\test-client-a, instance "b" the same with "b". The first start copies
  sons_of_sparta.ini and the saves from the main user folder so both instances can play right away; later starts keep the
  instance's own settings, saves, online identity and friend list. -ForceOnline turns Online play on in that instance's
  current session only and -OnlineName sets its online display name. -Build pins the instance to one supported prepared build
  (SOS_GAME_BUILD for this process only); prepared folders are shared and never copied. Every launch writes a new numbered
  log and sets SOS_INSTANCE, which appends [name] to the launcher and game window titles.
  -Resources Auto uses the regular profile for A and a reversible 720p, windowed, silent profile for B. Use -Resources
  Light to apply it to either instance, or -Resources Normal to restore the earlier values.
.EXAMPLE
  tools\online-instance.ps1 -Name a -ForceOnline -OnlineName SauloA -Build CUSA57767-1.01
.EXAMPLE
  tools\online-instance.ps1 -Name b -ForceOnline -OnlineName SauloB -Build CUSA57767-1.01
#>
[CmdletBinding(SupportsShouldProcess = $true)]
param(
    [Parameter(Mandatory = $true)][ValidatePattern('^[A-Za-z0-9-]{1,16}$')][string]$Name,
    [ValidateSet('', 'CUSA57767-1.00', 'CUSA57767-1.01')][string]$Build = '',
    [ValidatePattern('^[A-Za-z0-9_-]{0,16}$')][string]$OnlineName = '',
    [ValidateRange(1024, 65535)][int]$Port = 0,
    [string]$CopyFrom = '',
    [string]$Executable = '',
    [string]$InstanceRoot = '',
    [string]$LogsRoot = '',
    [ValidateSet('Auto', 'Light', 'Normal')][string]$Resources = 'Auto',
    [switch]$ForceOnline,
    [switch]$Offline,
    [switch]$SkipLauncher,
    [switch]$PrepareOnly
)

. (Join-Path $PSScriptRoot '_common.ps1')

$root = $script:RepoRoot
$GameBuilds = [ordered]@{
    'CUSA57767-1.00' = @{ Folder = 'CUSA57767-1.00'; Label = 'CUSA57767 1.00 USA' }
    'CUSA57767-1.01' = @{ Folder = 'CUSA57767-1.01'; Label = 'CUSA57767 1.01 USA' }
}

function Get-GameRoots([string]$ExecutablePath) {
    $bin = Split-Path -Parent $ExecutablePath
    $cmake = Split-Path -Parent (Split-Path -Parent $bin)
    $buildDir = Split-Path -Parent $cmake
    if ((Split-Path -Leaf $bin) -eq 'bin' -and (Split-Path -Leaf $cmake) -eq 'cmake' -and (Split-Path -Leaf $buildDir) -eq 'build') {
        $repo = Split-Path -Parent $buildDir
        return @{ Prepared = Join-Path $repo 'game\prepared'; Image = Join-Path $buildDir 'image' }
    }
    return @{ Prepared = Join-Path $bin 'game\prepared'; Image = Join-Path $bin 'game\image' }
}

function Resolve-GameBuild([string]$Key, [hashtable]$Roots) {
    if (-not $GameBuilds.Contains($Key)) { Stop-Tool "Unknown build $Key. Builds: $($GameBuilds.Keys -join ', ')" }
    $entry = $GameBuilds[$Key]
    $app0 = Join-Path $Roots.Prepared $entry.Folder
    $marker = Join-Path $app0 '.sos_view.json'
    $scope = ''
    if (Test-Path -LiteralPath $marker) {
        $field = (Get-Content -Raw -LiteralPath $marker | ConvertFrom-Json).PSObject.Properties['scope']
        if ($field) { $scope = $field.Value }
    }
    if ($scope -ne 'full' -or -not (Test-Path -LiteralPath (Join-Path $Roots.Image "$($entry.Folder)\boot.bin"))) {
        Stop-Tool "Build $Key is not prepared."
    }
    return @{ Key = $Key; Label = $entry.Label; App0 = $app0 }
}

function Get-ProductionLobbyUrl {
    $header = Get-Content -Raw -LiteralPath (Join-Path $root 'src\online\constants.h')
    return [regex]::Match($header, 'kDefaultServiceUrl\[\] = "([^"]+)"').Groups[1].Value
}

function Get-IniValue([System.Collections.Generic.List[string]]$Lines, [string]$Key) {
    $pattern = '^\s*' + [regex]::Escape($Key) + '\s*=\s*(.*?)\s*$'
    for ($i = $Lines.Count - 1; $i -ge 0; $i--) { if ($Lines[$i] -match $pattern) { return $Matches[1] } }
    return $null
}

function Set-IniValue([System.Collections.Generic.List[string]]$Lines, [string]$Key, [AllowNull()]$Value) {
    $pattern = '^\s*' + [regex]::Escape($Key) + '\s*='
    for ($i = $Lines.Count - 1; $i -ge 0; $i--) {
        if ($Lines[$i] -notmatch $pattern) { continue }
        if ($null -eq $Value) { $Lines.RemoveAt($i) } else { $Lines[$i] = "$Key = $Value" }
        return
    }
    if ($null -ne $Value) { $Lines.Add("$Key = $Value") }
}

function Update-InstanceSettings([System.Collections.Generic.List[string]]$Lines, [string]$Restore, [bool]$Light) {
    $utf8 = New-Object System.Text.UTF8Encoding($false)
    $values = [ordered]@{ display_mode = 'windowed'; window_width = '1280'; window_height = '720'; render_resolution = '720p'
        smaa = '0'; fsr1 = '0'; rcas = '0'; anisotropy = '0' }
    $saved = @{}
    if (Test-Path -LiteralPath $Restore) {
        $recorded = ConvertFrom-Json (Get-Content -LiteralPath $Restore -Raw)
        foreach ($entry in @($recorded)) {
            if ($null -ne $entry -and $values.Contains($entry.key)) { $saved[$entry.key] = $entry }
        }
    }
    if ($Light) {
        $entries = @()
        foreach ($key in $values.Keys) {
            $current = Get-IniValue $Lines $key
            $original = if ($saved.ContainsKey($key) -and $current -eq $saved[$key].applied) { $saved[$key].original } else { $current }
            $entries += [pscustomobject]@{ key = $key; original = $original; applied = [string]$values[$key] }
            Set-IniValue $Lines $key ([string]$values[$key])
        }
        [IO.File]::WriteAllText($Restore, (ConvertTo-Json -InputObject @($entries)), $utf8)
    } else {
        foreach ($entry in $saved.Values) {
            if ((Get-IniValue $Lines $entry.key) -eq $entry.applied) { Set-IniValue $Lines $entry.key $entry.original }
        }
    }
    return $saved.Count -gt 0 -and -not $Light
}

if ($ForceOnline -and $Offline) { Stop-Tool '-ForceOnline and -Offline cannot be used together.' }
if (-not $Port) {
    $label = $Name.ToLowerInvariant()
    if ($label -match '^[a-j]$') { $Port = 7201 + ([int][char]$label - [int][char]'a') }
    else { Stop-Tool "Instance '$Name' has no default UDP port: pass -Port (7201 to 7210)." }
}
if (-not $Executable) { $Executable = Join-Path $root 'build\cmake\clang64\bin\sons_of_sparta.exe' }
if (-not (Test-Path -LiteralPath $Executable -PathType Leaf)) { Stop-Tool "Not built yet: $Executable" }
$Executable = (Get-Item -LiteralPath $Executable).FullName
if (-not $CopyFrom) { $CopyFrom = Join-Path $root 'user' }
if (-not $InstanceRoot) { $InstanceRoot = Join-Path $root 'user' }
if (-not $LogsRoot) { $LogsRoot = Join-Path $root 'build\logs' }
$pinned = if ($Build) { Resolve-GameBuild $Build (Get-GameRoots $Executable) } else { $null }
$lobby = Get-ProductionLobbyUrl
if (-not $lobby) { Stop-Tool 'src\online\constants.h has no production lobby address.' }

$OnlineName = ($OnlineName -replace '[^A-Za-z0-9_-]', '')
if ($OnlineName.Length -gt 16) { $OnlineName = $OnlineName.Substring(0, 16) }
$light = $Resources -eq 'Light' -or ($Resources -eq 'Auto' -and $Name -eq 'b')
$user = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath((Join-Path $InstanceRoot "test-client-$Name"))
$logs = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath((Join-Path $LogsRoot "test-client-$Name"))
$settings = Join-Path $user 'sons_of_sparta.ini'
$lines = New-Object 'System.Collections.Generic.List[string]'
$prepared = $PSCmdlet.ShouldProcess($user, "Prepare the isolated online instance $Name")
if ($prepared) {
    $newProfile = -not (Test-Path -LiteralPath $user)
    if ($newProfile) {
        New-Item -ItemType Directory -Force -Path $user | Out-Null
        foreach ($item in 'sons_of_sparta.ini', 'savedata') {
            $source = Join-Path $CopyFrom $item
            if (Test-Path -LiteralPath $source) { Copy-Item -LiteralPath $source -Destination $user -Recurse -Force }
        }
    }
    New-Item -ItemType Directory -Force -Path $logs | Out-Null
    if (Test-Path -LiteralPath $settings) {
        foreach ($line in [IO.File]::ReadAllLines($settings)) {
            if (-not $newProfile -or $line -notmatch '^\s*online_connection_test_(port|result|config)\s*=') {
                $lines.Add($line)
            }
        }
    }
}
if (-not $Offline) {
    if (-not $OnlineName -and -not (Get-IniValue $lines 'online_name')) {
        $first = ([string]$Name).Substring(0, 1).ToUpperInvariant()
        $OnlineName = $first + ([string]$Name).Substring(1).ToLowerInvariant()
    }
}
if ($prepared) {
    if (-not $Offline) {
        if ($OnlineName) { Set-IniValue $lines 'online_name' $OnlineName }
        Set-IniValue $lines 'online_udp_port' ([string]$Port)
        Set-IniValue $lines 'online_lobby' $lobby
    }
    $utf8 = New-Object System.Text.UTF8Encoding($false)
    $restore = Join-Path $user 'light_profile.json'
    $restored = Update-InstanceSettings $lines $restore $light
    [IO.File]::WriteAllLines($settings, $lines, $utf8)
    if ($restored) { [IO.File]::WriteAllText($restore, '[]', $utf8) }
}

Write-Host "Online test instance $($Name.ToUpperInvariant())"
Write-Host "  instance:       $Name"
Write-Host "  user folder:    $user"
Write-Host "  identity:       $(Join-Path $user 'sos_online_identity.ini') (this instance has its own friend code)"
Write-Host "  logs:           $logs"
Write-Host "  online:         $(if ($ForceOnline) { "on as $OnlineName, UDP $Port" } else { "the instance's saved choice, UDP $Port" })"
Write-Host "  online service: $lobby (production)"
Write-Host "  resources:      $(if ($light) { 'light: windowed 1280x720, render 720p, audio off' } else { 'normal: instance settings' })"
if ($pinned) { Write-Host "  game build:     $($pinned.Label) (pinned)" }
else { Write-Host '  game build:     the active build (not pinned; use -Build)' }
if ($PrepareOnly -or $WhatIfPreference) { return }

$instanceVariables = 'PATH', 'SOS_INSTANCE', 'SOS_GAME_BUILD', 'SOS_ONLINE', 'SOS_ONLINE_NAME', 'SOS_ONLINE_PORT',
    'SOS_LOBBY', 'SOS_UPNP', 'SOS_STUN', 'SOS_AUDIO', 'RECOMPLAUNCHER', 'RECOMPLAUNCHER_DATA'
$previous = @{}
foreach ($variable in $instanceVariables) { $previous[$variable] = [Environment]::GetEnvironmentVariable($variable, 'Process') }
try {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $env:SOS_INSTANCE = $Name
    $env:SOS_GAME_BUILD = if ($pinned) { $pinned.Key } else { $null }
    $env:SOS_ONLINE = if ($ForceOnline) { '1' } elseif ($Offline) { '0' } else { $null }
    $env:SOS_ONLINE_NAME = if ($OnlineName) { $OnlineName } else { $null }
    $env:SOS_ONLINE_PORT = [string]$Port
    $env:SOS_LOBBY = $lobby
    $env:SOS_UPNP = $null
    $env:SOS_STUN = $null
    $env:SOS_AUDIO = if ($light) { 'none' } else { $previous['SOS_AUDIO'] }
    $env:RECOMPLAUNCHER = $null
    $env:RECOMPLAUNCHER_DATA = $null
    if ($PSCmdlet.ShouldProcess($Executable, "Start test instance $Name")) {
        $arguments = @('--user', "`"$user`"", '--logs', "`"$logs`"")
        if ($SkipLauncher) { $arguments += '--sos-skip-launcher' } else { $arguments += '--launcher' }
        Start-Process -FilePath $Executable -ArgumentList $arguments -WorkingDirectory (Split-Path $Executable -Parent) -NoNewWindow
    }
} finally {
    foreach ($variable in $instanceVariables) { [Environment]::SetEnvironmentVariable($variable, $previous[$variable], 'Process') }
}
