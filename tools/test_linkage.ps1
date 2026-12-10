# C/C++ linkage of the production executable's own sources, Windows clang64 and Linux GCC (WSL): every source of the
# sons_of_sparta target is compiled warning-free with the production flags and the objects are merged by the linker;
# no symbol may stay unresolved because a C declaration lost its extern "C" (or the reverse). Also proves the check
# rejects a header without its guard. Compiles only; links no executable, starts no game, launcher, window or audio.
[CmdletBinding()]
param([switch]$WindowsOnly)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')

$failures = 0
$python = Get-Python
if (-not $python) { throw 'Python 3 was not found' }
$checker = Join-Path $root 'scripts\link_interface_check.py'

function Invoke-Checker([string[]]$Arguments) {
    & $python.Exe @($python.Args) '-B' '-I' $checker @Arguments | Out-Host
    if ($LASTEXITCODE -ne 0) { $script:failures++ }
}

$temp = New-SosTestDirectory 'linkage'
try {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $common = @('--root', $root, '--platform', 'windows', '--target', 'x86_64-w64-mingw32', '--cxx-std', 'gnu++23', '--werror',
        '--cc', (Join-Path $tc.Bin 'clang.exe'), '--cxx', (Join-Path $tc.Bin 'clang++.exe'), '--nm', (Join-Path $tc.Bin 'llvm-nm.exe'),
        '--include', (Join-Path (Split-Path $tc.Bin -Parent) 'include\freetype2'),
        '--include', (Join-Path (Split-Path $tc.Bin -Parent) 'include'))
    Write-Host 'Windows clang64'
    Invoke-SosScratchTemp $temp {
        param($scratch)
        Invoke-Checker ($common + @('--work', (Join-Path $temp 'self'), '--self-test'))
        Invoke-Checker ($common + @('--work', (Join-Path $temp 'production')))
    }

    $wsl = Get-Command wsl.exe -ErrorAction SilentlyContinue
    $posixHost = $false
    if ($wsl -and -not $WindowsOnly) {
        $probe = & wsl.exe -e sh -c 'command -v gcc >/dev/null 2>&1 && command -v g++ >/dev/null 2>&1 && command -v python3 >/dev/null 2>&1 && echo ready' 2>$null
        $posixHost = ($probe -join '').Trim() -eq 'ready'
    }
    if ($posixHost) {
        Write-Host 'Linux GCC (WSL)'
        $rootWsl = (& wsl.exe -e wslpath -a ($root.Replace('\', '/')) | Select-Object -First 1).Trim()
        & wsl.exe -e sh "$rootWsl/tools/link_interface_check.sh" $rootWsl 2>&1 | Out-Host
        if ($LASTEXITCODE -ne 0) { $failures++ }
    } else {
        Write-Host '  [n/a]  Linux GCC: this host has no WSL with gcc, g++ and python3 (not applicable, not a failure)'
    }
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}
exit $failures
