// SPDX-License-Identifier: GPL-2.0-or-later
// The loading indicator as the production overlay draws it, rasterized on the CPU: no window, device or GPU.
//   startup_overlay_render [intro|skip] [dump] checks one Skip Intro mode (intro by default), optionally writing pictures
//   startup_overlay_render compare a b          compares the pictures of two builds
#define SOS_ONLINE_OVERLAY_NO_MAIN
#include "online_overlay_tests.cpp"

#include <algorithm>
#include <cmath>

#if defined(__aarch64__)
extern "C" void guest_cpu_invalidate_code(uint64_t, uint64_t) {} // no translator in this program
#endif

namespace DcpOverlay {
namespace {

struct Picture {
    int w = 0, h = 0;
    std::vector<std::uint8_t> px;
};

struct Bounds {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool Empty() const { return x1 <= x0; }
    int Width() const { return x1 - x0; }
    int Height() const { return y1 - y0; }
};

// What the renderer backend does with ImGui's texture requests; the pixels stay where they are.
void AcceptTextures(const ImDrawData& data) {
    for (ImTextureData* texture : *data.Textures) {
        if (texture->Status == ImTextureStatus_WantDestroy) {
            texture->SetTexID(ImTextureID_Invalid);
            texture->SetStatus(ImTextureStatus_Destroyed);
        } else if (texture->Status != ImTextureStatus_OK && texture->Status != ImTextureStatus_Destroyed) {
            texture->SetTexID(1);
            texture->SetStatus(ImTextureStatus_OK);
        }
    }
}

Picture Raster(const ImDrawData& data, int w, int h) {
    AcceptTextures(data);
    Picture out{w, h, std::vector<std::uint8_t>(std::size_t(w) * h)};
    ImTextureData* atlas = nullptr;
    const auto coverage = [&atlas](float u, float v) {
        const int x = std::clamp(int(u * atlas->Width), 0, atlas->Width - 1);
        const int y = std::clamp(int(v * atlas->Height), 0, atlas->Height - 1);
        const auto* pixel = static_cast<const std::uint8_t*>(atlas->GetPixelsAt(x, y));
        return float(pixel[atlas->BytesPerPixel - 1]) / 255.0f;
    };
    const auto edge = [](ImVec2 a, ImVec2 b, float x, float y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
    for (const ImDrawList* list : data.CmdLists) {
        for (const ImDrawCmd& cmd : list->CmdBuffer) {
            atlas = cmd.TexRef._TexData ? cmd.TexRef._TexData : ImGui::GetIO().Fonts->TexData;
            for (unsigned i = 0; i + 2 < cmd.ElemCount; i += 3) {
                const ImDrawVert* v[3];
                for (int k = 0; k < 3; ++k) {
                    v[k] = &list->VtxBuffer[cmd.VtxOffset + list->IdxBuffer[cmd.IdxOffset + i + k]];
                }
                const float area = edge(v[0]->pos, v[1]->pos, v[2]->pos.x, v[2]->pos.y);
                if (area == 0.0f) {
                    continue;
                }
                const auto low = [&](float a, float b, float c, float clip, int limit) {
                    return std::clamp(int(std::floor(std::max(std::min({a, b, c}), clip))), 0, limit);
                };
                const auto high = [&](float a, float b, float c, float clip, int limit) {
                    return std::clamp(int(std::ceil(std::min(std::max({a, b, c}), clip))), 0, limit);
                };
                const int x0 = low(v[0]->pos.x, v[1]->pos.x, v[2]->pos.x, cmd.ClipRect.x, w);
                const int y0 = low(v[0]->pos.y, v[1]->pos.y, v[2]->pos.y, cmd.ClipRect.y, h);
                const int x1 = high(v[0]->pos.x, v[1]->pos.x, v[2]->pos.x, cmd.ClipRect.z, w);
                const int y1 = high(v[0]->pos.y, v[1]->pos.y, v[2]->pos.y, cmd.ClipRect.w, h);
                for (int y = y0; y < y1; ++y) {
                    for (int x = x0; x < x1; ++x) {
                        const float cx = x + 0.5f, cy = y + 0.5f;
                        const float a = edge(v[1]->pos, v[2]->pos, cx, cy) / area;
                        const float b = edge(v[2]->pos, v[0]->pos, cx, cy) / area;
                        const float c = 1.0f - a - b;
                        if (a < 0.0f || b < 0.0f || c < 0.0f) {
                            continue;
                        }
                        const auto channel = [&](int shift) {
                            return a * ((v[0]->col >> shift) & 0xff) + b * ((v[1]->col >> shift) & 0xff) +
                                   c * ((v[2]->col >> shift) & 0xff);
                        };
                        const float alpha = channel(IM_COL32_A_SHIFT) / 255.0f *
                                            coverage(a * v[0]->uv.x + b * v[1]->uv.x + c * v[2]->uv.x,
                                                     a * v[0]->uv.y + b * v[1]->uv.y + c * v[2]->uv.y);
                        const float luma = 0.3f * channel(IM_COL32_R_SHIFT) + 0.6f * channel(IM_COL32_G_SHIFT) +
                                           0.1f * channel(IM_COL32_B_SHIFT);
                        std::uint8_t& target = out.px[std::size_t(y) * w + x];
                        target = std::uint8_t(std::lround(luma * alpha + target * (1.0f - alpha)));
                    }
                }
            }
        }
    }
    return out;
}

Bounds Drawn(const Picture& picture) {
    Bounds b{picture.w, picture.h, 0, 0};
    for (int y = 0; y < picture.h; ++y) {
        for (int x = 0; x < picture.w; ++x) {
            if (picture.px[std::size_t(y) * picture.w + x]) {
                b = {std::min(b.x0, x), std::min(b.y0, y), std::max(b.x1, x + 1), std::max(b.y1, y + 1)};
            }
        }
    }
    return b.x1 > b.x0 ? b : Bounds{};
}

Picture Shot(int w = 1920, int h = 1080) {
    BuildFrame(u32(w), u32(h), [] {});
    return Raster(*ImGui::GetDrawData(), w, h);
}

bool Blank() {
    return Drawn(Shot()).Empty();
}

// The only part that moves with time, around where DrawStartupActivity puts its circle.
float PanelSize() {
    return (frame_panels.front().y1 - frame_panels.front().y0) / 1.6f; // text height plus 0.3 above and below
}

Bounds SpinnerArea() {
    const float size = PanelSize();
    const auto& panel = frame_panels.front();
    const float x = panel.x1 - size * 0.6f - size * 0.45f;
    const float y = (panel.y0 + panel.y1) * 0.5f, r = size * 0.36f + 1.0f;
    return {int(x - r), int(y - r), int(x + r) + 1, int(y + r) + 1};
}

bool MovesOnlyInTheSpinner() {
    const Picture before = Shot();
    const Bounds spinner = SpinnerArea();
    std::this_thread::sleep_for(std::chrono::milliseconds(230));
    const Picture after = Shot();
    int inside = 0, outside = 0;
    for (int y = 0; y < before.h; ++y) {
        for (int x = 0; x < before.w; ++x) {
            if (before.px[std::size_t(y) * before.w + x] != after.px[std::size_t(y) * before.w + x]) {
                ++(x >= spinner.x0 && x < spinner.x1 && y >= spinner.y0 && y < spinner.y1 ? inside : outside);
            }
        }
    }
    return inside > 0 && outside == 0;
}

// Redraws of a guest that hands over no frame for ten seconds, asked at every vblank.
int RedrawsWithoutFlips(int vblank_hz) {
    using Clock = std::chrono::steady_clock;
    const auto period = std::chrono::nanoseconds(1'000'000'000 / vblank_hz);
    Clock::duration now{}, last{};
    int redraws = 0;
    for (int vblank = 0; vblank < vblank_hz * 10; ++vblank) {
        now += period;
        if (DcpPresent::RedrawsLiveOverlay(true, sos_startup_overlay_visible() != 0, now - last)) {
            last = now;
            ++redraws;
        }
    }
    return redraws;
}

void CheckPlacement() {
    const Bounds base = Drawn(Shot(1280, 720));
    const Bounds full = Drawn(Shot(1920, 1080));
    const int sizes[][2] = {{1280, 720}, {1920, 1080}, {2560, 1080}, {3440, 1440}, {2400, 1080}, {3840, 2160}};
    for (const auto& size : sizes) {
        const Bounds at = Drawn(Shot(size[0], size[1]));
        Check(!at.Empty() && at.x0 < size[0] / 10 && at.y0 < size[1] / 10 && at.x1 < size[0] / 2 && at.y1 < size[1] / 5,
              "the indicator stays in the top left corner at every resolution and aspect");
    }
    Check(Drawn(Shot(3840, 2160)).Height() > full.Height() * 17 / 10 && Drawn(Shot(3440, 1440)).Height() > full.Height(),
          "the indicator scales with the screen height");
    Check(Drawn(Shot(2560, 1080)).Width() == full.Width() && Drawn(Shot(2400, 1080)).x0 == full.x0,
          "a wider picture does not stretch the indicator");
    const Bounds again = Drawn(Shot(1280, 720));
    Check(again.x0 == base.x0 && again.y0 == base.y0 && again.Width() == base.Width() && again.Height() == base.Height(),
          "the same size after other sizes (a recreated swapchain) draws the same panel");

    SetSafeArea(105, 29, 29, 29, 2400, 1080);
    const Bounds inset = Drawn(Shot(2400, 1080));
    Check(inset.x0 >= 105 && inset.y0 >= 29, "the display cutout and bars are left free");
    SetSafeArea(0, 0, 0, 0, 0, 0);

    for (const std::uint32_t turn : {DcpPresent::kTransformRotate90, DcpPresent::kTransformRotate270}) {
        const Bounds upright = Drawn(Shot(2400, 1080));
        BuildFrame(2400, 1080, [] {});
        OrientDrawData(ImGui::GetDrawData(), vk::Extent2D{1080, 2400}, vk::Extent2D{2400, 1080}, turn);
        const Bounds turned = Drawn(Raster(*ImGui::GetDrawData(), 1080, 2400));
        const auto a = DcpPresent::OrientPoint({float(upright.x0), float(upright.y0)}, {2400, 1080}, turn);
        const auto b = DcpPresent::OrientPoint({float(upright.x1), float(upright.y1)}, {2400, 1080}, turn);
        Check(!turned.Empty() && std::abs(turned.x0 - int(std::min(a.x, b.x))) <= 2 &&
                  std::abs(turned.y0 - int(std::min(a.y, b.y))) <= 2 &&
                  std::abs(turned.x1 - int(std::max(a.x, b.x))) <= 2 &&
                  std::abs(turned.y1 - int(std::max(a.y, b.y))) <= 2,
              "a pre-rotated swapchain gets the indicator turned with the picture");
    }
}

constexpr int kDumpWidth = 1280, kDumpHeight = 360;

// At 2160 rows both builds have whole font sizes, and these settings then give the same panel, so the pictures of a desktop
// and an Android build are comparable.
Picture Normalized() {
    const bool android = DcpOverlayBox::kSizing.ui_scale > 1.0f;
    DcpSettings::Get().overlay_scale = android ? 100 : 130;
    Shot(3840, 2160);
    const float margin = android ? 0.0f : PanelSize() * DcpOverlayBox::kAndroidSizing.corner_margin;
    SetSafeArea(margin, margin, 0, 0, 3840, 2160);
    Picture picture = Shot(3840, 2160);
    const Bounds spinner = SpinnerArea();
    for (int y = spinner.y0; y < spinner.y1; ++y) {
        for (int x = spinner.x0; x < spinner.x1; ++x) {
            if (x >= 0 && y >= 0 && x < picture.w && y < picture.h) picture.px[std::size_t(y) * picture.w + x] = 0;
        }
    }
    DcpSettings::Get().overlay_scale = 100;
    SetSafeArea(0, 0, 0, 0, 0, 0);
    Picture corner{kDumpWidth, kDumpHeight, {}};
    for (int y = 0; y < kDumpHeight; ++y) {
        const auto row = picture.px.begin() + std::ptrdiff_t(y) * picture.w;
        corner.px.insert(corner.px.end(), row, row + kDumpWidth);
    }
    return corner;
}

void WriteDump(const char* path) {
    std::FILE* file = std::fopen(path, "wb");
    if (!file) {
        Check(false, "the picture dump can be written");
        return;
    }
    for (const char* language : {"en", sos::kUiLanguagePortugueseBrazil}) {
        sos::SetUiLanguage(language, "", "");
        const Picture picture = Normalized();
        std::fwrite(picture.px.data(), 1, picture.px.size(), file);
    }
    sos::SetUiLanguage("en", "", "");
    std::fclose(file);
}

int Compare(const char* first, const char* second) {
    const auto read = [](const char* path) {
        std::vector<std::uint8_t> bytes;
        if (std::FILE* file = std::fopen(path, "rb")) {
            std::uint8_t block[65536];
            for (std::size_t got; (got = std::fread(block, 1, sizeof(block), file)) > 0;) {
                bytes.insert(bytes.end(), block, block + got);
            }
            std::fclose(file);
        }
        return bytes;
    };
    const auto a = read(first), b = read(second);
    constexpr std::size_t picture = std::size_t(kDumpWidth) * kDumpHeight;
    if (a.size() != 2 * picture || b.size() != a.size()) {
        std::printf("pictures: missing or of the wrong size (%zu, %zu)\n", a.size(), b.size());
        return 1;
    }
    int failed = 0;
    for (int language = 0; language < 2; ++language) {
        std::size_t drawn = 0, different = 0;
        for (std::size_t i = language * picture; i < (language + 1) * picture; ++i) {
            drawn += a[i] || b[i];
            different += std::abs(int(a[i]) - int(b[i])) > 24;
        }
        std::printf("pictures %s: %zu drawn pixels, %zu differ\n", language ? "pt-BR" : "en", drawn, different);
        failed += drawn < 1000 || different * 200 > drawn;
    }
    return failed ? 1 : 0;
}

void CheckIntroOn(const char* dump) {
    Check(!Visible() && Blank(), "nothing is drawn before the game starts");
    sos_startup_overlay_begin(0);
    sos_startup_overlay_follow_title();
    Check(Visible() && !Blank(), "with the intro on the indicator is drawn while the game loads");
    CheckPlacement();
    Check(MovesOnlyInTheSpinner() && PresentedFrames() == 0, "the spinner moves although the game hands over no frame");
    for (const int hz : {60, 120}) {
        const int redraws = RedrawsWithoutFlips(hz);
        Check(redraws >= 250 && redraws <= 626, "a stalled load is redrawn steadily and never faster than every 16 ms");
    }

    const Bounds english = Drawn(Shot());
    sos::SetUiLanguage(sos::kUiLanguagePortugueseBrazil, "", "");
    for (const int state : {SOS_OVERLAY_GAME, SOS_OVERLAY_SKIPPING, SOS_OVERLAY_LOADING}) {
        Check(std::strcmp(sos::Tr(sos_startup_overlay_text(state)), sos_startup_overlay_text(state)) != 0,
              "every indicator text has its Portuguese");
    }
    Check(Drawn(Shot()).Width() > english.Width(), "the indicator is drawn in the selected language");
    sos::SetUiLanguage("en", "", "");
    if (dump) WriteDump(dump);

    sos_startup_overlay_video();
    Check(!Visible() && Blank() && RedrawsWithoutFlips(60) == 0, "nothing is drawn or redrawn over the intro video");
    sos_startup_overlay_scene();
    Check(!Visible() && Blank(), "the main menu scene loading under the video does not draw over it");
    sos_startup_overlay_video_ended();
    Check(Visible() && Drawn(Shot()).Width() > english.Width(), "after the video the main menu loading is drawn");

    sos_startup_overlay_title_menu();
    Check(!Blank(), "the indicator stays until a title frame is presented");
    sos_startup_overlay_presented(0, 1);
    Check(!Blank(), "a failed present (swapchain out of date) keeps the indicator");
    sos_startup_overlay_presented(1, 1);
    Check(!Visible() && Blank() && RedrawsWithoutFlips(60) == 0, "the title menu dismisses it and ends the redraws");
    sos_startup_overlay_video();
    sos_startup_overlay_video_ended();
    sos_startup_overlay_scene();
    sos_startup_overlay_ready();
    sos_startup_overlay_title_menu();
    sos_startup_overlay_begin(0);
    Check(!Visible() && Blank(), "gameplay videos and scenes never bring it back");
}

void CheckSkipIntro() {
    sos_startup_overlay_begin(1);
    sos_startup_overlay_follow_title();
    Check(Visible() && !Blank() && MovesOnlyInTheSpinner(), "with Skip Intro the indicator is drawn and moves");
    const Bounds skipping = Drawn(Shot());
    sos_startup_overlay_video();
    Check(!Blank() && Drawn(Shot()).Width() == skipping.Width(), "a skipped intro's player does not hide it");
    sos_startup_overlay_video_ended();
    sos_startup_overlay_scene();
    Check(!Blank() && Drawn(Shot()).Width() > skipping.Width(), "the main menu loading follows");
    sos_startup_overlay_ready();
    sos_startup_overlay_presented(1, 1);
    Check(!Visible() && Blank(), "the first title frame dismisses it");
}

int RunStartupRender(const std::string& mode, const char* dump) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    CreateImGuiContext();
    initialized = true;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    DcpSettings::Get().show_fps = false;
    sos::SetUiLanguage("en", "", "");
    if (mode == "intro") {
        CheckIntroOn(dump);
    } else {
        CheckSkipIntro();
    }
    std::printf("startup overlay render (%s): %d checks, %d failed\n", mode.c_str(), checks, failures);
    return failures ? 1 : 0;
}

} // namespace
} // namespace DcpOverlay

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "intro";
    if (mode == "compare" && argc == 4) return DcpOverlay::Compare(argv[2], argv[3]);
    if (mode != "intro" && mode != "skip") return 2;
    return DcpOverlay::RunStartupRender(mode, argc > 2 ? argv[2] : nullptr);
}
