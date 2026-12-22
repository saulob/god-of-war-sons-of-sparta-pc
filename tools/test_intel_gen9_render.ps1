# Headless Vulkan pixel proof of the legacy Intel Gen9 path (issues #2 and #9): the production Instance with the
# SOS_EMULATE_GPU=intel-gen9 capability profile and the production Scheduler render text, MRT holes, depth/stencil
# preservation, multi-pass content and B10G11R11 targets through Classic Render Pass, compared pixel by pixel with Dynamic
# Rendering on the same device. Mutated copies must fail. No window, swapchain, launcher, game or audio. Needs the product
# library (build\cmake\clang64) and a Vulkan 1.3 GPU.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')
. (Join-Path $PSScriptRoot '_gpu_build.ps1')
if ($env:SOS_GPU_PRODUCTION_CURRENT -ne '1' -and -not (Invoke-GpuProductionBuild @('dcpgpu'))) { exit 1 }
$build = $script:GpuBuildDir
$library = Join-Path $build 'gpu\libdcpgpu.a'
if (-not (Test-Path -LiteralPath $library)) {
    Write-Host "  [FAIL] $build has no product library: build the product once first" -ForegroundColor Red
    exit 1
}

$temp = New-SosTestDirectory 'intel_gen9_render'
try {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $prefix = Split-Path $tc.Bin -Parent
    $gpu = Join-Path $root 'gpu'
    $clang = Join-Path $tc.Bin 'clang++.exe'
    $target = '--target=x86_64-w64-mingw32'

    $generated = Join-Path $temp 'include/video_core/host_shaders'
    New-Item -ItemType Directory -Force -Path $generated | Out-Null
    foreach ($shader in 'intel_gen9_quad.vert', 'intel_gen9_interp.vert', 'intel_gen9_solid.frag', 'intel_gen9_text.frag', 'intel_gen9_flat.frag') {
        $name = $shader.Replace('.', '_')
        $header = Join-Path $generated "$name.h"
        & (Join-Path $tc.Bin 'glslangValidator.exe') --target-env vulkan1.3 -o $header --vn $name.ToUpper() (Join-Path $root "tests/$shader") | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "could not compile $shader" }
        $text = (Get-Content -LiteralPath $header -Raw).Replace('#pragma once', "#pragma once`n#include <cstdint>")
        Set-Content -LiteralPath $header -Value $text -NoNewline
    }

    $include = @('-I', (Join-Path $temp 'include'), '-I', (Join-Path $gpu 'shim'), '-I', (Join-Path $gpu 'shadps4'), '-I', (Join-Path $root 'src'), '-I', (Join-Path $build 'gpu\include'),
        '-I', (Join-Path $gpu 'third_party/gcn/include'), '-I', (Join-Path $gpu 'third_party/half/include'),
        '-I', (Join-Path $gpu 'third_party/magic_enum/include'), '-I', (Join-Path $gpu 'third_party/magic_enum/include/magic_enum'),
        '-I', (Join-Path $gpu 'third_party/imgui'), '-I', (Join-Path $gpu 'third_party/xbyak'), '-I', (Join-Path $gpu 'third_party/sirit/include'), '-I', (Join-Path $gpu 'third_party/sirit/externals/SPIRV-Headers/include'),
        '-I', (Join-Path $prefix 'include'), '-I', (Join-Path $prefix 'include/vma'))
    $flags = @($target, '-std=gnu++23', '-O2', '-fno-omit-frame-pointer', '-DIMGUI_IMPL_VULKAN_NO_PROTOTYPES', '-DMINIZ_STATIC_DEFINE', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN', '-DBOOST_ASIO_STANDALONE', '-DNDEBUG',
        '-Wno-deprecated-declarations', '-Wno-missing-field-initializers', '-include', (Join-Path $gpu 'shim/dcp_win_compat.h')) + $include

    $keys = Join-Path $temp 'dcp_keys.o'
    & (Join-Path $tc.Bin 'clang.exe') $target '-std=c11' '-O1' '-I' (Join-Path $gpu 'shim') '-I' (Join-Path $root 'src') '-I' (Join-Path $prefix 'include') '-c' (Join-Path $root 'src\dcp_keys.c') '-o' $keys
    if ($LASTEXITCODE -ne 0) { throw 'could not compile dcp_keys.c' }

    # The renderer sources a mutation may change are compiled from a workspace copy; the rest come from the library.
    $mutable = @('gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp', 'gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp',
        'gpu/shadps4/shader_recompiler/frontend/translate/vector_interpolation.cpp',
        'gpu/shadps4/shader_recompiler/backend/spirv/emit_spirv_context_get_set.cpp', 'gpu/shadps4/video_core/renderer_vulkan/vk_gpu_compat.h')
    $compile = {
        param([string]$Dir, [string[]]$Sources, [string]$Reuse)
        $objects = foreach ($source in @('tests/intel_gen9_render_gpu_tests.cpp') + $Sources) {
            $object = Join-Path $Dir ([IO.Path]::GetFileNameWithoutExtension($source) + '.o')
            $file = if (Test-Path -LiteralPath (Join-Path $Dir $source)) { Join-Path $Dir $source } else { Join-Path $root $source }
            $unchanged = $Reuse -and $source.EndsWith('.cpp') -and -not $source.StartsWith('tests/') -and
                ([IO.File]::ReadAllText($file) -eq [IO.File]::ReadAllText((Join-Path $Reuse $source))) -and
                ([IO.File]::ReadAllText((Join-Path $Dir 'gpu/shadps4/video_core/renderer_vulkan/vk_gpu_compat.h')) -eq
                 [IO.File]::ReadAllText((Join-Path $Reuse 'gpu/shadps4/video_core/renderer_vulkan/vk_gpu_compat.h')))
            if ($unchanged) {
                Copy-Item -LiteralPath (Join-Path $Reuse ([IO.Path]::GetFileName($object))) -Destination $object -Force
            } else {
                $workspaceInclude = @('-I', (Join-Path $Dir 'gpu/shadps4'))
                & $clang @workspaceInclude @flags '-c' $file '-o' $object 2>&1 | Out-Host
                if ($LASTEXITCODE -ne 0) { throw "could not compile $source" }
            }
            $object
        }
        $exe = Join-Path $Dir 'intel_gen9_render_tests.exe'
        & $clang $target '-o' $exe @($objects) $keys $library (Join-Path $build 'libsos_startup_phase.a') '-L' (Join-Path $prefix 'lib') `
            '-lSDL3' '-lvulkan-1' '-lfmt' '-lxxhash' '-lpng' '-lz' (Join-Path $build 'gpu\third_party\miniz\libminiz.a') '-lZydis' '-lZycore' `
            (Join-Path $build 'gpu\third_party\sirit\src\libsirit.a') '-lonecore' '-lntdll' '-lsynchronization' '-lwinmm' '-lbcrypt' '-lws2_32' '-pthread' 2>&1 | Out-Host
        if ($LASTEXITCODE -ne 0) { throw 'could not link the Intel Gen9 render test' }
        $exe
    }
    $newWorkspace = {
        param([string]$Dir)
        foreach ($rel in $mutable) { Copy-ToWorkspace $Dir (Join-Path $root $rel) $rel | Out-Null }
    }
    $sources = $mutable | Where-Object { $_.EndsWith('.cpp') }

    $timer = [Diagnostics.Stopwatch]::StartNew()
    $base = Join-Path $temp 'base'
    & $newWorkspace $base
    $exe = & $compile $base $sources ''
    Write-Host ("  built in {0:N1} s" -f $timer.Elapsed.TotalSeconds)
    $timer.Restart()
    $run = Invoke-TimedProgram $exe 60
    $result = $run.Code
    $run.Text -split "`r?`n" | Where-Object { $_ -and ($result -or $_ -notmatch '^GPU \[|^GPU: |^GPU compatibility|^Stage') } | ForEach-Object { Write-Host $_ }
    if ($result) { Write-Host "  [FAIL] the test exited with $result" -ForegroundColor Red }
    Write-Host ("  ran in {0:N1} s" -f $timer.Elapsed.TotalSeconds)

    $scheduler = 'gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp'
    $compat = 'gpu/shadps4/video_core/renderer_vulkan/vk_gpu_compat.h'
    $mutations = @(
        @{ Name = 'the profile keeps Dynamic Rendering'; File = 'gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp'; Old = '        classic_render_pass = true;'; New = '' },
        @{ Name = 'the profile keeps every extension'; File = $compat; Old = '    return std::find(IntelGen9DeviceExtensions.begin(), IntelGen9DeviceExtensions.end(), name) !='; New = '    return true || std::find(IntelGen9DeviceExtensions.begin(), IntelGen9DeviceExtensions.end(), name) !=' },
        @{ Name = 'classic clear values follow the bound order, not the attachment index'; File = $scheduler; Old = '        clears[index] = {'; New = '        clears[i] = {' },
        @{ Name = 'classic color views are packed without the attachment map'; File = $scheduler; Old = '                    views[indices.colors[i]] = new_state.color_attachments[i].image_view;'; New = '                    views[i] = new_state.color_attachments[i].image_view;' },
        @{ Name = 'flat P0 reads the first vertex on the barycentric route'; File = 'gpu/shadps4/shader_recompiler/frontend/translate/vector_interpolation.cpp'; Old = 'const bool flat_p0 = attr.is_flat && src_select == 2 && interp.primary != Qualifier::PerVertex;'; New = 'const bool flat_p0 = false;' },
        @{ Name = 'the packed vertex decode misplaces the exponent'; File = 'gpu/shadps4/shader_recompiler/backend/spirv/emit_spirv_context_get_set.cpp'; Old = 'ctx.ConstU32(15u - width)'; New = 'ctx.ConstU32(14u - width)' },
        @{ Name = 'the packed vertex decode swaps the red and green fields'; File = 'gpu/shadps4/shader_recompiler/backend/spirv/emit_spirv_context_get_set.cpp'; Old = 'ctx.ConstU32(comp * 11u)'; New = 'ctx.ConstU32((comp ^ (comp < 2 ? 1u : 0u)) * 11u)' },
        @{ Name = 'v0.1.2: the inactive depth or stencil aspect is discarded'; File = $scheduler; Old = '            GpuCompat::PreserveCombinedDepthStencil(pass.depth_stencil);'; New = ''; Evidence = $true }
    )
    $detected = 0
    $required = 0
    foreach ($mutation in $mutations) {
        $work = Join-Path $temp ('mut_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
        & $newWorkspace $work
        Edit-WorkspaceText (Join-Path $work $mutation.File) $mutation.Old $mutation.New
        $failed = $false
        try {
            $mutExe = & $compile $work $sources $base
            $mutRun = Invoke-TimedProgram $mutExe 60
            $failed = $mutRun.Code -ne 0
            $lines = @($mutRun.Text -split "`r?`n" | Where-Object { $_ -match '\[fail\]' } | Select-Object -First 3)
            if ($failed -and -not $lines) { $lines = @("exit code $($mutRun.Code)") }
        } catch {
            $lines = @("build failed: $_")
        }
        if ($mutation.ContainsKey('Evidence')) {
            $state = if ($failed) { 'reproduced on this GPU' } else { 'not observable on this GPU (driver-dependent discard)' }
            Write-Host "  evidence: $($mutation.Name): $state"
            $lines | ForEach-Object { Write-Host ('    ' + ($_ -replace '\[fail\]\s*', '').Trim()) }
            continue
        }
        $required++
        if ($failed) {
            $detected++
            Write-Host "  detected: $($mutation.Name): $($lines[0].Trim())"
        } else {
            Write-Host "  [FAIL] mutation not detected: $($mutation.Name) $($lines -join ' ')" -ForegroundColor Red
            $result = 1
        }
    }
    Write-Host "intel-gen9 render mutations: $detected of $required detected"
    exit $result
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}
