# Headless Vulkan pixel proof of the legacy Intel Gen9 path (issues #2 and #9): the production Instance with the
# SOS_EMULATE_GPU=intel-gen9 capability profile and the production Scheduler, Rasterizer and BufferCache render normal and
# accented letters from their own meshes and atlases (SOS-CAKPCQ), resident and sparse arenas with reuse, merge, the 16 KiB
# stream threshold and readback over test-owned guest memory, R8/R8G8 linear and sRGB texels, MRT holes, depth/stencil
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
if ($env:SOS_GPU_PRODUCTION_CURRENT -ne '1' -and -not (Invoke-GpuProductionBuild @('dcpgpu', 'dcpgpu_link_smoke'))) { exit 1 }
$build = $script:GpuBuildDir
# The harness links as dcpgpu_link_smoke does: the game's runtime objects and libraries, without its main and guest memory.
$ninja = [IO.File]::ReadAllText((Join-Path $build 'build.ninja'))
$rule = [regex]::Match($ninja, '(?m)^build bin/dcpgpu_link_smoke\.exe: \S+ ([^|\r\n]+)\|[\s\S]*?^  LINK_LIBRARIES = ([^\r\n]+)')
if (-not $rule.Success) {
    Write-Host "  [FAIL] $build has no dcpgpu_link_smoke link: build the product once first" -ForegroundColor Red
    exit 1
}
$runtimeObjects = @($rule.Groups[1].Value.Trim() -split ' ' |
    Where-Object { $_ -notmatch '/(gpu_link_smoke\.cpp|runtime_memory\.c)\.obj$' } | ForEach-Object { Join-Path $build $_ })
$libraries = @($rule.Groups[2].Value.Trim() -split '\s+' | Where-Object { $_ -and $_ -notmatch '^(-Xlinker|--(no-)?whole-archive)$' } |
    ForEach-Object { if ($_.StartsWith('-') -or [IO.Path]::IsPathRooted($_)) { $_ } else { Join-Path $build $_ } })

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
    foreach ($shader in 'intel_gen9_quad.vert', 'intel_gen9_interp.vert', 'intel_gen9_solid.frag', 'intel_gen9_text.frag', 'intel_gen9_flat.frag',
        'intel_gen9_glyph.vert', 'intel_gen9_glyph.frag', 'intel_gen9_sample.frag') {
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

    # The renderer sources a mutation may change are compiled from a workspace copy; the rest come from the library.
    $mutable = @('gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp', 'gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp',
        'gpu/shadps4/shader_recompiler/frontend/translate/vector_interpolation.cpp',
        'gpu/shadps4/shader_recompiler/backend/spirv/emit_spirv_context_get_set.cpp', 'gpu/shadps4/video_core/renderer_vulkan/vk_gpu_compat.h',
        'gpu/shadps4/video_core/buffer_cache/arena_layout.h', 'gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp',
        'gpu/shadps4/video_core/renderer_vulkan/vk_vertex_input_route.h')
    # The compiler and linker commands of one workspace; objects a mutation cannot change are copied from the base build.
    $plan = {
        param([string]$Dir, [string[]]$Sources, [string]$Reuse, [string]$Mutated)
        $compiles = @()
        $objects = foreach ($source in @('tests/intel_gen9_render_gpu_tests.cpp') + $Sources) {
            $object = Join-Path $Dir ([IO.Path]::GetFileNameWithoutExtension($source) + '.o')
            $file = if (Test-Path -LiteralPath (Join-Path $Dir $source)) { Join-Path $Dir $source } else { Join-Path $root $source }
            # A base object is reused unless its dependency file names the mutated source.
            $baseObject = if ($Reuse) { Join-Path $Reuse ([IO.Path]::GetFileName($object)) }
            if ($baseObject -and -not [IO.File]::ReadAllText("$baseObject.d").Replace('\', '/').Contains($Mutated)) {
                $object = $baseObject
            } else {
                $compiles += @{ Exe = $clang; What = "$source in $(Split-Path $Dir -Leaf)"
                    Arguments = @('-I', (Join-Path $Dir 'gpu/shadps4')) + $flags + @('-MMD', '-MF', "$object.d", '-c', $file, '-o', $object) }
            }
            $object
        }
        $exe = Join-Path $Dir 'intel_gen9_render_tests.exe'
        $link = @{ Exe = $clang; What = "link in $(Split-Path $Dir -Leaf)"
            Arguments = @($target, '-s', '-o', $exe) + @($objects) + $runtimeObjects + $libraries }
        [pscustomobject]@{ Compiles = $compiles; Link = $link; Exe = $exe }
    }
    $newWorkspace = {
        param([string]$Dir)
        foreach ($rel in $mutable) { Copy-ToWorkspace $Dir (Join-Path $root $rel) $rel | Out-Null }
    }
    $sources = $mutable | Where-Object { $_.EndsWith('.cpp') }

    $timer = [Diagnostics.Stopwatch]::StartNew()
    $base = Join-Path $temp 'base'
    & $newWorkspace $base
    $built = & $plan $base $sources ''
    $failures = @(Invoke-CompilerJobs $built.Compiles -ExitCodeOnly)
    if (-not $failures.Count) { $failures = @(Invoke-CompilerJobs @($built.Link) -ExitCodeOnly) }
    if ($failures.Count) { $failures | Out-Host; throw 'could not build the Intel Gen9 render test' }
    $exe = $built.Exe
    Write-Host ("  built in {0:N1} s" -f $timer.Elapsed.TotalSeconds)
    $timer.Restart()
    $run = Invoke-TimedProgram $exe 90
    $result = $run.Code
    $run.Text -split "`r?`n" | Where-Object { $_ -and ($result -or $_ -notmatch '^GPU \[|^GPU: |^GPU compatibility|^Stage') } | ForEach-Object { Write-Host $_ }
    if ($result) { Write-Host "  [FAIL] the test exited with $result" -ForegroundColor Red }
    Write-Host ("  ran in {0:N1} s" -f $timer.Elapsed.TotalSeconds)
    if ($result) { exit 1 }

    $scheduler = 'gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp'
    $compat = 'gpu/shadps4/video_core/renderer_vulkan/vk_gpu_compat.h'
    $cache = 'gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp'
    $layout = 'gpu/shadps4/video_core/buffer_cache/arena_layout.h'
    $mutations = @(
        @{ Name = 'the profile keeps Dynamic Rendering'; File = 'gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp'; Old = '        classic_render_pass = true;'; New = '' },
        @{ Name = 'the profile keeps every extension'; File = $compat; Old = '    return std::find(IntelGen9DeviceExtensions.begin(), IntelGen9DeviceExtensions.end(), name) !='; New = '    return true || std::find(IntelGen9DeviceExtensions.begin(), IntelGen9DeviceExtensions.end(), name) !=' },
        @{ Name = 'classic clear values follow the bound order, not the attachment index'; File = $scheduler; Old = '        clears[index] = {'; New = '        clears[i] = {' },
        @{ Name = 'classic color views are packed without the attachment map'; File = $scheduler; Old = '                    views[indices.colors[i]] = new_state.color_attachments[i].image_view;'; New = '                    views[i] = new_state.color_attachments[i].image_view;' },
        @{ Name = 'flat P0 reads the first vertex on the barycentric route'; File = 'gpu/shadps4/shader_recompiler/frontend/translate/vector_interpolation.cpp'; Old = 'const bool flat_p0 = attr.is_flat && src_select == 2 && interp.primary != Qualifier::PerVertex;'; New = 'const bool flat_p0 = false;' },
        @{ Name = 'the packed vertex decode misplaces the exponent'; File = 'gpu/shadps4/shader_recompiler/backend/spirv/emit_spirv_context_get_set.cpp'; Old = 'ctx.ConstU32(15u - width)'; New = 'ctx.ConstU32(14u - width)' },
        @{ Name = 'the packed vertex decode swaps the red and green fields'; File = 'gpu/shadps4/shader_recompiler/backend/spirv/emit_spirv_context_get_set.cpp'; Old = 'ctx.ConstU32(comp * 11u)'; New = 'ctx.ConstU32((comp ^ (comp < 2 ? 1u : 0u)) * 11u)' },
        @{ Name = 'the profile is not a legacy Intel driver'; File = 'gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp'; Old = '        emulated_intel_gen9 ||'; New = '        false ||' },
        @{ Name = 'the profile keeps sparse arenas'; File = $layout; Old = 'return legacy_intel && !sparse_requested ?'; New = 'return false ?' },
        @{ Name = 'every GPU loses sparse arenas'; File = $layout; Old = 'return legacy_intel && !sparse_requested ?'; New = 'return !sparse_requested ?' },
        @{ Name = 'the buffer cache ignores the legacy Intel driver'; File = $cache; Old = 'instance.IsSparseBufferBindingSupported(), instance.IsLegacyIntelWindows());'; New = 'instance.IsSparseBufferBindingSupported(), false);' },
        @{ Name = 'the profile takes dynamic vertex input'; File = 'gpu/shadps4/video_core/renderer_vulkan/vk_vertex_input_route.h'; Old = 'if (device.legacy_intel_windows) {'; New = 'if (false) {' },
        @{ Name = 'the arena upload is skipped: only the accented letters remain'; File = $cache; Old = '        runtime.CopyBuffer(src_buffer, arena, copies);'; New = '' },
        @{ Name = 'a 16 KiB mesh leaves the stream buffer'; File = $cache; Old = 'size <= STREAM_THRESHOLD'; New = 'size < STREAM_THRESHOLD' },
        @{ Name = 'a CPU write never uploads again'; File = $cache; Old = '    memory_tracker->InvalidateRegion('; New = '    if (false) memory_tracker->InvalidateRegion(' },
        @{ Name = 'sparse residency is never bound'; File = $cache; Old = "            .memory = device_memory,`n            .memoryOffset = memory_offset,"; New = '            .memoryOffset = memory_offset,' },
        @{ Name = 'a merged sparse arena drops the memory already bound'; File = $cache; Old = '        bind->binds.push_back(vk::SparseMemoryBind{'; New = '        if (false) bind->binds.push_back(vk::SparseMemoryBind{' },
        @{ Name = 'a resident merge copies nothing'; File = $layout; Old = '                ops.Copy(*source, *target, block, chunk_end);'; New = '' },
        @{ Name = 'a binding resolved before a merge is not followed'; File = $layout; Old = 'if (std::find(replaced.begin(), replaced.end(), arena) == replaced.end()) {'; New = 'if (true) {' },
        @{ Name = 'downloaded GPU writes never reach guest memory'; File = $cache; Old = '        memory->TryWriteBacking('; New = '        if (false) memory->TryWriteBacking(' },
        @{ Name = 'R8 sRGB falls back to a signed format'; File = 'gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp'; Old = '                return vk::Format::eR8Unorm;'; New = '                return vk::Format::eR8Snorm;' },
        @{ Name = 'R8G8 sRGB falls back to a signed format'; File = 'gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp'; Old = '                return vk::Format::eR8G8Unorm;'; New = '                return vk::Format::eR8G8Snorm;' },
        @{ Name = 'v0.1.2: the inactive depth or stencil aspect is discarded'; File = $scheduler; Old = '            GpuCompat::PreserveCombinedDepthStencil(pass.depth_stencil);'; New = ''; Evidence = $true }
    )
    $detected = 0
    $required = 0
    $plans = foreach ($mutation in $mutations) {
        $work = Join-Path $temp ('mut_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
        & $newWorkspace $work
        Edit-WorkspaceText (Join-Path $work $mutation.File) $mutation.Old $mutation.New
        & $plan $work $sources $base $mutation.File
    }
    $broken = @(Invoke-CompilerJobs @($plans | ForEach-Object { $_.Compiles }) -Timeout 240 -ExitCodeOnly)
    if (-not $broken.Count) { $broken = @(Invoke-CompilerJobs @($plans | ForEach-Object { $_.Link }) -ExitCodeOnly) }
    if ($broken.Count) { $broken | Out-Host; throw 'a mutation did not build' }
    $runs = @(Invoke-TimedPrograms @($plans | ForEach-Object { $_.Exe }) -Seconds 90 -AtOnce 4)
    for ($i = 0; $i -lt $mutations.Count; $i++) {
        $mutation = $mutations[$i]
        $failed = $runs[$i].Code -ne 0 -and -not (Test-CrashOnly $runs[$i].Code $runs[$i].Text)
        $lines = @($runs[$i].Text -split "`r?`n" | Where-Object { $_ -match '\[fail\]' } | Select-Object -First 3)
        if ($failed -and -not $lines) { $lines = @("exit code $($runs[$i].Code)") }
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
