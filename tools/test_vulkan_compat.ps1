# Headless proof of the Vulkan 1.1/1.2/1.3 compatibility profiles on the production headers (tests/vulkan_compat_tests.cpp):
# negotiation, extension equivalents, fallbacks on the Mali-G57 (realme 10) and Turnip fixtures, synchronization2
# conversion, render pass emulation, BC fallbacks, and the wiring in the renderer, the launcher check and both build
# systems, plus mutated copies that must fail. No window, GPU, launcher or game.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_host_test.ps1')

$vk = 'gpu/shadps4/video_core/renderer_vulkan'
$compat = 'gpu/shim/dcp_vulkan_compat.h'
$instance = "$vk/vk_instance.cpp"
$device = "$vk/vk_compat_device.cpp"
$cache = "$vk/vk_pipeline_cache.cpp"
$rasterizer = "$vk/vk_rasterizer.cpp"
$list = 'gpu/shim/dcp_gpu_list.cpp'
$gpuCmake = 'gpu/CMakeLists.txt'
$androidCmake = 'android/native/gpu.cmake'
$bc = 'gpu/shadps4/video_core/texture_cache/bc_decoder.cpp'
$platform = "$vk/vk_platform.cpp"
$androidLoader = 'android/native/vulkan_loader.cpp'
$androidPad = 'android/native/runtime_pad_android.c'

$mutations = @(
    @{ Name = 'Auto never falls back to Vulkan 1.1'; File = $compat; Old = 'for (const Profile profile : {Profile::Vulkan13, Profile::Vulkan12, Profile::Vulkan11}) {'; New = 'for (const Profile profile : {Profile::Vulkan13, Profile::Vulkan12}) {' },
    @{ Name = 'resident arenas are Android-only again'; File = $device; Old = "    info.allow_committed_arenas = true;`n"; New = "#ifdef __ANDROID__`n    info.allow_committed_arenas = true;`n#endif`n" },
    @{ Name = 'the profile override reads the Dragon variable'; File = $device; Old = 'std::getenv("SOS_VULKAN_PROFILE")'; New = 'std::getenv("DCP_VULKAN_PROFILE")' },
    @{ Name = 'the 1.3 profile drops its push descriptor requirement'; File = $instance; Old = "    if (modern) {`n        ASSERT_MSG(add_extension(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME),"; New = "    if (false) {`n        ASSERT_MSG(add_extension(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME)," },
    @{ Name = 'compatibility caches share the 1.3 folder'; File = $instance; Old = 'Storage::DataBase::SetNamespace(VulkanCompat::CacheNamespace(compat) + DriverCacheSuffix() +'; New = 'Storage::DataBase::SetNamespace(DriverCacheSuffix() +' },
    @{ Name = 'Intel Gen9 emulation no longer reaches the negotiation'; File = $instance; Old = '    drop_emulated_extensions(device_info.extensions);'; New = '' },
    @{ Name = 'maintenance5 is enabled with render passes'; File = $instance; Old = 'maintenance_5 = !render_passes && add_extension(VK_KHR_MAINTENANCE_5_EXTENSION_NAME);'; New = 'maintenance_5 = add_extension(VK_KHR_MAINTENANCE_5_EXTENSION_NAME);' },
    @{ Name = 'the device fault feature is not chained on 1.2 and 1.1'; File = $instance; Old = "    if (device_fault) {`n        add(fault);`n    }"; New = '' },
    @{ Name = 'the shader target ignores the profile'; File = $cache; Old = '.supported_spirv = instance.GetCompatDecision().Modern() ? SpirvVersion1_6'; New = '.supported_spirv = true ? SpirvVersion1_6' },
    @{ Name = 'the indirect count fallback is skipped'; File = $rasterizer; Old = 'count_address != 0 && instance.IsDrawIndirectCountSupported();'; New = 'count_address != 0;' },
    @{ Name = 'the launcher check requires Vulkan 1.3 again'; File = $list; Old = 'if (version < MinimumVulkanApiVersion) {'; New = 'if (version < TargetVulkanApiVersion) {' },
    @{ Name = 'the desktop build drops the compatibility shaders'; File = $gpuCmake; Old = '--target-env vulkan1.1 -o ${OUT_COMPAT} --vn ${SYMBOL}_COMPAT'; New = '--target-env vulkan1.3 -o ${OUT_COMPAT} --vn ${SYMBOL}_COMPAT' },
    @{ Name = 'the Android build drops the compatibility shaders'; File = $androidCmake; Old = '"-DCOMPAT_HEADER=${SHADER_NAME}_compat.h"'; New = '' },
    @{ Name = 'the fault shader stores 64-bit addresses again'; File = 'gpu/shadps4/video_core/host_shaders/fault_buffer_process.comp'; Old = 'download_buffer32[store_index * 2u + 1u] = address.y;'; New = 'download_buffer32[store_index * 2u + 1u] = address.y; uint64_t wide = 0;' },
    @{ Name = 'a full fault report drops the remaining pages'; File = 'gpu/shadps4/video_core/host_shaders/fault_buffer_process.comp'; Old = 'fault_buffer[id] |= word;'; New = '' },
    @{ Name = 'deferred faults wait for another fault pass'; File = $rasterizer; Old = 'if (fault_process_pending || buffer_cache.HasDeferredFaults()) {'; New = 'if (fault_process_pending) {' },
    @{ Name = 'fault bits are marked without an atomic'; File = 'gpu/shadps4/shader_recompiler/backend/spirv/emit_spirv_bda.cpp'; Old = 'module.OpAtomicOr('; New = 'module.OpBitwiseOr(' },
    @{ Name = 'the renderer loads its own Vulkan loader on Android'; File = $platform; Old = "        dcp_vulkan_driver_gipa(driver_error, sizeof(driver_error)));"; New = '        nullptr);' },
    @{ Name = 'the Android loader opens libvulkan itself'; File = $androidLoader; Old = 'dcp_vulkan_driver_gipa(reason, sizeof(reason))'; New = 'dlopen("libvulkan.so", 2)' },
    @{ Name = 'the Android pad does not feed the GPU selector'; File = $androidPad; Old = "    dcpgpu_choice_set_input(list_buttons);`n"; New = '' },
    @{ Name = 'byte tiling ignores missing 8-bit storage'; File = 'gpu/shadps4/video_core/texture_cache/tile_manager.cpp'; Old = 'return force_word_access || !instance.IsStorageBuffer8BitSupported();'; New = 'return force_word_access;' },
    @{ Name = 'the word tiler stores without an atomic'; File = 'gpu/shadps4/video_core/host_shaders/tiling.comp'; Old = 'atomicOr(tiled_data[tiled_index / TEXELS_PER_WORD], value << shift);'; New = 'tiled_data[tiled_index / TEXELS_PER_WORD] = value << shift;' }
)
$hostShaders = @('buffer_multi_copy.comp', 'color_to_ms_depth.frag', 'depth_resample.frag', 'fs_tri.vert', 'ms_image_blit.frag',
    'post_process.frag', 'tiling.comp', 'fault_buffer_process.comp') | ForEach-Object { "gpu/shadps4/video_core/host_shaders/$_" }
$code = Invoke-HostMutationTest -Name 'vulkan_compat' -Root $root -Test 'tests/vulkan_compat_tests.cpp' -Sources @($bc) `
    -Copy (@($compat, "$vk/vk_compat_render_pass.h", "$vk/vk_compat_sync.h", "$vk/vk_gpu_compat.h", "$vk/vk_common.h",
        'gpu/shadps4/video_core/texture_cache/bc_decoder.h', $bc, 'gpu/shadps4/common/types.h', $instance, $device, $cache,
        "$vk/vk_pipeline_serialization.cpp", "$vk/vk_vertex_input_state.cpp", $rasterizer, "$vk/vk_runtime.cpp", 'gpu/shadps4/video_core/cache_storage.cpp',
        'gpu/shadps4/video_core/texture_cache/texture_cache.cpp', 'gpu/shadps4/shader_recompiler/backend/spirv/emit_spirv.cpp',
        'gpu/shadps4/shader_recompiler/recompiler.cpp', 'gpu/shadps4/shader_recompiler/frontend/translate/translate.cpp',
        'gpu/shadps4/shader_recompiler/ir/passes/resource_patching_pass.cpp',
        'gpu/shadps4/shader_recompiler/ir/passes/shader_info_collection_pass.cpp',
        'gpu/shadps4/shader_recompiler/backend/spirv/emit_spirv_context_get_set.cpp',
        'gpu/shadps4/video_core/host_shaders/AddShaderHeaderInclude.cmake', $gpuCmake, $androidCmake, $list,
        'gpu/shim/dcpgpu.cpp', 'gpu/shim/dcp_settings.cpp', 'gpu/shim/dcp_options_menu.h', 'launcher/settings.cpp',
        'launcher/launcher.cpp', 'android/native/vulkan_probe.cpp', 'android/native/game_boot.c', 'src/dcpgpu.h', $platform, $androidLoader, $androidPad,
        'src/loader.c', 'gpu/shadps4/shader_recompiler/profile.h', 'gpu/shadps4/video_core/buffer_cache/fault_report.h',
        'gpu/shadps4/video_core/buffer_cache/fault_manager.cpp', 'gpu/shadps4/video_core/buffer_cache/buffer.cpp',
        'gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp', 'gpu/shadps4/video_core/buffer_cache/buffer_cache.h',
        'gpu/shadps4/shader_recompiler/backend/spirv/spirv_emit_context.cpp',
        'gpu/shadps4/shader_recompiler/backend/spirv/emit_spirv_bda.cpp', 'gpu/shadps4/video_core/texture_cache/tile_manager.cpp',
        'gpu/shadps4/video_core/host_shaders/CMakeLists.txt') + $hostShaders) -Mutations $mutations
exit $code
