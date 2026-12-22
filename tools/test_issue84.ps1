# Quad/rect list and Qualcomm compatibility without a GPU: feedback-loop snapshot routing, provoking-vertex pass breaks,
# pipeline key audit, cache version invalidation, bounded Issue84 diagnostics, clip distance forwarding and the opt-in
# geometry quad list route, with the renderer and Android boot integration read from the sources.
[CmdletBinding()]
param([int]$TimeoutSeconds = 30)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')

$temp = New-SosTestDirectory 'issue84'
trap {
    if (Test-Path -LiteralPath $temp) { Remove-SosTestDirectory $temp }
    break
}

$tc = Resolve-Toolchain 'auto'
$env:PATH = "$($tc.Bin);$env:PATH"
$exe = Join-Path $temp 'issue84_tests.exe'
& (Join-Path $tc.Bin 'clang++.exe') '--target=x86_64-w64-mingw32' '-std=c++20' '-Wall' '-Wextra' '-Werror' '-O1' `
    '-I' (Join-Path $root 'gpu\shim') '-I' (Join-Path $root 'gpu\shadps4') (Get-StringDefine 'SOS_SOURCE_DIR' $root.Replace('\', '/')) `
    (Join-Path $root 'tests\issue84_tests.cpp') '-o' $exe
if ($LASTEXITCODE -ne 0) { throw 'could not build the issue #84 test' }

$out = Join-Path $temp 'out.txt'
$process = Start-Process -FilePath $exe -WorkingDirectory $temp -NoNewWindow -PassThru -RedirectStandardOutput $out
$null = $process.Handle
if (-not $process.WaitForExit($TimeoutSeconds * 1000)) {
    $process.Kill()
    $process.WaitForExit()
    Remove-SosTestDirectory $temp
    throw "issue84_tests did not finish in $TimeoutSeconds s"
}
Get-Content -LiteralPath $out | Write-Host
$result = $process.ExitCode
Remove-SosTestDirectory $temp
exit $result
