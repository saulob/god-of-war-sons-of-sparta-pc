# Draws that share a render pass, the image collector's reading of memory, the sleeping wait for the draw recording
# thread, GPU frame times and SMAA's output format (tests/pass_merge_tests.cpp), plus mutated copies that must fail. No
# window, GPU or game.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_host_test.ps1')

$vk = 'gpu/shadps4/video_core/renderer_vulkan'
$merge = "$vk/vk_pass_merge.h"
$smaaOutput = "$vk/host_passes/smaa_output.h"
$smaa = "$vk/host_passes/smaa_pass.cpp"
$pressure = 'gpu/shadps4/video_core/texture_cache/gc_pressure.h'
$cache = 'gpu/shadps4/video_core/texture_cache/texture_cache.cpp'
$switch = 'gpu/shim/dcp_switch.h'
$gate = 'gpu/shim/dcp_drain_gate.h'
$time = 'gpu/shim/dcp_gpu_time.h'
$instance = "$vk/vk_instance.cpp"
$rasterizer = "$vk/vk_rasterizer.cpp"
$scheduler = "$vk/vk_scheduler.cpp"
$pipe = "$vk/vk_draw_pipe.h"
$frameTime = "$vk/vk_gpu_frame_time.cpp"
$warmup = "$vk/vk_pipeline_serialization.cpp"
$liverpool = 'gpu/shadps4/video_core/amdgpu/liverpool.cpp'

$mutations = @(
    @{ Name = 'a draw joins a pass of another size'; File = $merge; Old = 'if (next.width != open.width || next.height != open.height ||'; New = 'if (next.height != open.height ||' },
    @{ Name = 'a target read by the draw stays attached'; File = $merge; Old = '(have.samples == vk::SampleCountFlagBits::e1 && untouched(slot));'; New = '(have.samples == vk::SampleCountFlagBits::e1 || untouched(slot));' },
    @{ Name = 'a draw without targets joins'; File = $merge; Old = "DepthSlot) &&`n           shares_target;"; New = "DepthSlot);" },
    @{ Name = 'a target compared by its view only'; File = $merge; Old = 'return std::memcmp(&have, &want, sizeof(have)) == 0;'; New = 'return have.image_view == want.image_view;' },
    @{ Name = 'the clears of a pass are kept'; File = $merge; Old = '        color.is_clear = 0;'; New = '' },
    @{ Name = 'a draw that writes depth shares the read-only layout'; File = $merge; Old = 'const bool shared = !writes && ('; New = 'const bool shared = (' },
    @{ Name = 'every depth draw changes the layout again'; File = $merge; Old = 'sampled || current == SharedReadDepth()'; New = 'true' },
    @{ Name = 'the shader read of a depth target not covered'; File = $merge; Old = 'vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eDepthStencilAttachmentRead};'; New = 'vk::AccessFlagBits2::eDepthStencilAttachmentRead};' },
    @{ Name = 'a barrier for a sampled target counted as another'; File = $merge; Old = 'cause = std::min(cause, PassEnd::Sampled);'; New = '' },
    @{ Name = 'the desktop changes too'; File = $switch; Old = 'return Choose(false, override_value);'; New = 'return Choose(true, override_value);' },
    @{ Name = 'an override is ignored'; File = $switch; Old = "return override_value[0] == '1';"; New = 'return platform_default;' },
    @{ Name = 'the waiter is never woken'; File = $gate; Old = 'passed.fetch_add(1, std::memory_order_seq_cst);'; New = '' },
    @{ Name = 'overlapping command buffers count twice'; File = $time; Old = 'const std::uint64_t from = std::max(begin, reached);'; New = 'const std::uint64_t from = begin;' },
    @{ Name = 'a wrapped counter gives a huge time'; File = $time; Old = 'return (end - begin) & (bits >= 64 ? ~0ull : (1ull << bits) - 1);'; New = 'return end - begin + 0 * bits;' },
    @{ Name = 'room in the allocator counts as in use'; File = $pressure; Old = 'return held - std::min(held, free_in_blocks);'; New = 'return held + 0 * free_in_blocks;' },
    @{ Name = 'images needed again hold the collector back under pressure'; File = $pressure; Old = 'pressured ? 80 : returned ? 640 : 160'; New = 'returned ? 640 : pressured ? 80 : 160' },
    @{ Name = 'an image that came back counts every time'; File = $pressure; Old = 'slot == key && (slot = 0, true)'; New = 'slot == key' },
    @{ Name = 'neighbouring images share slots'; File = $pressure; Old = '        key = (key ^ (key >> 33)) * 0xC4CEB9FE1A85EC53ull;'; New = '' },
    @{ Name = 'linear values stored in eight linear bits'; File = $smaaOutput; Old = 'return vk::Format::eR8G8B8A8Srgb;'; New = 'return vk::Format::eR8G8B8A8Unorm;' },
    @{ Name = 'the desktop output loses its half floats'; File = $smaaOutput; Old = 'if (compact) {'; New = 'if (compact || true) {' },
    @{ Name = 'the old blend pipeline destroyed while in use'; File = $smaa; Old = 'DeferDestroy(scheduler, std::move(pipelines[2]));'; New = 'pipelines[2].reset();' },
    @{ Name = 'attachments left out without the driver extension'; File = $rasterizer; Old = '!instance.IsUnusedAttachmentsSupported() ||'; New = '' },
    @{ Name = 'a draw joins a pass of images freed since'; File = $rasterizer; Old = "pass_images.serial != scheduler.PassSerial() ||`n        pass_images.generation != texture_cache.RegistryGeneration()) {"; New = 'pass_images.serial != scheduler.PassSerial()) {' },
    @{ Name = 'the state of a pass keeps its clears'; File = $scheduler; Old = 'open_state = PassMerge::WithoutClears(new_state);'; New = 'open_state = new_state;' },
    @{ Name = 'freed images still count for eviction'; File = $cache; Old = 'free_block_memory = instance.GetFreeBlockMemory();'; New = '' },
    @{ Name = 'the critical limit ignores held memory'; File = $cache; Old = 'in_use() < trigger_gc_memory && total_used_memory < critical_gc_memory'; New = 'in_use() < trigger_gc_memory' },
    @{ Name = 'stage B publishes without waking the sleeper'; File = $pipe; Old = 'drain_gate.Consume(consumed, at);'; New = 'consumed.store(at);' },
    @{ Name = 'GPU times waited for'; File = $frameTime; Old = 'vk::QueryResultFlagBits::e64)'; New = 'vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWait)' },
    @{ Name = 'a stopped warm-up pumped'; File = $warmup; Old = '        idle_pump = false;'; New = '' },
    @{ Name = 'the warm-up pumped under the lock of the queue'; File = $liverpool; Old = "                lk.unlock();`n                const bool more"; New = '                const bool more' },
    @{ Name = 'the driver feature not asked for'; File = $instance; Old = "            .dynamicRenderingUnusedAttachments &&`n"; New = '' }
)
$code = Invoke-HostMutationTest -Name 'pass_merge' -Root $root -Test 'tests/pass_merge_tests.cpp' `
    -Copy @($merge, "$vk/vk_render_state.h", "$vk/vk_common.h", "$vk/vk_runtime.cpp", $smaaOutput, $smaa, $pressure, $cache, $switch, $gate, $time,
        'gpu/shim/dcp_toggles.h', 'gpu/shadps4/common/types.h', $instance, $rasterizer, $scheduler, $pipe, $frameTime, $warmup,
        $liverpool) -Mutations $mutations
exit $code
