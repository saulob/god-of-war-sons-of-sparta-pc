// The view formats an image is declared with (video_core/texture_cache/view_formats.h), the layout a tiled Adreno driver
// gives such an image, and the renderer's use of them. No Vulkan device is used.
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <span>
#include <sstream>
#include <string>

#include "video_core/texture_cache/view_formats.h"

#define SOS_STRING_(x) #x
#define SOS_STRING(x) SOS_STRING_(x)

namespace {

using VideoCore::DeclareViewFormats;
using VideoCore::RedBlueSwapped;
using VideoCore::TransferSibling;
using VideoCore::ViewFormats;
using enum vk::Format;

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const char* label) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("  [fail] %s\n", label);
    }
}

std::string Source(const char* relative) {
    std::ifstream in(std::filesystem::path(SOS_STRING(SOS_SOURCE_DIR)) / relative, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    std::string text = out.str();
    std::erase(text, '\r');
    return text;
}

bool InOrder(const std::string& text, std::initializer_list<const char*> parts) {
    std::size_t at = 0;
    for (const char* part : parts) {
        at = text.find(part, at);
        if (at == std::string::npos) {
            return false;
        }
        at += std::string(part).size();
    }
    return true;
}

/// The body of a function up to the closing brace in the first column.
std::string Body(const std::string& text, const char* signature) {
    const std::size_t begin = text.find(signature);
    return begin == std::string::npos ? "" : text.substr(begin, text.find("\n}\n", begin) - begin);
}

// Mesa's Turnip on Adreno 6xx (tu_image.cc, ubwc_possible and tu_image_init), for the 32-bit colour formats games
// render to: a mutable image without a usable format list, or with formats of both channel orders, loses its tiling.
enum class Layout { Linear, Tiled, Compressed };

bool Swapped(vk::Format format) {
    return format == eB8G8R8A8Unorm || format == eB8G8R8A8Srgb;
}

Layout TurnipLayout(bool is_mutable, bool storage, std::span<const vk::Format> list) {
    if (is_mutable) {
        if (list.empty()) {
            return Layout::Linear;
        }
        for (const vk::Format format : list) {
            if (Swapped(format) != Swapped(list.front())) {
                return Layout::Linear;
            }
        }
    }
    return storage ? Layout::Tiled : Layout::Compressed;
}

void TestSiblings() {
    constexpr std::array formats{eR8Unorm,           eR8G8Unorm,           eR8G8B8A8Unorm, eB8G8R8A8Unorm, eA8B8G8R8UnormPack32,
                                 eBc1RgbUnormBlock,  eBc1RgbaUnormBlock,   eBc2UnormBlock, eBc3UnormBlock, eBc7UnormBlock};
    for (const vk::Format format : formats) {
        const vk::Format sibling = TransferSibling(format);
        Check(sibling != eUndefined && sibling != format && TransferSibling(sibling) == format,
              "a format and its sRGB form name each other");
    }
    Check(TransferSibling(eR8G8B8A8Unorm) == eR8G8B8A8Srgb, "RGBA8 pairs with its sRGB form");
    Check(TransferSibling(eR16G16B16A16Sfloat) == eUndefined && TransferSibling(eD32Sfloat) == eUndefined,
          "a format without an sRGB form has no sibling");
    Check(RedBlueSwapped(eB8G8R8A8Unorm) == eR8G8B8A8Unorm && RedBlueSwapped(eB8G8R8A8Srgb) == eR8G8B8A8Srgb &&
              RedBlueSwapped(eR8G8B8A8Unorm) == eUndefined,
          "a BGRA view can be read through RGBA, and an RGBA one is left alone");
}

void TestList() {
    ViewFormats none;
    Check(none.Any() && none.Allows(eR32Uint) && none.List().empty(), "an image that declares nothing takes any view");

    ViewFormats formats{eR8G8B8A8Unorm, eR8G8B8A8Srgb};
    Check(!formats.Any() && formats.List().size() == 2 && formats.Allows(eR8G8B8A8Unorm) && formats.Allows(eR8G8B8A8Srgb),
          "the format and its sibling are declared");
    Check(!formats.Allows(eR32Uint), "a format outside the list is refused");
    formats.Add(eR8G8B8A8Srgb, eUndefined);
    Check(formats.List().size() == 2, "a declared format is not listed twice, an undefined one never");
    formats.Add(eR32Uint, eUndefined);
    Check(formats.List().size() == 3 && formats.Allows(eR32Uint), "an added format is declared from then on");

    for (const vk::Format format : {eR32Sint, eR32Sfloat, eR16G16Uint, eR16G16Sint, eR16G16Unorm}) {
        formats.Add(format, eUndefined);
    }
    Check(formats.List().size() == ViewFormats::Capacity, "the list fills up");
    formats.Add(eR16G16Snorm, eUndefined);
    Check(formats.Any() && formats.List().empty() && formats.Allows(eR16G16Snorm) && formats.Allows(eA2B10G10R10UnormPack32),
          "an image with more formats than the list holds takes any view");
    formats.Add(eR8G8B8A8Unorm, eUndefined);
    Check(formats.Any(), "and never goes back to a list that misses some");
}

void TestSwitch() {
    Check(DeclareViewFormats(true, true, nullptr) && !DeclareViewFormats(true, false, nullptr), "the platform decides by default");
    Check(!DeclareViewFormats(true, true, "0") && DeclareViewFormats(true, false, "1"), "the switch overrides the platform");
    Check(DeclareViewFormats(true, true, "") && DeclareViewFormats(true, true, "01") && !DeclareViewFormats(true, false, "yes"),
          "any other value keeps the platform's choice");
    Check(!DeclareViewFormats(false, true, nullptr) && !DeclareViewFormats(false, true, "1"),
          "a driver without format lists never gets one");
}

void TestLayouts() {
    Check(TurnipLayout(true, true, {}) == Layout::Linear, "undeclared view formats cost a render target its tiling");
    ViewFormats formats{eR8G8B8A8Unorm, TransferSibling(eR8G8B8A8Unorm)};
    Check(TurnipLayout(true, false, formats.List()) == Layout::Compressed, "a declared render target is tiled and compressed");
    Check(TurnipLayout(true, true, formats.List()) == Layout::Tiled, "storage use costs the compression only");
    formats.Add(eB8G8R8A8Unorm, TransferSibling(eB8G8R8A8Unorm));
    Check(TurnipLayout(true, false, formats.List()) == Layout::Linear,
          "a BGRA view of an RGBA image costs it the tiling, so the presenter must not ask for one");
    Check(TurnipLayout(false, false, {}) == Layout::Compressed, "an image that is never reinterpreted needs no list");
}

void TestWiring() {
    const std::string image = Source("gpu/shadps4/video_core/texture_cache/image.cpp");
    const std::string create = Body(image, "void UniqueImage::Create(");
    Check(InOrder(create, {"vk::ImageFormatListCreateInfo format_list{", "image_ci_unsafe.pNext = &format_list;", "vmaCreateImage("}),
          "the list reaches the driver with the image");
    const std::string constructor = Body(image, "Image::Image(");
    Check(InOrder(constructor, {"instance.DeclaresViewFormats() && !info.props.is_depth", "view_formats = {supported_format,",
                                "backing_usage &= ~vk::ImageUsageFlagBits::eStorage;", ".usage = backing_usage,",
                                "backing->image.Create(image_ci, view_formats.List());"}),
          "colour images are created with their list and without storage use");
    const std::string find_view = Body(image, "ImageView& Image::FindView(");
    Check(InOrder(find_view, {"if (!BackingAllows(view_format, view_info.is_storage)) {", "view_formats.Add(", "runtime->ExtendBacking(",
                              "slot_image_views->insert("}),
          "a view the image was not created for recreates it first");

    const std::string runtime = Source("gpu/shadps4/video_core/renderer_vulkan/vk_runtime.cpp");
    Check(Body(runtime, "void Runtime::SetBackingSamples(").find("new_backing->image.Create(new_image_ci, image->view_formats.List());") !=
              std::string::npos,
          "a backing with other samples keeps the list");
    const std::string extend = Body(runtime, "void Runtime::ExtendBacking(");
    Check(InOrder(extend, {"image_ci.usage |= vk::ImageUsageFlagBits::eStorage;", "new_backing->image.Create(image_ci, image->view_formats.List());",
                           "cmdbuf.copyImage(", "image->backing = new_backing;", "scheduler.DeferOperation(", "old_image.Destroy();"}),
          "a recreated image keeps its contents and frees the old one only after the GPU");

    const std::string presenter = Source("gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp");
    Check(InOrder(presenter, {"VideoCore::RedBlueSwapped(frame_format);", "view_info.format = swapped;",
                              "view_info.mapping.r = vk::ComponentSwizzle::eB;", "view_info.mapping.b = vk::ComponentSwizzle::eR;",
                              "image.FindView(view_info)"}),
          "the final image is read through its own channel order");

    const std::string instance = Source("gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp");
    Check(InOrder(instance, {"#ifdef __ANDROID__\n    constexpr bool PlatformDefault = true;", "#else\n    constexpr bool PlatformDefault = false;"}),
          "Android declares view formats by default and the desktop keeps its images as they were");
    Check(instance.find("getenv(\"SOS_IMAGE_LAYOUT\")") != std::string::npos &&
              instance.find("\"debug.sos.image_layout\"") != std::string::npos,
          "both switches of the comparison are read");
}

} // namespace

int main() {
    TestSiblings();
    TestList();
    TestSwitch();
    TestLayouts();
    TestWiring();
    std::printf("image layout tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
