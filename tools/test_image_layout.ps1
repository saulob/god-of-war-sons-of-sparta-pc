# View formats declared for the game's images (tests/image_layout_tests.cpp): the list, the switch, the layout a tiled
# Adreno driver derives from it and the renderer's use of it, plus mutated copies that must fail. No window, GPU or game.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_host_test.ps1')

$vk = 'gpu/shadps4/video_core/renderer_vulkan'
$formats = 'gpu/shadps4/video_core/texture_cache/view_formats.h'
$image = 'gpu/shadps4/video_core/texture_cache/image.cpp'
$runtime = "$vk/vk_runtime.cpp"
$presenter = "$vk/vk_presenter.cpp"
$instance = "$vk/vk_instance.cpp"

$mutations = @(
    @{ Name = 'a view outside the list is accepted'; File = $formats; Old = 'return Any() || Holds(format);'; New = 'return Any() || Holds(format) || true;' },
    @{ Name = 'a full list refuses the formats it could not hold'; File = $formats; Old = "                overflowed = true;`n                count = 0;"; New = '                overflowed = true;' },
    @{ Name = 'an overflowed list starts over'; File = $formats; Old = 'if (overflowed || added == vk::Format::eUndefined'; New = 'if (added == vk::Format::eUndefined' },
    @{ Name = 'the sRGB form of RGBA8 is not declared'; File = $formats; Old = "        std::pair{vk::Format::eR8G8B8A8Unorm, vk::Format::eR8G8B8A8Srgb},`n"; New = '' },
    @{ Name = 'a driver without format lists gets one'; File = $formats; Old = "    if (!list_supported) {`n        return false;`n    }`n"; New = "    (void)list_supported;`n" },
    @{ Name = 'the list does not reach the driver'; File = $image; Old = 'image_ci_unsafe.pNext = &format_list;'; New = '' },
    @{ Name = 'storage use is asked for up front again'; File = $image; Old = 'backing_usage &= ~vk::ImageUsageFlagBits::eStorage;'; New = '' },
    @{ Name = 'an undeclared view is created without recreating the image'; File = $image; Old = 'runtime->ExtendBacking(this, view_info.is_storage);'; New = '' },
    @{ Name = 'a backing with other samples loses the list'; File = $runtime; Old = 'new_backing->image.Create(new_image_ci, image->view_formats.List());'; New = 'new_backing->image.Create(new_image_ci);' },
    @{ Name = 'a recreated image loses its contents'; File = $runtime; Old = 'cmdbuf.copyImage(src, vk::ImageLayout::eTransferSrcOptimal, dst,'; New = 'Drop(src, vk::ImageLayout::eTransferSrcOptimal, dst,' },
    @{ Name = 'the presenter asks for a BGRA view again'; File = $presenter; Old = 'view_info.format = swapped;'; New = '' },
    @{ Name = 'desktop images change layout'; File = $instance; Old = 'constexpr bool PlatformDefault = false;'; New = 'constexpr bool PlatformDefault = true;' }
)
$code = Invoke-HostMutationTest -Name 'image_layout' -Root $root -Test 'tests/image_layout_tests.cpp' `
    -Copy @($formats, "$vk/vk_common.h", $image, $runtime, $presenter, $instance) -Mutations $mutations
exit $code
