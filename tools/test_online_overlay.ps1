[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')
$root = $script:RepoRoot
$temp = New-SosTestDirectory 'online_overlay'
try {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $clang = Join-Path $tc.Bin 'clang.exe'
    $clangxx = Join-Path $tc.Bin 'clang++.exe'
    $common = @('--target=x86_64-w64-mingw32', '-O1', '-ffunction-sections', '-fdata-sections')
    $src = Join-Path $root 'src'
    $native = foreach ($name in 'startup_overlay', 'sos_cheat_patch') {
        $object = Join-Path $temp "$name.o"
        & $clang @common '-std=gnu11' '-c' (Join-Path $src "$name.c") '-o' $object
        if ($LASTEXITCODE -ne 0) { throw "could not compile $name" }
        $object
    }
    $includes = foreach ($path in 'src', 'launcher', 'gpu/shim', 'gpu/shadps4', 'gpu/third_party/gcn/include',
                                  'gpu/third_party/half/include', 'gpu/third_party/imgui',
                                  'gpu/third_party/imgui/backends', 'gpu/third_party/robin-map/include') {
        '-I'
        Join-Path $root $path
    }
    $sources = @('tests/online_overlay_tests.cpp', 'src/runtime_cheats.cpp', 'src/online/protocol.cpp',
        'src/online/json.cpp', 'launcher/localization/ui_text.cpp', 'gpu/shim/dcp_png.cpp')
    $sources += @('imgui', 'imgui_draw', 'imgui_tables', 'imgui_widgets' | ForEach-Object { "gpu/third_party/imgui/$_.cpp" })
    $sources = @($sources | ForEach-Object { Join-Path $root $_ })
    $exe = Join-Path $temp 'test.exe'
    $flags = @('-std=gnu++23', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN', '-DIMGUI_IMPL_VULKAN_NO_PROTOTYPES',
        '-Wno-deprecated-declarations', '-include', (Join-Path $root 'gpu/shim/dcp_win_compat.h'))
    & $clangxx @common @flags @includes @sources @native '-Wl,--gc-sections' '-pthread' '-lSDL3' '-lpng' '-lz' '-o' $exe
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the Online overlay test' }
    $run = Invoke-TimedProgram $exe 15
    Write-Host $run.Text.TrimEnd()
    if ($run.Code -ne 0) { throw "the Online overlay test exited with code $($run.Code)" }

    $menuExe = Join-Path $temp 'menu.exe'
    & $clangxx @common '-std=gnu++23' '-Wall' '-Wextra' '-Werror' '-I' $src (Join-Path $root 'tests/online_menu_tests.cpp') '-o' $menuExe
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the Online menu logic test' }
    $menuRun = Invoke-TimedProgram $menuExe 15
    Write-Host $menuRun.Text.TrimEnd()
    if ($menuRun.Code -ne 0) { throw "the Online menu logic test exited with code $($menuRun.Code)" }
} finally {
    Remove-SosTestDirectory $temp
}
