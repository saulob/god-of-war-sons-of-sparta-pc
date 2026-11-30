[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '_common.ps1')
$temp = New-SosTestDirectory 'startup_overlay'
try {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $exe = Join-Path $temp 'test.exe'
    & (Join-Path $tc.Bin 'clang.exe') '--target=x86_64-w64-mingw32' '-std=c11' '-Wall' '-Wextra' '-Werror' '-O1' '-I' (Join-Path $script:RepoRoot 'src') `
        (Join-Path $script:RepoRoot 'tests/startup_overlay_tests.c') (Join-Path $script:RepoRoot 'src/startup_overlay.c') '-pthread' '-o' $exe
    if ($LASTEXITCODE -ne 0) { throw 'could not compile startup overlay test' }
    foreach ($scenario in @('disabled', 'normal', 'cancel', 'concurrent')) {
        & $exe $scenario
        if ($LASTEXITCODE -ne 0) { throw "startup overlay scenario failed: $scenario" }
    }
    Write-Host 'Startup overlay: 4 scenarios passed'
} finally {
    Remove-SosTestDirectory $temp
}
