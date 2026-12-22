#requires -Version 5.1
<#
.SYNOPSIS
Lists every symbol libsos_android.so would fail to link, from the objects already built. Read only: nothing is compiled
or linked.
#>
param([string]$BuildDir = '', [switch]$Quiet)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'android_link_model.ps1')

if (-not $BuildDir) { $BuildDir = Find-SosAndroidBuildDir $repo }
if (-not $BuildDir) { Write-Host 'No configured Android build: run tools\build-android.ps1 -Fex -Gpu first.'; exit 2 }
$link = Get-SosAndroidLink $BuildDir
$absent = @($link.Inputs | Where-Object { -not (Test-Path -LiteralPath $_) })
if ($absent.Count) {
    Write-Host "Not built yet ($($absent.Count) link inputs), first: $($absent[0])"
    exit 2
}
$missing = @(Get-SosUnresolvedSymbols $link)
if (-not $missing.Count) {
    if (-not $Quiet) { Write-Host "No unresolved symbols in $($link.Objects.Count) objects and $($link.Archives.Count) archives." }
    exit 0
}
foreach ($entry in $missing) {
    Write-Host "undefined: $($entry.Symbol)"
    foreach ($user in $entry.Users | Select-Object -First 3) { Write-Host "    referenced by $user" }
    if ($entry.Users.Count -gt 3) { Write-Host "    and $($entry.Users.Count - 3) more" }
}
Write-Host "$($missing.Count) unresolved symbols."
exit 1
