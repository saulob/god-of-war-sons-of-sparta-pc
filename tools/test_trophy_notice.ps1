# Headless test of the trophy notifications: settings and their validation, the animation timeline and its independence from
# the frame rate, the queue (order, exactly-once delivery, disabling), the layout at several resolutions and aspect ratios,
# text fitting, Portuguese text, the chime (no audio device is opened) and card drawing through a real Dear ImGui frame.
# Nothing is shown and nothing is heard.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')

$temp = New-SosTestDirectory 'trophy_notice'
$result = 1
try {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $clangxx = Join-Path $tc.Bin 'clang++.exe'
    $common = @('--target=x86_64-w64-mingw32', '-std=gnu++23', '-O1', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN')
    $includes = @('-I', (Join-Path $root 'src'), '-I', (Join-Path $root 'gpu\third_party\imgui'))
    $imgui = foreach ($name in 'imgui', 'imgui_draw', 'imgui_tables', 'imgui_widgets') {
        $object = Join-Path $temp "$name.o"
        & $clangxx @common @includes '-w' '-c' (Join-Path $root "gpu\third_party\imgui\$name.cpp") '-o' $object
        if ($LASTEXITCODE -ne 0) { throw "could not compile $name" }
        $object
    }
    $test = Join-Path $temp 'notice_tests.o'
    & $clangxx @common @includes (Get-StringDefine 'SOS_SOURCE_ROOT' $root.Replace('\', '/')) '-Wall' '-Wextra' '-Werror' '-c' `
        (Join-Path $root 'tests\trophy_notice_tests.cpp') '-o' $test
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the trophy notification test' }
    $exe = Join-Path $temp 'notice_tests.exe'
    & $clangxx '--target=x86_64-w64-mingw32' $test @imgui '-lSDL3' '-o' $exe
    if ($LASTEXITCODE -ne 0) { throw 'could not link the trophy notification test' }

    Invoke-SosScratchTemp $temp {
        & $exe
        $script:result = $LASTEXITCODE
    }
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}
exit $result
