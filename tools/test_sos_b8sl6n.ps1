# SOS-B8SL6N (Windows, 3840 x 2160, access violation reading 0x2C at eboot.bin+0x143E699).
# 1. The production patch that grows Unity's graphics heap with the render target, its refusals, the log line of a refused
#    allocation and the session outcome; mutated copies must fail.
# 2. The game's own allocator, depth surface and register setup code of 1.00 and 1.01 under Unicorn: the shipped heap
#    reproduces the crash, the patched one does not.
# No game, launcher, window or GPU; the repository and the game data are only read.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_host_test.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')
. (Join-Path $PSScriptRoot '_test_cache.ps1')

$failures = 0

# --- 1. the patch and the diagnostics ---
$resolution = 'launcher/resolution.cpp'
$line = 'src/abnormal_termination.h'
$mutations = @(
    @{ Name = 'the graphics heap keeps its 1080p size (v0.2.0 and v0.3.0)'; File = $resolution; Old = 'if (site.kind == SOS_SITE_GRAPHICS_HEAP) return grows;'; New = 'if (site.kind == SOS_SITE_GRAPHICS_HEAP) return false;' },
    @{ Name = 'the heap takes half of the pool growth'; File = $resolution; Old = 'uint32_t(sos_budget_growth(target) >> 20)'; New = 'uint32_t(sos_budget_growth(target) >> 21)' },
    @{ Name = 'the size without Pro mode is written instead'; File = $resolution; Old = 'std::memcpy(at + 4, &heap, 4);'; New = 'std::memcpy(at, &heap, 4);' },
    @{ Name = 'a build without the site grows only its pool'; File = $resolution; Old = 'if (grows && !has[SOS_SITE_GRAPHICS_HEAP])'; New = 'if (false && grows)' },
    @{ Name = 'the original bytes are not checked'; File = $resolution; Old = 'if (std::memcmp(image + site.offset, site.original, site.length))'; New = 'if (false)' },
    @{ Name = 'any site is taken for the heap'; File = $resolution; Old = 'return site.length >= sizeof(original) && !std::memcmp(site.original, original, sizeof(original));'; New = '(void)original; return true;' },
    @{ Name = 'the site moves by one value'; File = 'launcher/game_profile.cpp'; Old = '{0x9ab0488, 16, SOS_SITE_GRAPHICS_HEAP,'; New = '{0x9ab048c, 16, SOS_SITE_GRAPHICS_HEAP,' },
    @{ Name = 'the written size is not volatile for the red-zone cache'; File = 'src/loader.c'; Old = 'site->kind == SOS_SITE_GRAPHICS_HEAP && sos_budget_growth(target)'; New = 'false' },
    @{ Name = 'the report line has no limit'; File = $line; Old = 'if (report > SOS_ABNORMAL_TERMINATION_LINES) return 0;'; New = '' },
    @{ Name = 'every caller is read as a full graphics heap'; File = $line; Old = 'image_offset == SOS_GRAPHICS_HEAP_REPORT ?'; New = 'image_offset != 1 ?' },
    @{ Name = 'a crash while playing is read as one while starting'; File = 'launcher/session_outcome.h'; Old = 'const bool starting = !first_present;'; New = 'const bool starting = true;' }
)
$code = 1
$site = ''
$mib = ''
Invoke-HostMutationTest -Name 'sos_b8sl6n' -Root $root -Test 'tests/sos_b8sl6n_tests.cpp' `
    -Sources @($resolution, 'launcher/game_profile.cpp', 'third_party/trg-launcher/src/settings.cpp', 'third_party/trg-launcher/src/platform.cpp') `
    -Copy @($resolution, 'launcher/game_profile.cpp', 'launcher/game_profile.h', 'launcher/sos_resolution.h', 'launcher/sos_resolution_sites.h',
        'launcher/session_outcome.h', $line, 'src/loader.c', 'third_party/trg-launcher/src/settings.cpp', 'third_party/trg-launcher/src/platform.cpp') `
    -IncludeDirs @('launcher', 'src') -RootIncludeDirs @('third_party/trg-launcher/include') -Libraries @('shell32', 'ole32', 'comdlg32') `
    -Mutations $mutations 6>&1 | ForEach-Object {
        if ($_ -is [System.Management.Automation.InformationRecord]) {
            $text = "$_"
            Write-Host $text
            $match = [regex]::Match($text, '(?m)^GRAPHICS-HEAP\|(0x[0-9a-f]+:[0-9a-f]+)\|(\d+)\s*$')
            if ($match.Success -and -not $site) { $site = $match.Groups[1].Value; $mib = $match.Groups[2].Value }
        } else { $code = $_ }
    }
if ($code -ne 0) { $failures++ }

# --- 2. the game's own code ---
$emulation = 'tests/unicorn_graphics_heap.py'
Add-ScopedDependencies $root @($emulation, 'tests/emulation-requirements.txt', 'tools/test_sos_b8sl6n.ps1', 'scripts/build_evidence.py', 'scripts/game_profiles.py', 'scripts/ps4_module.py') @() $true

$packages = Join-Path $root 'cache\deps\emulation-windows'
function Get-UnicornPython {
    $ErrorActionPreference = 'Continue'
    $candidates = @(Get-Python)
    if (Get-Command py -ErrorAction SilentlyContinue) { $candidates += @{ Exe = 'py'; Args = @('-3') } }
    foreach ($python in @($candidates | Where-Object { $_ })) {
        # 78: the packages are there and no boot image is, which the run reports as evidence.
        $null = & $python.Exe @($python.Args) '-I' '-B' (Join-Path $root $emulation) '--packages' $packages '--probe' 2>$null
        if ($LASTEXITCODE -in 0, 78) { return $python }
    }
    return $null
}

$python = Get-UnicornPython
if (-not $python) {
    # Without the emulation the group is no PASS, even when the patch's own tests passed.
    if ($failures -eq 0) { Write-GroupSkipped 'the patch tests passed, but the game''s own code was NOT EXECUTED: no Python with unicorn and capstone (tests\emulation-requirements.txt)' }
} elseif (-not $site) {
    Write-Host '  [fail] the test program did not export the graphics heap site'
    $failures++
} else {
    $exe = (Get-Command $python.Exe).Source
    $arguments = (@($python.Args) + @('-I', '-B', "`"$(Join-Path $root $emulation)`"", '--packages', "`"$packages`"", '--heap-site', $site, '--heap-mib', $mib)) -join ' '
    $run = Invoke-TimedProgram $exe 120 $arguments
    Write-Host $run.Text.TrimEnd()
    if ($run.Code -ne 0) { $failures++ }
    if ($run.Text -match 'REAL IMAGE|RESEARCH IMAGE') {
        $shipped = Invoke-TimedProgram $exe 120 ($arguments -replace '--heap-mib \d+', '--heap-mib 1920')
        if ($shipped.Code -eq 1 -and $shipped.Text -match 'binding it completes') { Write-Host '  mutation detected: the emulated heap at its shipped size' }
        else { Write-Host '  [fail] the emulation accepts the shipped heap size'; $failures++ }
    }
}

exit $failures
