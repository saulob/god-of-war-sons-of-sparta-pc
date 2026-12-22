# The shared compile cache and the shared host mutation runner against the real Clang of the toolchain, on a tiny synthetic
# project in a temporary folder with its own cache: first build, reuse in another workspace, recompilation of what a source
# or header change touches, a unit that does not compile (never a detection), and Invoke-HostMutationTest: baseline,
# mutation detected, mutation that does not compile or is not detected (both failures), reuse of both programs and
# invalidation by a changed input. Compiles a few small programs and runs them; no window, GPU, launcher or game.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')
. (Join-Path $PSScriptRoot '_test_cache.ps1')
. (Join-Path $PSScriptRoot '_host_test.ps1')

$checks = 0
$failures = 0
function Check([bool]$Ok, [string]$What) {
    $script:checks++
    if ($Ok) { Write-Host "  ok   $What" } else { $script:failures++; Write-Host "  FAIL $What" }
}

$temp = New-SosTestDirectory 'clang_cache'
$saved = @{}
foreach ($name in 'SOS_TEST_CACHE', 'SOS_TEST_CACHE_MODE', 'SOS_TEST_SESSION', 'SOS_DEPS_FILE', 'SOS_COMPILE_SLOTS') { $saved[$name] = [Environment]::GetEnvironmentVariable($name) }
try {
    $env:SOS_TEST_CACHE = Join-Path $temp 'cache'
    $env:SOS_TEST_CACHE_MODE = 'use'
    $env:SOS_TEST_SESSION = 'clang-cache-' + [guid]::NewGuid().ToString('N').Substring(0, 8)
    Remove-Item Env:SOS_DEPS_FILE -ErrorAction SilentlyContinue

    $toolchain = Resolve-Toolchain 'auto'
    $env:PATH = "$($toolchain.Bin);$env:PATH"
    $clang = Join-Path $toolchain.Bin 'clang++.exe'
    $flags = @('--target=x86_64-w64-mingw32', '-std=gnu++23', '-Wall', '-Wextra', '-O1')

    function New-Project([string]$Name, [hashtable]$Replace = @{}) {
        $dir = Join-Path $temp $Name
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
        $files = [ordered]@{
            'calc.h'   = "#pragma once`n#define FACTOR 3`n"
            'scale.cpp' = "#include `"calc.h`"`nint scale() { return FACTOR; }`n"
            'offset.cpp' = "int offset() { return 4; }`n"
            'main.cpp' = "#include <cstdio>`nint scale();`nint offset();`nint main() { std::printf(`"%d\n`", scale() + offset()); return scale() + offset() == 7 ? 0 : 1; }`n"
        }
        foreach ($file in $files.Keys) {
            $text = $files[$file]
            foreach ($key in $Replace.Keys) { if ($key -like "$file|*") { $text = $text.Replace(($key -split '\|', 2)[1], $Replace[$key]) } }
            [IO.File]::WriteAllText((Join-Path $dir $file), $text)
        }
        return $dir
    }
    function Build-Project([string]$Dir, [string[]]$Units = @('main.cpp', 'scale.cpp', 'offset.cpp')) {
        $arguments = @($flags) + @('-I', $Dir) + @($Units | ForEach-Object { Join-Path $Dir $_ }) + @('-o', (Join-Path $Dir 'program.exe'))
        $before = $script:ClangBuildStats.Compiled
        $built = Invoke-ClangBuild $clang $arguments @($Dir)
        return [pscustomobject]@{ Built = $built; Code = $global:LASTEXITCODE; Compiled = ($script:ClangBuildStats.Compiled - $before); Exe = (Join-Path $Dir 'program.exe') }
    }

    Write-Host 'compile cache with the real clang'
    $first = New-Project 'first'
    $a = Build-Project $first
    Check ($a.Built -and $a.Code -eq 0 -and $a.Compiled -eq 3 -and (Test-Path -LiteralPath $a.Exe)) 'the first build compiles the three units and links'
    Check ((Invoke-TimedProgram $a.Exe 30).Code -eq 0) 'the program runs and passes'

    $second = New-Project 'second'
    $b = Build-Project $second
    Check ($b.Built -and $b.Compiled -eq 0 -and (Invoke-TimedProgram $b.Exe 30).Code -eq 0) 'the same sources in another folder compile nothing and the program still passes'

    $mutated = New-Project 'mutated_source' @{ 'offset.cpp|return 4;' = 'return 5;' }
    $c = Build-Project $mutated
    Check ($c.Built -and $c.Compiled -eq 1 -and (Invoke-TimedProgram $c.Exe 30).Code -ne 0) 'a mutated source recompiles only its unit, and the program fails (the mutation is detected)'

    $header = New-Project 'mutated_header' @{ 'calc.h|#define FACTOR 3' = '#define FACTOR 4' }
    $d = Build-Project $header
    Check ($d.Built -and $d.Compiled -eq 1 -and (Invoke-TimedProgram $d.Exe 30).Code -ne 0) 'a mutated header recompiles only the unit that includes it, and the program fails'

    $broken = New-Project 'broken' @{ 'offset.cpp|return 4;' = 'return 4' }
    $e = Build-Project $broken
    Check (-not $e.Built -and $e.Code -ne 0 -and -not (Test-Path -LiteralPath $e.Exe)) 'a unit that does not compile fails the build and leaves no program'
    $verdict = Test-MutationDetected 'broken' { $null = Build-Project $broken } (Join-Path $broken 'program.exe') 6>$null
    Check (-not $verdict) 'a mutation that does not compile is not reported as detected'
    $again = Build-Project $broken
    Check (-not $again.Built -and $again.Compiled -ge 1) 'the unit that does not compile is compiled again, nothing was stored for it'

    $flagsBefore = $flags
    $flags = @($flags) + @('-DEXTRA_FLAG=1')
    $f = Build-Project (New-Project 'flags')
    $flags = $flagsBefore
    Check ($f.Built -and $f.Compiled -eq 3) 'another flag compiles every unit again'

    $shadowSrc = New-Project 'shadow_src'
    Remove-Item -LiteralPath (Join-Path $shadowSrc 'calc.h') -Force
    $shadowLib = Join-Path $temp 'shadow_lib'
    New-Item -ItemType Directory -Force -Path $shadowLib | Out-Null
    [IO.File]::WriteAllText((Join-Path $shadowLib 'calc.h'), "#pragma once`n#define FACTOR 3`n")
    function Build-Shadowed([string]$Workspace) {
        New-Item -ItemType Directory -Force -Path $Workspace | Out-Null
        $arguments = @($flags) + @('-I', $Workspace, '-I', $shadowLib) + @('main.cpp', 'scale.cpp', 'offset.cpp' | ForEach-Object { Join-Path $shadowSrc $_ }) + @('-o', (Join-Path $Workspace 'program.exe'))
        $before = $script:ClangBuildStats.Compiled
        $built = Invoke-ClangBuild $clang $arguments @($Workspace)
        return [pscustomobject]@{ Built = $built; Code = $global:LASTEXITCODE; Compiled = ($script:ClangBuildStats.Compiled - $before); Exe = (Join-Path $Workspace 'program.exe') }
    }
    $s1 = Build-Shadowed (Join-Path $temp 'shadow_one')
    Check ($s1.Built -and $s1.Compiled -eq 3 -and (Invoke-TimedProgram $s1.Exe 30).Code -eq 0) 'a header found in the second include folder builds and passes'
    $shadowTwo = Join-Path $temp 'shadow_two'
    New-Item -ItemType Directory -Force -Path $shadowTwo | Out-Null
    [IO.File]::WriteAllText((Join-Path $shadowTwo 'calc.h'), "#pragma once`n#define FACTOR 4`n")
    $s2 = Build-Shadowed $shadowTwo
    Check ($s2.Built -and $s2.Compiled -eq 1 -and (Invoke-TimedProgram $s2.Exe 30).Code -ne 0) 'a copy of the header placed ahead of the original recompiles the unit that includes it, and the mutation is detected'
    $s3 = Build-Shadowed $shadowTwo
    Check ($s3.Built -and $s3.Compiled -eq 0 -and (Invoke-TimedProgram $s3.Exe 30).Code -ne 0) 'the same shadowed workspace is served from the store'
    $unitFolders = @(Get-ChildItem -LiteralPath $temp -Directory -Recurse -Filter 'units_*')
    Check ($unitFolders.Count -ge 3) "the object folders the builds made are there to be cleaned ($($unitFolders.Count))"
    $probe = New-SosTestDirectory 'clang_units'
    $removed = $false
    try {
        $arguments = @($flags) + @('-I', $shadowLib) + @('main.cpp', 'scale.cpp', 'offset.cpp' | ForEach-Object { Join-Path $shadowSrc $_ }) + @('-o', (Join-Path $probe 'program.exe'))
        $null = Invoke-ClangBuild $clang $arguments @($probe)
        $made = @(Get-ChildItem -LiteralPath $probe -Directory -Filter 'units_*').Count
        Remove-SosTestDirectory $probe
        $removed = ($made -eq 1) -and -not (Test-Path -LiteralPath $probe)
    } catch { Write-Host "  cleanup refused: $($_.Exception.Message)" }
    if (-not $removed -and (Test-Path -LiteralPath $probe)) { Remove-SosTestDirectory $probe -AllowSubdirectories }
    Check $removed 'the object folder of a build is removed with its owned test directory, without opening every subfolder'

    Write-Host 'host mutation runner with the real clang'
    $fixture = Join-Path $temp 'fixture'
    foreach ($entry in @(@('gpu\shim\dcp_win_compat.h', "#pragma once`n"), @('src\lib.h', "#pragma once`ninline int Limit() { return 10; }`n"), @('tests\t.cpp', "#include `"lib.h`"`nint main() { return Limit() == 10 ? 0 : 1; }`n"))) {
        $path = Join-Path $fixture $entry[0]
        New-Item -ItemType Directory -Force -Path (Split-Path $path -Parent) | Out-Null
        [IO.File]::WriteAllText($path, $entry[1])
    }
    function Invoke-Host([object[]]$Mutations) {
        $items = @(Invoke-HostMutationTest -Name 'clang_cache' -Root $fixture -Test 'tests/t.cpp' -Copy @('src/lib.h') -IncludeDirs @('src') -Mutations $Mutations 6>&1)
        $code = @($items | Where-Object { $_ -is [int] } | Select-Object -Last 1)
        $text = (@($items | Where-Object { $_ -isnot [int] } | ForEach-Object { "$_" })) -join "`n"
        return [pscustomobject]@{ Code = $(if ($code.Count) { $code[0] } else { -1 }); Text = $text }
    }
    function New-LibMutation([string]$Name, [string]$Old, [string]$New) { return @{ Name = $Name; File = 'src/lib.h'; Old = $Old; New = $New } }
    $detectable = New-LibMutation 'the limit changes' 'return 10;' 'return 11;'
    $h1 = Invoke-Host @($detectable)
    Check ($h1.Code -eq 0 -and $h1.Text -match 'baseline compiled' -and $h1.Text -match 'mutation detected: the limit changes' -and $h1.Text -match 'mutations 1: 1 compiled, 0 reused') 'first run: the baseline compiles, passes, and the mutation is detected'
    $h2 = Invoke-Host @($detectable)
    Check ($h2.Code -eq 0 -and $h2.Text -match 'baseline reused' -and $h2.Text -match 'mutations 1: 0 compiled, 1 reused' -and $h2.Text -match 'mutation detected: the limit changes') 'second run: the baseline and the mutated program are reused and the verdict is the same'
    $h3 = Invoke-Host @(New-LibMutation 'the code does not compile' 'return 10;' 'return 10')
    Check ($h3.Code -ne 0 -and $h3.Text -match "mutation 'the code does not compile' did not compile" -and $h3.Text -notmatch 'mutation detected') 'a mutation that does not compile fails the group and is never a detection'
    $h4 = Invoke-Host @(New-LibMutation 'the same behaviour' 'return 10;' 'return 5 + 5;')
    Check ($h4.Code -ne 0 -and $h4.Text -match "mutation 'the same behaviour' was not detected") 'a mutation that changes nothing is reported as not detected'
    $h5 = Invoke-Host @($detectable, (New-LibMutation 'the code does not compile' 'return 10;' 'return 10'))
    Check ($h5.Code -ne 0 -and $h5.Text -match 'mutation detected: the limit changes' -and $h5.Text -match 'did not compile') 'a failure in one mutation does not hide the verdict of another, and the group still fails'
    [IO.File]::WriteAllText((Join-Path $fixture 'src\lib.h'), "#pragma once`ninline int Limit() { return 12; }`n")
    $h6 = Invoke-Host @(New-LibMutation 'the limit changes' 'return 12;' 'return 13;')
    Check ($h6.Code -ne 0 -and $h6.Text -match 'baseline compiled') 'a changed input invalidates the baseline: it is compiled again and its failure is reported'
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name]) }
    Remove-SosTestDirectory $temp -AllowSubdirectories
}

Write-Host "clang cache tests: $checks checks, $failures failed"
exit $(if ($failures -eq 0) { 0 } else { 1 })
