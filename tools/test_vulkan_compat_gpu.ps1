# Headless Vulkan execution of the compatibility fallbacks on this machine's GPU (tests\vulkan_compat_gpu_tests.cpp, from
# Dragon's Crown Pro PC): render pass and legacy barrier paths, descriptor sets, the fault report, rect and quad lists through
# the renderer's generated tessellation and geometry stages, and quad list interpolation on both routes. No window, surface,
# game or audio. Without glslang, the sirit library of the product build, a Vulkan loader or a device the run is reported
# as skipped, never as passed.
[CmdletBinding()]
param([int]$TimeoutSeconds = 120)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_gpu_build.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')

$tc = Resolve-Toolchain 'auto'
$env:PATH = "$($tc.Bin);$env:PATH"
$prefix = Split-Path $tc.Bin -Parent
$glslang = Join-Path $tc.Bin 'glslangValidator.exe'
if (-not (Test-Path -LiteralPath $glslang)) { $glslang = Join-Path $tc.Bin 'glslang.exe' }
$sirit = Join-Path $script:GpuBuildDir 'gpu\third_party\sirit\src\libsirit.a'
if (-not (Test-Path -LiteralPath $glslang)) { Write-GroupSkipped 'glslang is not installed (tools\setup.ps1): the GPU shader harness did not run'; exit 0 }
if (-not (Test-Path -LiteralPath $sirit)) { Write-GroupSkipped "$sirit is missing (build the product once): the GPU shader harness did not run"; exit 0 }

$temp = New-SosTestDirectory 'vulkan_compat_gpu'
try {
    $gpu = Join-Path $root 'gpu'
    $clang = Join-Path $tc.Bin 'clang++.exe'
    $target = '--target=x86_64-w64-mingw32'
    $generated = Join-Path $temp 'shaders'
    New-Item -ItemType Directory -Path $generated | Out-Null
    $shaders = @('compat_fill.vert', 'compat_fill.frag', 'compat_patch.vert', 'compat_patch.frag', 'compat_store.comp',
        'compat_quad.vert', 'compat_quad.frag', 'compat_quad_clip.vert', 'compat_quad_clip.frag', 'compat_vertex_overlay.vert',
        'compat_vertex_sprite.vert') |
        ForEach-Object { @{ Source = Join-Path $root "tests\shaders\$_"; Name = $_.Replace('.', '_') } }
    $shaders += @{ Source = Join-Path $gpu 'shadps4\video_core\host_shaders\fault_buffer_process.comp'; Name = 'fault_buffer_process_comp' }
    foreach ($shader in $shaders) {
        $header = Join-Path $generated "$($shader.Name).h"
        & $glslang --target-env vulkan1.1 -o $header --vn $shader.Name.ToUpper() $shader.Source | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "could not compile $($shader.Source)" }
        $text = (Get-Content -LiteralPath $header -Raw).Replace('#pragma once', "#pragma once`n#include <cstdint>")
        Set-Content -LiteralPath $header -Value $text -NoNewline
    }

    $include = @('-I', $generated, '-I', (Join-Path $gpu 'shim'), '-I', (Join-Path $gpu 'shadps4'),
        '-I', (Join-Path $gpu 'third_party/half/include'), '-I', (Join-Path $gpu 'third_party/magic_enum/include'),
        '-I', (Join-Path $gpu 'third_party/magic_enum/include/magic_enum'), '-I', (Join-Path $gpu 'third_party/sirit/include'), '-I', (Join-Path $gpu 'third_party/sirit/externals/SPIRV-Headers/include'),
        '-I', (Join-Path $prefix 'include'))
    $flags = @($target, '-std=gnu++23', '-O1', '-Wall', '-Wextra', '-Wno-missing-field-initializers', '-DNOMINMAX',
        '-DWIN32_LEAN_AND_MEAN', '-include', (Join-Path $gpu 'shim/dcp_win_compat.h')) + $include
    $sources = @(
        @{ File = 'tests/vulkan_compat_gpu_tests.cpp'; Extra = @() },
        @{ File = 'gpu/shadps4/video_core/renderer_vulkan/vk_compat_device.cpp'; Extra = @() },
        @{ File = 'gpu/shim/common/logging/log.cpp'; Extra = @() },
        @{ File = 'gpu/shadps4/shader_recompiler/backend/spirv/emit_spirv_quad_rect.cpp'; Extra = @('-Wno-sign-compare', '-Wno-unused-variable') },
        @{ File = 'gpu/shadps4/shader_recompiler/backend/spirv/emit_spirv_bda.cpp'; Extra = @() })
    $objects = foreach ($source in $sources) {
        $object = Join-Path $temp ([IO.Path]::GetFileNameWithoutExtension($source.File) + '.o')
        & $clang @flags @($source.Extra) '-c' (Join-Path $root $source.File) '-o' $object 2>&1 | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "could not compile $($source.File)" }
        $object
    }
    $exe = Join-Path $temp 'vulkan_compat_gpu_tests.exe'
    & $clang $target '-o' $exe @($objects) $sirit '-L' (Join-Path $prefix 'lib') '-lfmt' 2>&1 | Out-Host
    if ($LASTEXITCODE -ne 0) { throw 'could not link the GPU shader harness' }

    $run = Invoke-TimedProgram $exe $TimeoutSeconds
    Format-HarnessReport ($run.Text -split "`r?`n") | ForEach-Object { Write-Host $_ }
    exit $run.Code
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}
