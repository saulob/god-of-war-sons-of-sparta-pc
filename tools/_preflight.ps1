# The cheap checks that run before the long ones of a validation: the static audit of the test scripts and what the Linux and
# Android steps need from the host. Nothing is compiled, downloaded, installed or started. Dot-sourced after _common.ps1.

. (Join-Path $PSScriptRoot '_harness_audit.ps1')
. (Join-Path $PSScriptRoot '_wsl_deps.ps1')

function Get-AuditScriptPaths([string]$Root) {
    $paths = New-Object System.Collections.Generic.List[string]
    foreach ($pattern in 'tools\test_*.ps1', 'tools\updater_mutations.ps1', 'tests\*.ps1') {
        $directory = Split-Path (Join-Path $Root $pattern) -Parent
        if (-not (Test-Path -LiteralPath $directory -PathType Container)) { continue }
        foreach ($file in Get-ChildItem -LiteralPath $directory -Filter (Split-Path $pattern -Leaf) -File) { $paths.Add($file.FullName) }
    }
    return $paths.ToArray()
}

# The Linux host: the FFmpeg build's own preflight, run in the distribution that will build.
function Test-LinuxBuildHost([string]$Root, $Distro) {
    $result = Invoke-Wsl @('-d', $Distro.Name, '--exec', 'bash', '-c', 'bash "$1" --preflight 2>&1', 'sos-preflight', "$($Distro.Root)/tools/build-ffmpeg.sh")
    $lines = @($result.Lines)
    if ($result.Code -ne 0 -and $lines.Count -eq 0) { $lines = @("tools/build-ffmpeg.sh --preflight failed with exit code $($result.Code) and printed nothing") }
    return [pscustomobject]@{ Passed = ($result.Code -eq 0); Lines = $lines }
}

# Findings of every check, as lines of the Preflight step. Errors holds the lines that fail it; LinuxBlocked tells the
# Linux steps their host is not ready, so they are not started just to fail minutes later.
function Invoke-PreflightChecks([hashtable]$Context, [bool]$IncludeLinux, [bool]$IncludeAndroid = $true, [bool]$IncludeAudit = $true) {
    $lines = New-Object System.Collections.Generic.List[string]
    $errors = New-Object System.Collections.Generic.List[string]
    $linuxBlocked = ''

    if ($IncludeAudit) {
        $findings = @(Invoke-HarnessAudit $Context.Root (Get-AuditScriptPaths $Context.Root))
        if ($findings.Count) { foreach ($finding in $findings) { $errors.Add((Format-AuditFinding $finding)) } }
        else { $lines.Add('[ok] test scripts: every mutation anchor, named repository file and quoted include resolves') }
    }

    if ($IncludeLinux -and -not $Context.SkipLinux) {
        $distro = & $Context.LinuxDistro
        if (-not $distro) { $lines.Add('[note] the WSL distribution UbuntuBuild is not registered: the Linux steps are blocked on their own') }
        else {
            $linux = Test-LinuxBuildHost $Context.Root $distro
            if ($linux.Passed) { $lines.Add("[ok] Linux build host ($($distro.Name)): FFmpeg build tools and VA-API development files are present") }
            else {
                $linuxBlocked = ($linux.Lines | Select-Object -First 2) -join ' '
                foreach ($line in $linux.Lines) { $errors.Add("[fail] Linux build host ($($distro.Name)): $line") }
            }
            foreach ($group in $script:LinuxTestNeeds.Keys) {
                $missing = @(Get-MissingLinuxNeeds $group)
                if ($missing.Count) { $errors.Add("[fail] Linux tests of $group ($($distro.Name)) lack: $($missing -join ', ')") }
                else { $lines.Add("[ok] Linux tests of $group ($($distro.Name)): every dependency is present") }
            }
        }
    }

    if ($IncludeAndroid) {
        try { $signing = & $Context.Signing } catch { $signing = [pscustomobject]@{ Error = $_.Exception.Message; Sources = '' } }
        if ($signing.Error) { $errors.Add("[fail] Android release signing: $($signing.Error)") }
        else { $lines.Add("[ok] Android release signing is configured ($($signing.Sources))") }
    }

    return [pscustomobject]@{ Lines = $lines.ToArray(); Errors = $errors.ToArray(); LinuxBlocked = $linuxBlocked }
}
