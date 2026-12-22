// Headless checks of the path from the launcher's settings to the runtime: what the video core reads from
// sons_of_sparta.ini, how each value translates (display mode, VSync, presentation, FSR, RCAS, SMAA, anisotropy, GPU,
// frame rate, title, frame counter) and where the source wires it. No window, GPU or game.
#include <chrono>
#include <deque>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "dcp_frame_pacing.h"
#include "dcp_graphics.h"
#include "dcp_overlay_box.h"
#include "dcp_present.h"
#include "dcp_settings.h"
#include "dcp_title.h"
#include "sos_window_fit.h"

namespace fs = std::filesystem;

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const std::string& name) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("  [fail] %s\n", name.c_str());
    }
}

std::string ReadFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string Source(const char* path) { return ReadFile(fs::path(SOS_SOURCE_DIR) / path); }

bool Contains(const std::string& text, const std::string& needle) { return text.find(needle) != std::string::npos; }

bool InOrder(const std::string& text, const std::string& first, const std::string& second) {
    const size_t a = text.find(first);
    return a != std::string::npos && text.find(second, a + first.size()) != std::string::npos;
}

fs::path TempFile() {
    const fs::path folder = fs::temp_directory_path() / ("sos_runtime_settings_" + std::to_string(std::rand()) + std::to_string(std::rand()));
    fs::create_directories(folder);
    return folder / "sons_of_sparta.ini";
}

void Write(const fs::path& file, const std::string& text) { std::ofstream(file, std::ios::binary) << text; }

const DcpSettings::Values& ReadValues(const std::string& text) {
    static std::deque<DcpSettings::Values> owned;
    const fs::path file = TempFile();
    Write(file, text);
    DcpSettings::Values& values = owned.emplace_back();
    Check(DcpSettings::Read(file.string(), values), "settings file is read");
    std::error_code ec;
    fs::remove_all(file.parent_path(), ec);
    return values;
}

void TestDefaults() {
    const DcpSettings::Values v;
    Check(v.display_mode == DcpGraphics::Windowed && v.vsync && v.presentation == DcpGraphics::Letterbox, "display defaults");
    Check(!v.fsr1 && v.rcas && v.rcas_strength == 75 && !v.smaa && v.anisotropy == 0, "scaling and filtering defaults");
    Check(v.frame_rate == 60 && v.monitor == 1 && !v.show_fps && !v.show_fps_title && !v.show_resolution_title,
          "gameplay defaults");
    Check(v.overlay_scale == 100 && v.overlay_corner == 1 && v.graphics_card.empty(), "overlay and card defaults");
    Check(v.window_mode_key == SDL_SCANCODE_F11, "F11 is the window mode key");
    Check(v.menu_key == SDL_SCANCODE_F10, "F10 is the Cheats menu key");
    Check(v.online_menu_key == SDL_SCANCODE_F9 && v.online_chord == 0, "F9 and L3 + R3 open the online menu");
}

void TestDisplaySettings() {
    const DcpSettings::Values& v = ReadValues(
        "display_mode = borderless\nwindow_width = 2560\nwindow_height = 1440\nmonitor = 2\nvsync = 0\n"
        "presentation = stretch\nlauncher_x = 10\nlauncher_maximized = 1\n");
    Check(v.display_mode == DcpGraphics::Borderless, "borderless is read");
    Check(v.requested_width == 2560 && v.requested_height == 1440, "window size is read");
    Check(v.monitor == 2, "monitor is read");
    Check(!v.vsync, "VSync off is read");
    Check(v.presentation == DcpGraphics::Stretch, "stretch is read");
    Check(v.display_mode.load() != DcpGraphics::Windowed && v.requested_width != 0, "launcher placement keys are not window settings");

    const DcpSettings::Values& bad = ReadValues("display_mode = sideways\nmonitor = -4\nwindow_width = 99999\npresentation = zoom\nvsync = maybe\n");
    Check(bad.display_mode == DcpGraphics::Windowed && bad.monitor == 1, "invalid display values fall back");
    Check(bad.requested_width == 16384, "window width is bounded");
    Check(bad.presentation == DcpGraphics::Letterbox && bad.vsync, "invalid presentation and VSync keep defaults");

    for (int mode = 0; mode < DcpGraphics::DisplayModeCount; ++mode) {
        Check(DcpGraphics::ParseDisplayMode(DcpGraphics::DisplayModeKeys[size_t(mode)]) == mode, "display mode key round trip");
    }
}

void TestPresentModeAndRegion() {
    using DcpPresent::Mode;
    Check(DcpPresent::ChooseMode(true, true, true) == Mode::Fifo, "VSync on is Fifo");
    Check(DcpPresent::ChooseMode(true, false, false) == Mode::Fifo, "VSync on without other modes is Fifo");
    Check(DcpPresent::ChooseMode(false, true, true) == Mode::Mailbox, "VSync off prefers Mailbox");
    Check(DcpPresent::ChooseMode(false, false, true) == Mode::Immediate, "VSync off falls back to Immediate");
    Check(DcpPresent::ChooseMode(false, false, false) == Mode::Fifo, "VSync off without modes is Fifo");
    const DcpPresent::Region fit = DcpPresent::FitRegion({1920, 1080}, {1280, 1024});
    Check(fit == DcpPresent::Region{0, 152, 1280, 720}, "letterbox centres the 16:9 frame in a taller window");
    const DcpPresent::Region wide = DcpPresent::FitRegion({1920, 1080}, {2560, 1080});
    Check(wide == DcpPresent::Region{320, 0, 1920, 1080}, "letterbox pillarboxes a wider window");

    const std::string presenter = Source("gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp");
    Check(Contains(presenter, "DcpSettings::Get().presentation.load() == DcpGraphics::Stretch"), "presenter reads Presentation");
    Check(InOrder(presenter, "const bool stretch =", "DcpPresent::DestinationRegion("), "the blit region follows Presentation");
    const std::string swapchain = Source("gpu/shadps4/video_core/renderer_vulkan/vk_swapchain.cpp");
    Check(Contains(swapchain, "vsync = DcpSettings::Get().vsync;") && Contains(swapchain, "DcpPresent::ChooseFromSurface(vsync"),
          "swapchain chooses its present mode from VSync");
    Check(InOrder(swapchain, "void Swapchain::UpdateVsync()", "Recreate(width, height);"), "VSync changes recreate the swapchain");
}

void TestScaling() {
    Check(DcpGraphics::RcasAttenuation(100) == 0.0f, "strength 100 is the sharpest");
    Check(DcpGraphics::RcasAttenuation(75) == 0.5f, "strength 75 attenuates by 0.5");
    Check(DcpGraphics::RcasAttenuation(50) == 1.0f, "strength 50 attenuates by 1");
    Check(DcpGraphics::RcasAttenuation(0) == 2.0f, "strength 0 is the softest");
    Check(DcpGraphics::RcasAttenuation(-3) == 0.5f && DcpGraphics::RcasAttenuation(101) == 0.5f, "invalid strength is 75");
    for (const int strength : {0, 50, 75, 100}) {
        const DcpSettings::Values& v = ReadValues("rcas_strength = " + std::to_string(strength) + "\n");
        Check(v.rcas_strength == strength, "strength " + std::to_string(strength) + " is read");
    }
    const DcpSettings::Values& off = ReadValues("fsr1 = 1\nrcas = 0\nsmaa = 1\n");
    Check(off.fsr1 && !off.rcas && off.smaa, "FSR, RCAS and SMAA switches are read");

    using DcpGraphics::FsrPassRuns;
    Check(FsrPassRuns(true, false, 1920, 1080, 2560, 1440), "FSR 1 runs in a bigger window");
    Check(!FsrPassRuns(false, false, 1920, 1080, 2560, 1440), "Off and no sharpening skips the pass");
    Check(FsrPassRuns(false, true, 1920, 1080, 1920, 1080), "sharpening alone runs at the render size");
    Check(!FsrPassRuns(false, true, 1920, 1080, 2560, 1440), "sharpening alone does not run in a bigger window");
    Check(FsrPassRuns(true, true, 1920, 1080, 2560, 1440), "FSR with sharpening runs in a bigger window");
    Check(!FsrPassRuns(true, true, 1920, 1080, 1280, 720), "a smaller window is left to the regular scaling");

    const std::string presenter = Source("gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp");
    Check(Contains(presenter, "fsr_settings.enable = graphics.fsr1;") && Contains(presenter, "fsr_settings.use_rcas = graphics.rcas;") &&
              Contains(presenter, "DcpGraphics::RcasAttenuation(graphics.rcas_strength)"),
          "FSR, RCAS and strength reach the FSR pass");
    Check(InOrder(presenter, "if (graphics.smaa) {", "smaa_pass.Render("), "SMAA runs only when on");
    Check(InOrder(presenter, "smaa_pass.Render(", "fsr_pass.Render("), "SMAA runs before the scaling pass");

    for (const int level : {0, 2, 4, 8, 16}) {
        const DcpSettings::Values& v = ReadValues("anisotropy = " + std::to_string(level) + "\n");
        Check(v.anisotropy == level, "anisotropy " + std::to_string(level) + " is read");
    }
    Check(ReadValues("anisotropy = 3\n").anisotropy == 0 && ReadValues("anisotropy = 32\n").anisotropy == 0,
          "invalid anisotropy is the game's own");
    const std::string rasterizer = Source("gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp");
    const std::string forcing = Source("gpu/shadps4/video_core/texture_cache/forced_anisotropy.h");
    Check(Contains(rasterizer, "DcpSettings::Get().anisotropy,") &&
              Contains(forcing, "forced == 16 ? AmdGpu::AnisoRatio::Sixteen") &&
              Contains(forcing, "DcpGraphics::ForcedAnisotropyRatio("),
          "anisotropy override reaches the sampler");
}

void TestGpuSelection() {
    using DcpGraphics::GpuChoices;
    using DcpGraphics::ResolveGpuByName;
    const std::vector<std::string> names = {"NVIDIA GeForce RTX", "", "AMD Radeon"};
    Check(GpuChoices(names) == std::vector<std::string>{"NVIDIA GeForce RTX", "AMD Radeon"}, "unusable devices are not offered");
    Check(ResolveGpuByName(names, "AMD Radeon") == 2, "the named card is selected");
    Check(ResolveGpuByName(names, "Gone GPU") == 0, "a missing card falls back to the first usable one");
    Check(ResolveGpuByName(names, "") == 0, "no choice selects the first usable card");
    Check(ResolveGpuByName({"", ""}, "AMD Radeon") == -1, "no usable card selects nothing");
    Check(DcpSettings::Values{}.graphics_card.empty() && ReadValues("graphics_card = automatic\n").graphics_card.empty(),
          "automatic means the first usable card");
    Check(ReadValues("graphics_card = AMD Radeon\n").graphics_card == "AMD Radeon", "the card name is read");
    const std::string instance = Source("gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp");
    Check(Contains(instance, "DcpGraphics::ResolveGpuByName(names, requested)") &&
              Contains(instance, "requested %s is not available"),
          "Vulkan device choice uses the setting and reports a missing card");
}

void TestFrameRate() {
    namespace Pacing = DcpFramePacing;
    Check(Pacing::ParseFrameRate("144") == 144 && Pacing::ParseFrameRate("0") == 0 && Pacing::ParseFrameRate("61") == 60 &&
              Pacing::ParseFrameRate("") == 60,
          "frame rate parse");
    for (const int rate : {30, 60, 90, 120, 144, 165, 240, 0}) {
        Check(ReadValues("frame_rate = " + std::to_string(rate) + "\n").frame_rate == rate, "frame rate read: " + std::to_string(rate));
    }
    Check(ReadValues("frame_rate = 45\n").frame_rate == 60 && ReadValues("").frame_rate == 60, "an invalid or missing rate is 60");
    Check(Pacing::GuestVblankHz(60) == 60 && Pacing::GuestVblankHz(30) == 60, "60 and 30 keep the 60 Hz guest vblank");
    Check(Pacing::GuestVblankHz(90) == 90 && Pacing::GuestVblankHz(240) == 240, "faster rates raise the guest vblank to the rate");
    Check(Pacing::GuestVblankHz(0) == Pacing::kUnlimitedVblankHz, "Unlimited raises it to 480");
    Check(Pacing::GuestVblankHz(240, true, 143.856) == 144, "VSync bounds the rate by the display");
    Check(Pacing::GuestVblankHz(144, true, 59.94) == 60, "a 60 Hz display leaves the original rate");
    Check(Pacing::GuestVblankHz(0, true, 165.0) == 165, "Unlimited with VSync follows the display");
    Check(Pacing::GuestVblankHz(144, false, 60.0) == 144, "VSync off ignores the display");
    Check(Pacing::ShownFramesPerSecond(30) == 30 && Pacing::ShownFramesPerSecond(120) == 120, "the new frames shown follow the rate");
    int shown = 0;
    for (std::uint64_t flip = 0; flip < 60; ++flip) {
        shown += Pacing::PresentsFlip(30, flip) ? 1 : 0;
    }
    Check(shown == 30, "30 shows every second flip");
    shown = 0;
    for (std::uint64_t flip = 0; flip < 60; ++flip) {
        shown += Pacing::PresentsFlip(60, flip) ? 1 : 0;
    }
    Check(shown == 60, "60 shows every flip");
    Check(Pacing::PresentsFlip(30, 1, 1), "a game already flipping every second vblank is not halved again");

    const std::string driver = Source("gpu/shadps4/core/libraries/videoout/driver.cpp");
    Check(Contains(driver, "flips_consumed++,"), "flips are filtered by the setting");
    Check(InOrder(driver, "if (!present) {", "presenter->RetireFrame(frame);"), "a skipped flip is retired, not dropped");
    Check(Contains(driver, "SetVblankFrequency(DcpFramePacing::GuestVblankHz("), "the guest vblank comes from the setting");
    Check(Contains(driver, "vblank_period(1000000000 /"), "the present thread ticks at the guest vblank");
    Check(Contains(Source("gpu/shim/core/emulator_settings.h"), "void SetVblankFrequency(u32 hz) { vblank_frequency = hz; }"),
          "the driver can set the guest vblank");
    const std::string overlay = Source("gpu/shim/dcp_overlay_generic.cpp");
    Check(InOrder(overlay, "void LogPresent() {", "frame_ms_avg = frame_ms_avg == 0.0f ? ms"),
          "the frame counter measures the time between new game frames");
    const size_t begin = overlay.find("bool BeginPresent() {");
    Check(begin != std::string::npos && overlay.find("frame_ms_avg", begin) > overlay.find("return Visible();", begin),
          "a redraw does not move the frame counter");
    Check(Contains(Source("gpu/shim/window.cpp"), "DcpOverlay::PresentedFrames()"), "the title counts the same new game frames");
}

void TestTitle() {
    using DcpTitle::Compose;
    const std::string base = "God of War: Sons of Sparta";
    Check(Compose({.base = base}) == base, "title without readouts");
    Check(Compose({.base = base, .show_resolution = true, .width = 1920, .height = 1080}) == base + " | 1920x1080",
          "title with the render resolution");
    Check(Compose({.base = base, .show_fps = true, .fps = 60.0}) == base + " | FPS: 60.00", "title with the frame rate");
    Check(Compose({.base = base, .show_resolution = true, .width = 2560, .height = 1440, .show_fps = true, .fps = 143.98}) ==
              base + " | 2560x1440 | FPS: 143.98",
          "title with both readouts");
    Check(Compose({.base = base, .show_resolution = true}) == base, "no resolution before a frame is presented");
    Check(Compose({.base = base, .show_fps = true, .fps = -1.0}) == base, "no frame rate before it is measured");
    Check(Compose({.base = base, .show_fps = false, .fps = 60.0}) == base, "frame rate off hides it");
    Check(Compose({.base = base, .show_fps = true, .fps = 60.0, .entry = " - typing"}) == base + " - typing",
          "text entry replaces the frame rate");

    const DcpSettings::Values& v = ReadValues("show_fps_title = 1\nshow_resolution_title = 1\n");
    Check(v.show_fps_title && v.show_resolution_title, "title readouts are read");
    const std::string window = Source("gpu/shim/window.cpp");
    Check(Contains(window, "DcpTitle::Compose({") && Contains(window, ".show_resolution = settings.show_resolution_title") &&
              Contains(window, ".show_fps = settings.show_fps_title"),
          "the window composes its title from the settings");
    Check(Contains(window, "SDL_SetWindowTitle(window, title.c_str());") && InOrder(window, "UpdateFpsTitle();", "RefreshTitle();"),
          "the title is refreshed while the game runs");
    Check(Contains(window, "if (!DcpSettings::Get().show_fps_title) {\n        fps = -1.0;"), "frame rate off clears the reading");
    const std::string presenter = Source("gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp");
    Check(Contains(presenter, "DcpSettings::Get().image_width = int(image_size.width);") &&
              Contains(presenter, "DcpSettings::Get().image_height = int(image_size.height);"),
          "the presenter reports the render resolution");
    Check(Contains(Source("gpu/shim/dcpgpu.cpp"), "config->title : \"God of War: Sons of Sparta\""), "default game title");
}

void TestFrameCounter() {
    const DcpSettings::Values& v = ReadValues("show_fps = 1\noverlay_scale = 150\noverlay_corner = 2\n");
    Check(v.show_fps && v.overlay_scale == 150 && v.overlay_corner == 2, "frame counter settings are read");
    const DcpSettings::Values& clamped = ReadValues("overlay_scale = 10\noverlay_corner = 9\n");
    Check(clamped.overlay_scale == 50 && clamped.overlay_corner == 1, "overlay scale and corner are bounded");
    constexpr DcpOverlayBox::Rect work{0.0f, 0.0f, 1920.0f, 1080.0f};
    const DcpOverlayBox::Box right = DcpOverlayBox::Place(1, 100.0f, 18.0f, 18.0f, work);
    const DcpOverlayBox::Box left = DcpOverlayBox::Place(0, 100.0f, 18.0f, 18.0f, work);
    const DcpOverlayBox::Box bottom = DcpOverlayBox::Place(3, 100.0f, 18.0f, 18.0f, work);
    Check(right.rect.x1 < 1920.0f && right.rect.y0 > 0.0f && left.rect.x0 > 0.0f, "the panel sits inside the corner");
    Check(bottom.rect.y1 < 1080.0f && bottom.rect.x1 < 1920.0f, "the bottom corner stays on screen");
    Check(DcpOverlayBox::NoticeCorner(0) == 1 && DcpOverlayBox::NoticeCorner(1) == 0, "notices take the free top corner");

    namespace B = DcpOverlayBox;
    Check(B::kDesktopSizing.ui_scale == 1.0f && B::kDesktopSizing.panel_scale == 1.0f &&
              B::kDesktopSizing.corner_margin == 0.0f && B::kDesktopSizing.menu_top == 0.0f,
          "desktop overlay sizes are unchanged");
    const float android_panel = B::kAndroidSizing.ui_scale * B::kAndroidSizing.panel_scale;
    Check(B::kAndroidSizing.ui_scale == 1.25f && android_panel > 1.2999f && android_panel < 1.3001f &&
              B::kAndroidSizing.corner_margin > 0.0f && B::kAndroidSizing.menu_top > 0.0f,
          "Android draws the counter 30% larger, further from the corner");
#ifndef __ANDROID__
    Check(B::kSizing.ui_scale == 1.0f && B::kSizing.corner_margin == 0.0f, "the host build uses the desktop sizes");
#endif
    const B::Insets none = B::ScaleInsets({96, 0, 0, 30}, 0, 0, 1920, 1080);
    Check(none.left == 0 && none.bottom == 0, "no safe area before the view size is known");
    const B::Insets half = B::ScaleInsets({96, 10, 20, 30}, 2400, 1080, 1200, 540);
    Check(half.left == 48 && half.top == 5 && half.right == 10 && half.bottom == 15,
          "the safe area scales from the view to the display");
    const B::Rect safe = B::Inset({0, 0, 2400, 1080}, {96, 0, 30, 0}, 9);
    Check(safe.x0 == 105 && safe.y0 == 9 && safe.x1 == 2361 && safe.y1 == 1071, "the work area leaves the cutout out");
    const B::Box inset_fps = B::Place(1, 100.0f, 18.0f, 18.0f, safe);
    const B::Box plain_fps = B::Place(1, 100.0f, 18.0f, 18.0f, {0, 0, 2400, 1080});
    Check(inset_fps.rect.x1 < plain_fps.rect.x1 && inset_fps.rect.y0 > plain_fps.rect.y0,
          "the counter moves inside the safe area");
    const B::Rect squeezed = B::Inset({0, 0, 100, 100}, {80, 80, 80, 80}, 0);
    Check(squeezed.x0 == 50 && squeezed.x1 == 50 && squeezed.y0 == 50 && squeezed.y1 == 50,
          "an oversized safe area never inverts the work area");

    const std::string overlay = Source("gpu/shim/dcp_overlay_generic.cpp");
    Check(Contains(overlay, "\"%.0f FPS  %.1f ms\""), "the counter shows frame rate and frame time");
    Check(Contains(overlay, "DcpSettings::Get().show_fps && frame_ms_avg > 0.0f"), "the counter follows show_fps");
    Check(Contains(overlay, "DcpSettings::Get().overlay_scale / 100.0f") && Contains(overlay, "DcpSettings::Get().overlay_corner"),
          "the counter follows scale and corner");
    Check(Contains(overlay, "DcpOverlayBox::kSizing.panel_scale") && Contains(overlay, "DcpOverlayBox::Inset(") &&
              Contains(overlay, "DcpOverlayBox::kSizing.ui_scale") && Contains(overlay, "void SetSafeArea("),
          "the counter is placed inside the safe area with the platform sizes");
    Check(Contains(Source("android/native/gpu_window_android.cpp"), "DcpOverlay::SetSafeArea("),
          "Android feeds the screen's safe area to the overlay");

    Check(ReadValues("launcher_language = brazilian_portuguese\n").ui_language == "brazilian_portuguese" &&
              ReadValues("show_fps = 1\n").ui_language.empty(),
          "the game reads the launcher's language choice, none without one (English)");
    const std::string gpu = Source("gpu/shim/dcpgpu.cpp");
    const size_t loaded = gpu.find("DcpSettings::Load(config->settings_file);");
    Check(loaded != std::string::npos && gpu.find("DcpOverlay::ApplyUiLanguage(DcpSettings::Get().ui_language);") > loaded,
          "the game process applies the language before its first overlay");
    Check(Contains(Source("launcher/settings.h"), "kLauncherLanguageKey[] = \"launcher_language\""),
          "launcher and game share the launcher_language key");
    const size_t visible_at = overlay.find("bool Visible() {");
    const std::string visible_body = visible_at == std::string::npos ? std::string() : overlay.substr(visible_at, 400);
    Check(Contains(visible_body, "DcpSettings::Get().show_fps") && Contains(visible_body, "NoticeShown()"),
          "the overlay is visible while the counter is on");
    Check(Contains(overlay, "ImGui_ImplVulkan_Init(&info)") && Contains(overlay, "ImGui_ImplVulkan_RenderDrawData"),
          "the overlay draws through the ImGui Vulkan backend");
    const std::string presenter = Source("gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp");
    const size_t drawn_at = presenter.find("if (overlay) {");
    Check(Contains(presenter, "DcpOverlay::Init(instance,") && drawn_at != std::string::npos &&
              presenter.substr(drawn_at, 400).find("DcpOverlay::Render(") != std::string::npos,
          "the presenter initialises and renders the overlay");
    Check(Contains(Source("gpu/CMakeLists.txt"), "shim/dcp_overlay_generic.cpp"), "the overlay is built");
}

void TestWindowSettings() {
    const sos::WindowFit fit = sos::FitWindowToArea(1920, 1080, {31, 1, 1, 1}, 0, 0, 1920, 1040);
    Check(fit.width < 1920 && fit.width * 9 - fit.height * 16 <= 16, "a window larger than the area is shrunk, keeping 16:9");
    const sos::WindowFit small = sos::FitWindowToArea(1280, 720, {31, 1, 1, 1}, 0, 0, 3840, 2100);
    Check(small.width == 1280 && small.height == 720, "a window that fits is not changed");

    const std::string window = Source("gpu/shim/window.cpp");
    Check(Contains(window, "settings.requested_width > 0 ? settings.requested_width.load() : width_"), "window size comes from the settings");
    Check(Contains(window, "sos::DisplayForSetting(displays, settings.monitor)") &&
              Contains(window, "SDL_WINDOWPOS_CENTERED_DISPLAY(display->id)"),
          "the window opens on the chosen monitor");
    Check(InOrder(window, "sos::FitWindowToArea(", "ApplyDisplayMode(DcpSettings::Get().display_mode);"), "the window is fitted before the mode");
    Check(Contains(window, "SDL_SetWindowFullscreen(window, borderless);") && Contains(window, "SDL_SetWindowFullscreenMode(window, nullptr)"),
          "Borderless Fullscreen uses desktop fullscreen");
    Check(Contains(window, "event.key.scancode == DcpSettings::Get().window_mode_key") &&
              Contains(window, "mode = mode.load() == DcpGraphics::Windowed ? DcpGraphics::Borderless : DcpGraphics::Windowed;") &&
              Contains(window, "DcpSettings::SaveDisplayMode();"),
          "F11 toggles and saves the display mode");
    Check(Contains(window, "SDL_EVENT_WINDOW_DISPLAY_CHANGED"), "the refresh rate follows the display");
    Check(Contains(Source("gpu/shim/dcpgpu.cpp"), "DcpSettings::Load(config->settings_file);"), "the settings file is loaded before the window");
    Check(Contains(Source("src/loader.c"), "settings_file, 0, 1920, 1080, 0") || Contains(Source("src/loader.c"), "user_dir, settings_file,"),
          "the loader hands the settings file to the video core");

    const DcpSettings::Values& key = ReadValues("hotkey_window_mode = f10\n");
    Check(key.window_mode_key == SDL_SCANCODE_F10, "the window mode key is rebindable");
    const DcpSettings::Values& menu = ReadValues("hotkey_cheats_menu = f8\n");
    Check(menu.menu_key == SDL_SCANCODE_F8, "the Cheats menu key is rebindable");
    const DcpSettings::Values& invalid = ReadValues("hotkey_cheats_menu = nonsense\n");
    Check(invalid.menu_key == SDL_SCANCODE_F10, "an unknown Cheats menu key keeps F10");
    const DcpSettings::Values& online = ReadValues("hotkey_online_menu = f7\ncontroller_online_menu = l1+r3\n");
    Check(online.online_menu_key == SDL_SCANCODE_F7 && online.online_chord == 3, "the online menu shortcuts are rebindable");
    const DcpSettings::Values& unknown = ReadValues("hotkey_online_menu = nonsense\ncontroller_online_menu = a+b\n");
    Check(unknown.online_menu_key == SDL_SCANCODE_F9 && unknown.online_chord == 0,
          "unknown online menu shortcuts keep F9 and L3 + R3");
    const std::string overlay = Source("gpu/shim/dcp_overlay_generic.cpp");
    Check(Contains(overlay, "sos::cheats::MenuCloseHint(KeyLabel(DcpSettings::Get().menu_key))") &&
              Contains(overlay, "event.key.scancode == DcpSettings::Get().menu_key"),
          "the overlay opens, closes and labels the menu with the saved key");

    const fs::path file = TempFile();
    Write(file, "# header\nlauncher_x = 40\ncustom = keep\n");
    DcpSettings::Load(file.string());
    DcpSettings::Get().display_mode = DcpGraphics::Borderless;
    Check(DcpSettings::SaveDisplayMode(), "F11 saves");
    std::string text = ReadFile(file);
    Check(Contains(text, "display_mode = borderless") && Contains(text, "launcher_x = 40") && Contains(text, "custom = keep"),
          "F11 writes the display mode and keeps the other lines");
    DcpSettings::Get().display_mode = DcpGraphics::Windowed;
    DcpSettings::SaveDisplayMode();
    text = ReadFile(file);
    Check(Contains(text, "display_mode = windowed") && !Contains(text, "borderless"), "toggling back restores Windowed");
    Check(DcpSettings::SaveEntries({{"vsync", "0"}}) && Contains(ReadFile(file), "vsync = 0"), "entries are written in place");
    std::error_code ec;
    fs::remove_all(file.parent_path(), ec);
}

void TestOverlayProcess() {
    const std::string loader = Source("src/loader.c");
    Check(Contains(loader, "\"--sos-game\"") && Contains(loader, "game_child = 1"), "the game process is marked by --sos-game");
    Check(Contains(loader, "} else if (!check_imports && !cpu_only) {"), "the launcher is skipped only inside the game process");
    Check(InOrder(loader, "SOS_LAUNCHER_GAME_STARTED", "sos_resume_game_process()"), "the loader resumes the suspended process");
    Check(InOrder(loader, "runtime_log_release();", "sos_resume_game_process()"), "the log is released before the child continues it");
    Check(Contains(loader, "log_started ? log_path : NULL"), "the child continues this run's log");
    Check(Contains(loader, "game_process = 1;"), "Windows enables the separate process");
    const std::string process = Source("launcher/game_process.cpp");
    Check(Contains(process, "CREATE_SUSPENDED") && Contains(process, "ResumeThread(g_game.hThread)"), "the process is created suspended and resumed");
    Check(Contains(process, "TerminateProcess(g_game.hProcess, 1)"), "a process that cannot resume is ended");
}

} // namespace

int main() {
    TestDefaults();
    TestDisplaySettings();
    TestPresentModeAndRegion();
    TestScaling();
    TestGpuSelection();
    TestFrameRate();
    TestTitle();
    TestFrameCounter();
    TestWindowSettings();
    TestOverlayProcess();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
