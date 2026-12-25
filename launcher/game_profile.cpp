#include "game_profile.h"

#include <string_view>

#include "sos_resolution_sites.h"

namespace sos {
namespace {

constexpr PackageLayer kBaseLayers[] = {{"01.00", "01.00", false}};
constexpr PackageLayer kUpdate101Layers[] = {{"01.00", "01.00", false}, {"01.01", "01.00", true}};
constexpr const char* kGameDataFiles[] = {
    "Media/globalgamemanagers.assets",
    "Media/Resources/unity default resources",
    "Media/StreamingAssets/aa/catalog.json",
};
constexpr const char* kUpdate101Files[] = {
    "Media/globalgamemanagers.assets",
    "Media/Resources/unity default resources",
    "Media/StreamingAssets/aa/catalog.json",
};

constexpr FileFingerprint kUpdate101Fingerprints[] = {
    {kBundledModules[0], "af714262c46a94403d7fee8291c657333d195bc917ce44079e3b97ea4cd6b5dd"},
    {kBundledModules[1], "b1ff215f77f73ecf3573b16a673cde085f59b02bc70aa399605211d2c938d670"},
    {kBundledModules[2], "fa5a4e7296223ebb5df9b05f3af2193499458e5b8c013b98a0c53624ad378207"},
    {kBundledModules[3], "800ac670436e1fd1aa7040817d6231ec99c0cfef0d3a6fb5aa6d29257b6b2fae"},
    {kIl2cppMetadata, "82f70edad70ede037ed9a64e192b5e3d48643fa5d8bf9c803d56e774e4e9753e"},
    {"Media/Plugins/CommonDialog.prx", "aed34edd4a2fd8fe84881577b124c547d01626213fe319e6cd491029e0edf59e"},
    {"Media/Plugins/SaveData.prx", "3c8597c82ce41df88e403b2c77efc0580bda26014c2e58f80943fb28fcc3daa8"},
    {"Media/Plugins/UnityNpToolkit2.prx", "1e4e4cdab2762784caacfe6721a42162bfcf2256d2d6d43b8730204584e33081"},
    {"Media/Plugins/lib_burst_generated.prx", "5ee74e0bf0d2492bab6b6fdbed300bdbcf08409694544dd0d14499c395113f98"},
    {"Media/Plugins/libfmod.prx", "b3b28b5ae319d377ae69090254c129b06d97bd54a4758e4c530998036cc43057"},
    {"Media/Plugins/libfmodstudio.prx", "86bb9fa7bc5c5743aee80a7074e3a557bf5dd321b2f7f24174d6f0f3f7ec0aee"},
    {"Media/Plugins/libresonanceaudio.prx", "409625e98b1d8ae465dd324f0e2336cc2ae0ad6247a12b1ed22efe22c8591d6a"},
};
constexpr ConsolidatedPackage kConsolidated101 = {{"01.00", "01.01", false}, kUpdate101Fingerprints};

// The Unity player's own sites: the same bytes at the same offsets in both builds.
#define SOS_UNITY_RESOLUTION_SITES                                                                                      \
    {0x9ab0470, 12, SOS_SITE_WIDTH, {0x80, 0x07, 0x00, 0x00, 0x80, 0x07, 0x00, 0x00, 0x3c, 0x00, 0x00, 0x00}},         \
    {0xaa30fd, 22, SOS_SITE_HEIGHT_CALC,                                                                                  \
     {0x43, 0x8d, 0x04, 0xff, 0x47, 0x8d, 0x64, 0xff, 0x0f, 0x44, 0x89, 0xfe, 0x85, 0xc0, 0x44, 0x0f, 0x49, 0xe0, 0x41,  \
      0xc1, 0xfc, 0x04}},                                                                                                 \
    {0x147c913, 20, SOS_SITE_HEIGHT_CHECK,                                                                                \
     {0x8d, 0x14, 0xdb, 0x8b, 0xb5, 0x44, 0xfe, 0xff, 0xff, 0xc1, 0xea, 0x04, 0x39, 0xd6, 0x0f, 0x85, 0x50, 0x01, 0x00,  \
      0x00}},                                                                                                             \
    {0x9ab0488, 16, SOS_SITE_GRAPHICS_HEAP,                                                                               \
     {0x80, 0x07, 0x00, 0x00, 0x80, 0x07, 0x00, 0x00, 0x0e, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00}}

constexpr SosResolutionSite kResolutionSites_1_00[] = {SOS_UNITY_RESOLUTION_SITES, SOS_SET_RESOLUTION_SITES_1_00};
constexpr SosResolutionSite kResolutionSites_1_01[] = {SOS_UNITY_RESOLUTION_SITES, SOS_SET_RESOLUTION_SITES_1_01};

constexpr char kContentId[] = "UP9000-CUSA57767_00-SONSOFSPARTAPS40";

constexpr GameBuild kGameBuilds[] = {
    {.title_id = "CUSA57767", .content_id = kContentId, .version = "1.00", .folder = "CUSA57767-1.00",
     .eboot_sha256 = "19e1759adbb8038164bc9c4c40af876ca68fea7c3442034d2b665bbdb9be4a31",
     .regional_archive = nullptr, .extra_files = kGameDataFiles, .label = "CUSA57767 1.00 USA", .region = "USA",
     .layers = kBaseLayers, .skip_intro = true, .resolution_sites = kResolutionSites_1_00},
    {.title_id = "CUSA57767", .content_id = kContentId, .version = "1.01", .folder = "CUSA57767-1.01",
     .eboot_sha256 = "aafe8a2ab8e55e0044fe371248749026c494a07d6864fbb6a7fa89fe39999d58",
     .regional_archive = nullptr, .extra_files = kUpdate101Files, .label = "CUSA57767 1.01 USA", .region = "USA",
     .layers = kUpdate101Layers, .skip_intro = true, .resolution_sites = kResolutionSites_1_01,
     .consolidated = &kConsolidated101, .update_discmap = "sce_discmap_patch.plt"},
};

} // namespace

bool IsBuildExecutable(const GameBuild& build, std::string_view sha256) {
    if (sha256 == build.eboot_sha256) {
        return true;
    }
    for (const char* alternate : build.alternate_eboots) {
        if (sha256 == alternate) {
            return true;
        }
    }
    return false;
}

std::span<const GameBuild> SupportedBuilds() { return kGameBuilds; }

const PackageLayer& FinishedLayer(const GameBuild& build) { return build.layers.back(); }

std::string BuildMetadataText(const GameBuild& build) {
    const std::string app_ver = FinishedLayer(build).app_ver;
    return std::string("APP_VER ") + (app_ver.size() == 5 && app_ver[0] == '0' ? app_ver.substr(1) : app_ver) +
           " · VERSION " + FinishedLayer(build).sfo_version;
}

std::string BuildDisplayName(const GameBuild& build) {
    return std::string(build.title_id) + " " + build.version + " · " + build.region;
}

const GameBuild* BaseBuildOf(const GameBuild& build, std::span<const GameBuild> builds) {
    if (!IsUpdateBuild(build)) {
        return nullptr;
    }
    for (const GameBuild& candidate : builds) {
        if (!IsUpdateBuild(candidate) && std::string_view(candidate.title_id) == build.title_id) {
            return &candidate;
        }
    }
    return &builds.front();
}

std::string SupportedBuildsText() {
    std::string text;
    size_t index = 0;
    for (const GameBuild& build : kGameBuilds) {
        if (index > 0) {
            text += ++index == std::size(kGameBuilds) ? " and " : ", ";
        } else {
            ++index;
        }
        text += BuildDisplayName(build);
    }
    return text;
}

std::string CodeBuildKey(const GameBuild& build) {
    return std::string(build.title_id) + "-" + (build.code_build[0] ? build.code_build : build.version);
}

} // namespace sos
