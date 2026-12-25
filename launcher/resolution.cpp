#include "sos_resolution.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

#include "sos_resolution_sites.h"
#include "trg/settings.h"

extern "C" {

const SosResolution sos_resolutions[SOS_RESOLUTION_COUNT] = {
    {"native", "Native", 1920, 1080}, {"720p", "720p", 1280, 720},   {"1440p", "1440p", 2560, 1440},
    {"1800p", "1800p", 3200, 1800},   {"4K", "4K", 3840, 2160},
};

const SosAspectRatio sos_aspect_ratios[SOS_ASPECT_COUNT] = {
    {"16:9", "16:9 Original", 16, 9}, {"16:10", "16:10", 16, 10},         {"21:9", "21:9 Ultrawide", 21, 9},
    {"32:9", "32:9 Super Ultrawide", 32, 9}, {"4:3", "4:3", 4, 3},        {"5:4", "5:4", 5, 4},
};

int sos_resolution_index(const char *key) {
    for (int i = 0; key && i < SOS_RESOLUTION_COUNT; ++i)
        if (!std::strcmp(key, sos_resolutions[i].key)) return i;
    return 0;
}

int sos_aspect_index(const char *key) {
    for (int i = 0; key && i < SOS_ASPECT_COUNT; ++i)
        if (!std::strcmp(key, sos_aspect_ratios[i].key)) return i;
    return 0;
}

int sos_aspect_is_auto(const char *key) { return key && !std::strcmp(key, SOS_ASPECT_AUTO_KEY); }

int sos_aspect_closest(int width, int height) {
    int best = 0;
    double least = 0.0;
    if (width <= 0 || height <= 0) return 0;
    for (int i = 0; i < SOS_ASPECT_COUNT; ++i) {
        const double shape = double(sos_aspect_ratios[i].width) / sos_aspect_ratios[i].height;
        const double ratio = double(width) / height / shape, apart = ratio > 1.0 ? ratio : 1.0 / ratio;
        if (i && apart >= least) continue;
        best = i;
        least = apart;
    }
    return best;
}

int sos_aspect_resolve(const char *key, int display_width, int display_height) {
    if (!sos_aspect_is_auto(key)) return sos_aspect_index(key);
    if (display_width < display_height) std::swap(display_width, display_height);
    return sos_aspect_closest(display_width, display_height);
}

} // extern "C"

namespace {

constexpr long kBaseMinWidth = 1280, kNeoMinWidth = 1920, kMaxWidth = 3840;
constexpr long kNativePixels = 1920L * 1080;
constexpr uint64_t kBytesPerExtraPixel = 96;
constexpr uint64_t kBudgetStep = 2u << 20;

// The game's screen manager takes widths in multiples of these.
long WidthStep(long width, bool neo) {
    if (width < 1920) return 32;
    return neo && width >= 3200 ? 160 : 320;
}

long EvenHeight(long width, long ratio_width, long ratio_height) {
    const long height = (width * ratio_height * 2 + ratio_width) / (2 * ratio_width);
    return (height + 1) & ~1L;
}

long NineSixteenths(long width) { return (width * 9) >> 4; }

void FillNops(unsigned char *at, size_t length) {
    static const unsigned char kNops[][7] = {
        {0x90}, {0x66, 0x90}, {0x0F, 0x1F, 0x00}, {0x0F, 0x1F, 0x40, 0x00}, {0x0F, 0x1F, 0x44, 0x00, 0x00},
        {0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00}, {0x0F, 0x1F, 0x80, 0x00, 0x00, 0x00, 0x00}};
    while (length) {
        const size_t step = std::min<size_t>(length, 7);
        std::memcpy(at, kNops[step - 1], step);
        at += step;
        length -= step;
    }
}

bool Needed(const SosResolutionSite &site, bool height_sites, bool grows) {
    if (site.kind == SOS_SITE_GRAPHICS_HEAP) return grows;
    return site.kind == SOS_SITE_WIDTH || site.kind == SOS_SITE_SET_RESOLUTION || height_sites;
}

int Fail(char *error, size_t size, const char *what, uint32_t offset) {
    if (error && size) std::snprintf(error, size, "render resolution patch: %s at image offset 0x%x", what, unsigned(offset));
    return 0;
}

bool Fits(const SosResolutionSite &site) {
    switch (site.kind) {
    case SOS_SITE_WIDTH: return site.length >= 8;
    case SOS_SITE_HEIGHT_CALC: return site.length >= 9;
    case SOS_SITE_HEIGHT_CHECK: return site.length >= 6;
    case SOS_SITE_SET_RESOLUTION: return site.length == 17 && site.original[0] == 0xBF && site.original[5] == 0xBE;
    case SOS_SITE_GRAPHICS_HEAP: {
        const uint32_t original[2] = {SOS_GRAPHICS_HEAP_MIB, SOS_GRAPHICS_HEAP_MIB};
        return site.length >= sizeof(original) && !std::memcmp(site.original, original, sizeof(original));
    }
    }
    return false;
}

} // namespace

extern "C" {

SosRenderTarget sos_native_render_target(void) { return {1920, 1080, 0, 1920, 1080}; }

int sos_render_target_is_native(const SosRenderTarget *target) {
    return target->width == 1920 && target->height == 1080;
}

SosRenderTarget sos_render_target(const SosResolution *resolution, const SosAspectRatio *aspect) {
    const long ratio_width = aspect->width, ratio_height = aspect->height;
    const long wanted = (long(resolution->height) * ratio_width * 2 + ratio_height) / (2 * ratio_height);
    long width = wanted, height = resolution->height;
    bool neo = false;
    for (int pass = 0; pass < 3; ++pass) {
        const long minimum = neo ? kNeoMinWidth : kBaseMinWidth;
        long clamped = std::clamp(wanted, minimum, kMaxWidth);
        const long step = WidthStep(clamped, neo);
        clamped = std::min(kMaxWidth, (clamped + step / 2) / step * step);
        width = std::max(clamped, (minimum + step - 1) / step * step);
        height = EvenHeight(width, ratio_width, ratio_height);
        const bool needs_neo = width > 1920 || height > 1080;
        if (needs_neo == neo) break;
        neo = needs_neo;
    }
    SosRenderTarget target{int(width), int(height), neo ? 1 : 0, 1920, 1080};
    if (neo) {
        target.display_width = 3840;
        target.display_height = 2160;
    }
    return target;
}

double sos_render_target_widening(const SosRenderTarget *target) {
    return double(target->width) * 9.0 / (double(target->height) * 16.0);
}

int sos_render_target_wider_than_16_9(const SosRenderTarget *target) {
    return long(target->width) * 9 > long(target->height) * 16 + 16;
}

uint64_t sos_budget_growth(const SosRenderTarget *target) {
    const long pixels = long(target->width) * target->height;
    if (!target->neo || pixels <= kNativePixels) return 0;
    const uint64_t bytes = uint64_t(pixels - kNativePixels) * kBytesPerExtraPixel;
    return (bytes + kBudgetStep - 1) / kBudgetStep * kBudgetStep;
}

uint32_t sos_graphics_heap_mib(const SosRenderTarget *target) {
    return SOS_GRAPHICS_HEAP_MIB + uint32_t(sos_budget_growth(target) >> 20);
}

int sos_target_needs_height_sites(const SosRenderTarget *target) {
    return target->height != NineSixteenths(target->width);
}

int sos_apply_render_target(unsigned char *image, uint64_t image_size, const SosResolutionSite *sites, size_t count,
                            const SosRenderTarget *target, char *error, size_t error_size) {
    const bool height_sites = sos_target_needs_height_sites(target);
    const bool grows = sos_budget_growth(target) != 0;
    bool has[SOS_SITE_GRAPHICS_HEAP + 1] = {};
    size_t requests = 0;
    for (size_t i = 0; i < count; ++i) {
        const SosResolutionSite &site = sites[i];
        if (site.length > SOS_SITE_MAX_BYTES || site.kind > SOS_SITE_GRAPHICS_HEAP || !Fits(site))
            return Fail(error, error_size, "malformed site", site.offset);
        if (site.kind == SOS_SITE_SET_RESOLUTION) ++requests;
        has[site.kind] = true;
        if (!Needed(site, height_sites, grows)) continue;
        if (uint64_t(site.offset) + site.length > image_size) return Fail(error, error_size, "site outside the image", site.offset);
        if (std::memcmp(image + site.offset, site.original, site.length))
            return Fail(error, error_size, "unexpected instruction", site.offset);
    }
    if (!has[SOS_SITE_WIDTH] || (height_sites && !(has[SOS_SITE_HEIGHT_CALC] && has[SOS_SITE_HEIGHT_CHECK])))
        return Fail(error, error_size, "site missing for this shape", 0);
    if (grows && !has[SOS_SITE_GRAPHICS_HEAP])
        return Fail(error, error_size, "the graphics heap size is not known", 0);
    if (requests != SOS_SET_RESOLUTION_SITE_COUNT)
        return Fail(error, error_size, "the game's resolution requests are not all known", 0);
    for (size_t i = 0; i < count; ++i) {
        const SosResolutionSite &site = sites[i];
        if (!Needed(site, height_sites, grows)) continue;
        unsigned char *at = image + site.offset;
        switch (site.kind) {
        case SOS_SITE_WIDTH: {
            const uint32_t width = uint32_t(target->width);
            std::memcpy(at, &width, 4);
            std::memcpy(at + 4, &width, 4);
            break;
        }
        case SOS_SITE_HEIGHT_CALC: {
            const uint32_t height = uint32_t(target->height);
            const unsigned char head[] = {0x41, 0xBC, 0, 0, 0, 0, 0x44, 0x89, 0xFE}; /* mov r12d, height; mov esi, r15d */
            std::memcpy(at, head, sizeof(head));
            std::memcpy(at + 2, &height, 4);
            FillNops(at + sizeof(head), site.length - sizeof(head));
            break;
        }
        case SOS_SITE_HEIGHT_CHECK:
            FillNops(at + site.length - 6, 6);
            break;
        case SOS_SITE_SET_RESOLUTION: {
            const uint32_t width = uint32_t(target->width), height = uint32_t(target->height);
            std::memcpy(at + 1, &width, 4);
            std::memcpy(at + 6, &height, 4);
            break;
        }
        case SOS_SITE_GRAPHICS_HEAP: {
            const uint32_t heap = sos_graphics_heap_mib(target);
            std::memcpy(at + 4, &heap, 4);
            break;
        }
        }
    }
    return 1;
}

SosRenderTarget sos_render_target_from_settings(const char *settings_file, int supported, int *resolution, int *aspect) {
    return sos_render_target_for_display(settings_file, supported, 0, 0, resolution, aspect);
}

int sos_aspect_auto_from_settings(const char *settings_file, int supported) {
    if (!supported || !settings_file || !*settings_file) return 0;
    const trg::TextFileSettings settings{std::string(settings_file)};
    return sos_aspect_is_auto(settings.Get("aspect_ratio", "16:9").c_str());
}

int sos_monitor_from_settings(const char *settings_file) {
    if (!settings_file || !*settings_file) return 1;
    const trg::TextFileSettings settings{std::string(settings_file)};
    return std::max(1, std::atoi(settings.Get("monitor", "1").c_str()));
}

SosRenderTarget sos_render_target_for_display(const char *settings_file, int supported, int display_width,
                                              int display_height, int *resolution, int *aspect) {
    int resolution_index = 0, aspect_index = 0;
    if (supported && settings_file && *settings_file) {
        const trg::TextFileSettings settings{std::string(settings_file)};
        resolution_index = sos_resolution_index(settings.Get("render_resolution", "native").c_str());
        aspect_index = sos_aspect_resolve(settings.Get("aspect_ratio", "16:9").c_str(), display_width, display_height);
    }
    if (resolution) *resolution = resolution_index;
    if (aspect) *aspect = aspect_index;
    if (!resolution_index && !aspect_index) return sos_native_render_target();
    return sos_render_target(&sos_resolutions[resolution_index], &sos_aspect_ratios[aspect_index]);
}

const SosSplashPatch sos_splash_patch = {SOS_SPLASH_GUEST_PATH, SOS_SPLASH_FILE_LENGTH, SOS_SPLASH_RECT_OFFSET,
                                         SOS_SPLASH_RECT_ORIGINAL, SOS_SPLASH_RECT_CENTRED};

int sos_splash_patch_matches(const unsigned char *bytes, uint64_t file_length) {
    return bytes && file_length == sos_splash_patch.file_length &&
           !std::memcmp(bytes, sos_splash_patch.original, sizeof(sos_splash_patch.original));
}

} // extern "C"
