// SPDX-License-Identifier: GPL-2.0-or-later
// Android swapchain pre-rotation without a GPU: transform choice, image and display sizes, rectangles and points in
// every quarter turn, the suboptimal policy, and the present path read from the sources.
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string>

#include "dcp_present.h"

namespace {

using namespace DcpPresent;

int g_failures = 0;

void Check(bool ok, const char* label) {
    if (!ok) {
        std::printf("FAIL: %s\n", label);
        ++g_failures;
    }
}

std::string Source(const char* relative) {
    std::ifstream file(std::string(SOS_SOURCE_DIR) + "/" + relative, std::ios::binary);
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

bool Contains(const std::string& text, const char* needle) {
    return text.find(needle) != std::string::npos;
}

bool InOrder(const std::string& text, const char* first, const char* second) {
    const size_t a = text.find(first);
    return a != std::string::npos && text.find(second, a) != std::string::npos;
}

constexpr std::uint32_t kAll = kTransformIdentity | kTransformRotate90 | kTransformRotate180 | kTransformRotate270;
constexpr std::uint32_t kTurns[] = {kTransformIdentity, kTransformRotate90, kTransformRotate180, kTransformRotate270};

bool Inside(Region r, Size area) {
    return r.x >= 0 && r.y >= 0 && std::uint64_t(r.x) + r.width <= area.width &&
           std::uint64_t(r.y) + r.height <= area.height;
}

void TestTransformChoice() {
    Check(ChoosePreTransform(kTransformRotate90, kAll, true) == kTransformRotate90, "Android follows currentTransform");
    Check(ChoosePreTransform(kTransformRotate270, kAll, true) == kTransformRotate270, "Android follows ROTATE_270");
    Check(ChoosePreTransform(kTransformRotate180, kAll, true) == kTransformRotate180, "Android follows ROTATE_180");
    Check(ChoosePreTransform(kTransformRotate90, kAll, false) == kTransformIdentity, "desktop keeps identity");
    Check(ChoosePreTransform(kTransformIdentity, kAll, true) == kTransformIdentity, "an upright surface stays identity");
    Check(ChoosePreTransform(kTransformRotate270, kTransformIdentity, true) == kTransformIdentity,
          "an unsupported rotation falls back to identity");
    Check(ChoosePreTransform(0x10, kAll | 0x10, true) == kTransformIdentity, "a mirror transform is never applied");
    Check(ChoosePreTransform(kTransformRotate90, kTransformRotate90, false) == kTransformRotate90,
          "a surface without identity keeps its own transform");
    Check(!IsPlainRotation(0x10) && !IsPlainRotation(0) && IsPlainRotation(kTransformRotate180), "plain rotations");
}

void TestSizes() {
    const Size landscape{2161, 1080}; // Realme RMX3630
    const Size portrait{1080, 2400};
    Check(SwapchainImageSize(landscape, kTransformRotate90) == Size{1080, 2161}, "90: the image is portrait");
    Check(SwapchainImageSize(landscape, kTransformRotate270) == Size{1080, 2161}, "270: the image is portrait");
    Check(SwapchainImageSize(landscape, kTransformRotate180) == landscape, "180 keeps the axes");
    Check(SwapchainImageSize(landscape, kTransformIdentity) == landscape, "identity keeps the axes");
    Check(SwapchainImageSize(portrait, kTransformRotate90) == Size{2400, 1080}, "a portrait display turns landscape");
    for (const std::uint32_t t : kTurns) {
        Check(SwapchainImageSize(SwapchainImageSize(landscape, t), t) == landscape, "turning twice gives the display");
    }
}

void TestRegions() {
    const Size display{2161, 1080};
    const Region letterbox = DestinationRegion({1920, 1080}, display, false);
    Check(letterbox == Region{120, 0, 1920, 1080}, "16:9 in 2161x1080 letterboxes at x=120");
    Check(OrientRegion(letterbox, display, kTransformRotate90) == Region{0, 120, 1080, 1920}, "90 region");
    Check(OrientRegion(letterbox, display, kTransformRotate270) == Region{0, 121, 1080, 1920}, "270 region");
    Check(OrientRegion(letterbox, display, kTransformRotate180) == Region{121, 0, 1920, 1080}, "180 region");
    Check(OrientRegion(letterbox, display, kTransformIdentity) == letterbox, "identity region");
    // Every destination the presenter can produce lands inside the turned image: game frame, stream, stretch.
    for (const Size shown : {Size{1920, 1080}, Size{1280, 720}, Size{960, 720}, Size{2560, 1080}}) {
        for (const bool stretch : {false, true}) {
            for (const Size area : {display, Size{1080, 2400}, Size{1920, 1080}}) {
                const Region dst = DestinationRegion(shown, area, stretch);
                for (const std::uint32_t t : kTurns) {
                    const Region r = OrientRegion(dst, area, t);
                    Check(Inside(r, SwapchainImageSize(area, t)), "a turned destination stays inside the image");
                    Check(std::uint64_t(r.width) * r.height == std::uint64_t(dst.width) * dst.height,
                          "a turned destination keeps its area (no stretch)");
                }
            }
        }
    }
    // A stream of another shape keeps its proportions under rotation: only the axes swap.
    const Region stream = DestinationRegion({1280, 720}, display, false);
    const Region turned = OrientRegion(stream, display, kTransformRotate90);
    Check(turned.width == stream.height && turned.height == stream.width, "the Remote Play picture keeps its shape");
}

void TestPoints() {
    const Size display{2161, 1080};
    for (const std::uint32_t t : kTurns) {
        const Region corner = OrientRegion(Region{100, 40, 0, 0}, display, t);
        const PointF p = OrientPoint(PointF{100.0f, 40.0f}, display, t);
        Check(p.x == float(corner.x) && p.y == float(corner.y), "a point maps as a zero-size region");
    }
    const PointF top_left = OrientPoint(PointF{0.0f, 0.0f}, display, kTransformRotate90);
    Check(top_left.x == 1080.0f && top_left.y == 0.0f, "90: the display's top left is the image's top right");
    const PointF bottom_right = OrientPoint(PointF{2161.0f, 1080.0f}, display, kTransformRotate270);
    Check(bottom_right.x == 1080.0f && bottom_right.y == 0.0f, "270: the display's bottom right is the image's top right");
    Check(PreRotateMode(kTransformIdentity) == 0u && PreRotateMode(kTransformRotate90) == 1u &&
              PreRotateMode(kTransformRotate180) == 2u && PreRotateMode(kTransformRotate270) == 3u &&
              PreRotateMode(0x10) == 0u,
          "shader rotation modes");
}

void TestSuboptimalPolicy() {
    const Size display{2161, 1080};
    Check(!SuboptimalNeedsRecreate(2161, 1080, kTransformRotate90, display, kTransformRotate90),
          "a matching pre-rotation is kept (no recreation every frame)");
    Check(SuboptimalNeedsRecreate(1080, 2161, kTransformRotate90, display, kTransformRotate90), "a new size recreates");
    Check(SuboptimalNeedsRecreate(2161, 1080, kTransformRotate270, display, kTransformRotate90),
          "a new orientation recreates");
    Check(!SuboptimalNeedsRecreate(UINT32_MAX, UINT32_MAX, kTransformRotate90, display, kTransformRotate90),
          "an undefined extent alone does not recreate");
    Check(!SuboptimalNeedsRecreate(2161, 1080, 0x10, display, kTransformRotate90), "a mirror report does not recreate");
}

// The parameter types of the list opened at `open`: names and spacing dropped.
std::string ParameterTypes(const std::string& source, size_t open) {
    std::string types, parameter;
    const auto flush = [&] {
        while (!parameter.empty() && parameter.back() == ' ') parameter.pop_back();
        size_t name = parameter.size();
        while (name > 0 && (std::isalnum(static_cast<unsigned char>(parameter[name - 1])) || parameter[name - 1] == '_')) --name;
        if (name > 0 && name < parameter.size() && parameter[name - 1] == ' ') parameter.erase(name - 1);
        if (const size_t pointer = parameter.find("(*"); pointer != std::string::npos)
            parameter.erase(pointer + 2, parameter.find(')', pointer) - pointer - 2);
        types += parameter + ";";
        parameter.clear();
    };
    int depth = 0;
    for (size_t i = open; i < source.size(); ++i) {
        const char c = source[i];
        if (c == '(' || c == '<') ++depth;
        if (c == ')' || c == '>') --depth;
        if (depth == 0) break;
        if (i == open) continue;
        if (c == ',' && depth == 1) flush();
        else if (!std::isspace(static_cast<unsigned char>(c))) parameter += c;
        else if (!parameter.empty() && parameter.back() != ' ') parameter += ' ';
    }
    flush();
    return types;
}

// The functions of `header` that `source` does not define with the same parameter types.
std::string UndefinedOverlayFunctions(const std::string& header, const std::string& source) {
    std::string missing;
    std::istringstream lines(header);
    for (std::string line; std::getline(lines, line);) {
        const size_t open = line.find('(');
        const bool declaration = line.rfind("void ", 0) == 0 || line.rfind("bool ", 0) == 0 ||
                                 line.rfind("int ", 0) == 0 || line.rfind("u64 ", 0) == 0;
        if (!declaration || open == std::string::npos) continue;
        const std::string head = line.substr(0, open + 1);
        const std::string declared = ParameterTypes(header, header.find("\n" + head) + head.size());
        const size_t at = source.find("\n" + head);
        if (at == std::string::npos || ParameterTypes(source, at + head.size()) != declared) missing += head + " ";
    }
    return missing;
}

// One overlay is compiled for Windows, Linux and Android: it has to define what the presenter's header declares.
void TestOverlayLinkContract() {
    const std::string header = Source("gpu/shim/dcp_overlay.h");
    const std::string overlay = Source("gpu/shim/dcp_overlay_generic.cpp");
    Check(Contains(Source("gpu/CMakeLists.txt"), "shim/dcp_overlay_generic.cpp") &&
              Contains(Source("android/native/gpu.cmake"), "dcp_overlay_generic.cpp"),
          "desktop and Android compile the same overlay");
    const std::string missing = UndefinedOverlayFunctions(header, overlay);
    Check(missing.empty(), ("the compiled overlay defines its header: " + missing).c_str());
    std::string mutated = overlay;
    const size_t render = mutated.find("\nvoid Render(");
    const size_t last = mutated.find("u32 pre_transform)", render);
    Check(render != std::string::npos && last != std::string::npos, "Render takes the swapchain transform");
    if (last == std::string::npos) return;
    mutated.replace(last, 18, "int pre_transform)");
    Check(UndefinedOverlayFunctions(header, mutated) == "void Render( ",
          "a definition that differs in one parameter type is reported");
}

void TestPresentPathSources() {
    const std::string swapchain = Source("gpu/shadps4/video_core/renderer_vulkan/vk_swapchain.cpp");
    const std::string swapchain_h = Source("gpu/shadps4/video_core/renderer_vulkan/vk_swapchain.h");
    const std::string presenter = Source("gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp");
    const std::string overlay = Source("gpu/shim/dcp_overlay_generic.cpp");
    const std::string stream = Source("gpu/shim/dcp_stream_vulkan.cpp");
    const std::string platform = Source("gpu/shadps4/video_core/renderer_vulkan/vk_platform.cpp");

    Check(Contains(swapchain, "DcpPresent::ChoosePreTransform(") &&
              InOrder(swapchain, "#ifdef __ANDROID__\n    constexpr bool prefer_pre_transform = true;",
                      "constexpr bool prefer_pre_transform = false;"),
          "only Android prefers the current rotation");
    Check(InOrder(swapchain, "display_extent = vk::Extent2D{chosen.width, chosen.height};",
                  "DcpPresent::SwapchainImageSize("),
          "the image extent is the display extent turned by the transform");
    Check(Contains(swapchain, "FilterSuboptimal(AcquireResult(result))") &&
              Contains(swapchain, "FilterSuboptimal(PresentResult(result))") &&
              Contains(swapchain, "DcpPresent::SuboptimalNeedsRecreate("),
          "acquire and present filter VK_SUBOPTIMAL_KHR through the recreation policy");
    Check(Contains(swapchain, "case vk::Result::eErrorOutOfDateKHR:"), "VK_ERROR_OUT_OF_DATE_KHR still recreates");
    Check(Contains(swapchain, "Pack({display.width, display.height})"),
          "the touch area gets the upright swapchain size");
    Check(Contains(swapchain_h, "vk::Extent2D GetDisplayExtent() const") &&
              Contains(swapchain_h, "vk::SurfaceTransformFlagBitsKHR GetTransform() const"),
          "the swapchain reports its display extent and transform");
    Check(Contains(swapchain, "if (!window.WaitForSurface()) {") && Contains(platform, "if (!window_info.render_surface) {"),
          "the Realme surface wait and the null ANativeWindow guard are kept");

    Check(Contains(presenter, "const vk::Extent2D extent = swapchain.GetDisplayExtent();") &&
              Contains(presenter, "const vk::Extent2D swap_extent = swapchain.GetExtent();") &&
              Contains(presenter, "SetExpectedGameSize(s32(extent.width), s32(extent.height));"),
          "the game frame is sized from the upright picture");
    Check(Contains(presenter, "transform != DcpPresent::kTransformIdentity && EnsurePreRotatePass(swap_format)"),
          "the turned pass runs only for a real rotation");
    Check(Contains(presenter, "DcpPresent::OrientRegion(destination, {extent.width, extent.height}, transform)") &&
              Contains(presenter, "stream_watching ? stream_view.view() : frame->image_view"),
          "the game frame or the host's picture is drawn once into the turned rectangle");
    Check(Contains(presenter, "DcpOverlay::Render(cmdbuf, swapchain.ImageView(), swap_extent, extent, transform);") &&
              Contains(presenter, "static_cast<u32>(swapchain.GetTransform()));"),
          "the overlay and the loading screen turn with the picture");
    Check(Contains(presenter, "blit.dstOffsets[0].y, extent, swap_extent, transform);") &&
              Contains(presenter, "DcpPresent::OrientRegion(\n            {offset_x + s32(r.left)"),
          "the ultrawide side mask is laid out upright and turned");
    Check(Contains(presenter, "PixelDiag::LogPresentGeometry(swap_extent, swap_format, transform, extent,") &&
              Contains(presenter, "swap_extent, vk::ImageLayout::eColorAttachmentOptimal, 0, frame->id);"),
          "pixel diagnostics name the rotation and read the real image size");
    Check(Contains(presenter, "PublishLocalGame(instance.GetAllocator());") &&
              !Contains(presenter, "PublishLocalGame(instance.GetAllocator(), swapchain"),
          "Remote Play captures the upright game image, never the turned swapchain");
    Check(Contains(presenter, "DestroyPreRotatePass();"), "the pass is destroyed with the presenter");
    Check(Contains(stream, "vk::ImageUsageFlagBits::eSampled") && Contains(stream, "view_ = view.value;"),
          "the guest's picture can be sampled by the turned pass");
    Check(Contains(overlay, "OrientDrawData(ImGui::GetDrawData(), extent, display, pre_transform);") &&
              Contains(overlay, "BuildFrame(display.width, display.height, ImGui_ImplVulkan_NewFrame);"),
          "the overlay keeps upright logical coordinates (input) and turns only its vertices");
}

} // namespace

int main() {
    TestTransformChoice();
    TestSizes();
    TestRegions();
    TestPoints();
    TestSuboptimalPolicy();
    TestPresentPathSources();
    TestOverlayLinkContract();
    if (g_failures == 0) {
        std::printf("pre-rotation tests passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
