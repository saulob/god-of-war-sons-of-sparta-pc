// Focused, headless checks of the launcher: page order, icons at the DPI sizes, header art placement, settings, game
// process arguments, the game identity shown and what the launcher must not contain. No window is opened.
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "crypto.h"
#include "embedded_file.h"
#include "game_files.h"
#include "game_process.h"
#include "game_profile.h"
#include "launcher_theme.h"
#include "header_art.h"
#include "localization/ui_text.h"
#include "options.h"
#include "pad_capture.h"
#include "page_icons.h"
#include "settings.h"
#include "sos_cheats.h"
#include "sos_keys.h"
#include "sos_launcher.h"
#include "trg/layout.h"
#include "utf8.h"

namespace fs = std::filesystem;
using namespace sos;

namespace sos {
extern const EmbeddedFile kPageIconFiles[];
}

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

bool Contains(const std::string& text, std::string_view needle) { return text.find(needle) != std::string::npos; }

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}

const fs::path kRoot = SOS_SOURCE_DIR;

std::vector<fs::path> SourceFiles(const fs::path& folder) {
    std::vector<fs::path> files;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file()) {
            continue;
        }
        const std::string extension = it->path().extension().string();
        if (extension == ".cpp" || extension == ".h" || extension == ".c" || extension == ".md" || extension == ".txt" ||
            extension == ".cmake" || extension == ".ps1" || extension == ".svg") {
            files.push_back(it->path());
        }
    }
    return files;
}

std::string Relative(const fs::path& path) { return path.lexically_relative(kRoot).generic_string(); }

void TestPages() {
    const std::vector<std::string> expected = {"Play",     "Display",  "Graphics", "Gameplay",   "Online", "Leaderboards",
                                               "Cheats",   "Mods",     "Controls", "Trophies",   "Bug Report", "About"};
    std::vector<std::string> actual;
    for (const PageId page : kPageOrder) {
        actual.emplace_back(PageName(page));
    }
    Check(actual == expected,
          "page order is Play, Display, Graphics, Gameplay, Online, Leaderboards, Cheats, Mods, Controls, Trophies, Bug Report, About");
    Check(std::count(actual.begin(), actual.end(), "Online") == 1, "Online page present");
    Check(std::count(actual.begin(), actual.end(), "Cheats") == 1, "Cheats page present");
    Check(std::count(actual.begin(), actual.end(), "Mods") == 1, "Mods page present");
    Check(std::count(actual.begin(), actual.end(), "Bug Report") == 1, "Bug Report page present");
    Check(std::count(actual.begin(), actual.end(), "Trophies") == 1, "Trophies page present");
}

int IconPixels(float scale) { return static_cast<int>(21.0f * scale + 0.5f); }

void TestOnlineGlobe() {
    const PageIconAsset* asset = FindPageIcon(PageId::kOnline);
    Check(asset && std::string_view(asset->file) == "online.svg" && asset->optical_scale == 0.90f,
          "Online maps to the reference Globe at the reference optical scale");
    const EmbeddedFile* file = kPageIconFiles;
    while (file->name && std::string_view(file->name) != "online.svg") ++file;
    Check(file->name != nullptr, "the compiled icon table contains online.svg");
    if (!file->name) return;

    std::string blob = "blob " + std::to_string(file->size);
    blob.push_back('\0');
    blob.append(reinterpret_cast<const char*>(file->data), file->size);
    uint8_t digest[20]{};
    Check(crypto::Sha1(reinterpret_cast<const uint8_t*>(blob.data()), blob.size(), digest) &&
              std::string_view(reinterpret_cast<const char*>(digest), sizeof(digest)) ==
                  "\xf9\x9a\x13\x4b\x39\x91\xd0\xf5\xdc\xad\x6a\xe7\x95\x14\xc5\x5c\x72\x17\x5c\x0c",
          "the linked Online SVG has the Alienation and Dragon's Crown Globe Git blob hash");
    for (const int pixels : {21, 32, 47}) {
        Check(RenderPageIcon(PageId::kOnline, pixels) == RasterizeIcon(file->data, file->size, 0.90f, pixels),
              "the sidebar rasterizes the embedded Globe at " + std::to_string(pixels) + " pixels");
    }
}

void TestIcons() {
    TestOnlineGlobe();
    const fs::path icons = kRoot / "assets" / "launcher" / "icons";
    std::set<std::string> referenced;
    for (const PageId page : kPageOrder) {
        const PageIconAsset* asset = FindPageIcon(page);
        Check(asset != nullptr, std::string("page icon asset exists for ") + PageName(page));
        if (!asset) {
            continue;
        }
        referenced.insert(asset->file);
        Check(fs::is_regular_file(icons / asset->file), std::string("icon file present: ") + asset->file);
        Check(asset->optical_scale > 0.5f && asset->optical_scale <= 1.0f, std::string("optical scale sane: ") + asset->file);
        for (const float scale : {1.0f, 1.5f, 2.25f}) {
            const int pixels = IconPixels(scale);
            const std::vector<uint8_t> rgba = RenderPageIcon(page, pixels);
            const std::string label = std::string(asset->file) + " at " + std::to_string(pixels) + " px";
            Check(rgba.size() == size_t(pixels) * size_t(pixels) * 4, "embedded icon renders: " + label);
            if (rgba.size() != size_t(pixels) * size_t(pixels) * 4) {
                continue;
            }
            int min_x = pixels, min_y = pixels, max_x = -1, max_y = -1;
            bool white = true;
            for (int y = 0; y < pixels; ++y) {
                for (int x = 0; x < pixels; ++x) {
                    const uint8_t* texel = &rgba[(size_t(y) * size_t(pixels) + size_t(x)) * 4];
                    white = white && texel[0] == 255 && texel[1] == 255 && texel[2] == 255;
                    if (texel[3] > 32) {
                        min_x = std::min(min_x, x);
                        max_x = std::max(max_x, x);
                        min_y = std::min(min_y, y);
                        max_y = std::max(max_y, y);
                    }
                }
            }
            Check(white, "icon is white with the artwork as alpha: " + label);
            Check(max_x >= min_x && max_y >= min_y, "icon has visible artwork: " + label);
            const int longest = std::max(max_x - min_x, max_y - min_y) + 1;
            Check(longest <= pixels && longest >= int(pixels * asset->optical_scale) - 3,
                  "icon fills its optical box: " + label);
            Check(std::abs((min_x + max_x + 1) - pixels) <= 3 && std::abs((min_y + max_y + 1) - pixels) <= 3,
                  "icon is centred: " + label);
        }
    }
    Check(!RasterizeIcon(nullptr, 0, 0.9f, 21).size(), "no icon from nothing");
    std::set<std::string> on_disk;
    for (const fs::directory_entry& entry : fs::directory_iterator(icons)) {
        if (entry.path().extension() == ".svg") {
            on_disk.insert(entry.path().filename().string());
        }
    }
    for (const FileIconAsset& medal : kMedalCoin) referenced.insert(medal.file);
    referenced.insert(kIneligibleIcon.file);
    referenced.insert("medal.svg");
    Check(on_disk == referenced, "icons folder holds exactly the page and Leaderboards icons");
    for (size_t i = 0; i < std::size(kMedalCoin); ++i) {
        const std::vector<uint8_t> coin = RenderFileIcon(kMedalCoin[i], 48), number = RenderFileIcon(kMedalNumber[i], 48);
        const auto covered = [](const std::vector<uint8_t>& rgba) {
            size_t count = 0;
            for (size_t at = 3; at < rgba.size(); at += 4) count += rgba[at] > 127;
            return count;
        };
        Check(!coin.empty() && !number.empty() && coin != number && covered(coin) > covered(number),
              "a medal draws its coin and its numeral as separate layers, placed alike");
    }
    Check(!RenderFileIcon(kIneligibleIcon, 24).empty(), "the ineligible mark renders");
    Check(on_disk.count("online.svg") == 1, "online.svg present");
    Check(fs::is_regular_file(icons / "SOURCES.md"), "icons SOURCES.md kept");
    const std::string sources = ReadFile(icons / "SOURCES.md");
    for (const std::string& file : on_disk) {
        Check(Contains(sources, "`" + file + "`"), "SOURCES.md records " + file);
    }
    Check(Contains(sources, "CC Attribution License") && Contains(sources, "MIT License"),
          "SOURCES.md keeps the display.svg and bug-report.svg licenses");
    const std::string licenses = ReadFile(kRoot / "packaging" / "licenses" / "THIRD-PARTY-LICENSES.txt");
    for (const char* needle : {"nickylimyeanfen", "Vectopus", "NanoSVG", "miniz", "TRG Launcher", "Heart icon"}) {
        Check(Contains(Lower(licenses), Lower(needle)), std::string("license notice present: ") + needle);
    }
}

void TestSponsorAsset() {
    const fs::path png = kRoot / "assets" / "launcher" / "sponsor-heart.png";
    const std::string data = ReadFile(png);
    Check(data.size() > 33 && data.compare(1, 3, "PNG") == 0, "sponsor-heart.png is a PNG");
    if (data.size() > 24) {
        const auto be32 = [&](size_t at) {
            return (unsigned(uint8_t(data[at])) << 24) | (unsigned(uint8_t(data[at + 1])) << 16) |
                   (unsigned(uint8_t(data[at + 2])) << 8) | unsigned(uint8_t(data[at + 3]));
        };
        Check(be32(16) == 64 && be32(20) == 64, "sponsor-heart.png is 64 x 64");
    }
    Check(fs::is_regular_file(kRoot / "assets" / "launcher" / "sponsor-heart.svg"), "sponsor-heart.svg is the kept source");
    Check(Contains(ReadFile(kRoot / "launcher" / "game_profile.h"), "https://github.com/sponsors/saulob"),
          "sponsor URL configured");
}

bool Teal(int rgb) {
    const int r = (rgb >> 16) & 255, g = (rgb >> 8) & 255, b = rgb & 255;
    return b > r + 20 && g > r + 20;
}

void TestPalette() {
    using namespace sos::palette;
    const int primary[] = {kAccent, kAccentHot, kActionPressed, kActionEdge, kActionLink, kOnAction, kBackground, kPanel,
                           kFrame, kFrameHot, kFrameActive, kPopup, kRowBorder, kPanelBorder, kText, kDim, kHeaderEdge,
                           kHeaderGlow, kHeaderMid, kHeaderBottom};
    for (const int colour : primary) {
        Check(!Teal(colour), "no teal in the launcher palette");
        Check(((colour >> 16) & 255) >= (colour & 255), "palette colours are warm");
    }
    const auto channel = [](int colour, int shift) { return (colour >> shift) & 255; };
    Check(channel(kAccent, 16) > 200 && channel(kAccent, 8) > 150 && channel(kAccent, 0) < 120, "accent is gold");
    Check(kAccent == ((kAccentRed << 16) | (kAccentGreen << 8) | kAccentBlue), "accent comes from sos_accent.h");
    Check(channel(kActionEdge, 16) > 2 * channel(kActionEdge, 8) && channel(kActionEdge, 16) > 120, "action edge is red");
    Check(channel(kAccentHot, 16) > channel(kAccent, 16) && channel(kAccentHot, 8) > channel(kAccent, 8), "hover is a brighter gold");
    Check(channel(kActionPressed, 16) < channel(kAccent, 16) && channel(kActionPressed, 8) < channel(kAccent, 8), "pressed is darker");
    Check(channel(kBackground, 16) < 40 && channel(kBackground, 0) < 20, "background is very dark brown");
    Check(channel(kOnAction, 16) < 80, "text on the gold action is dark brown");
}

void TestSponsorPalette() {
    const std::string theme = ReadFile(kRoot / "third_party" / "trg-launcher" / "include" / "trg" / "launcher.h");
    for (const char* colour : {"ImVec4 sponsor = ImVec4(0.79f, 0.18f, 0.50f, 1.0f);",
                               "ImVec4 sponsor_hot = ImVec4(0.88f, 0.27f, 0.59f, 1.0f);",
                               "ImVec4 sponsor_active = ImVec4(0.68f, 0.14f, 0.43f, 1.0f);",
                               "ImVec4 sponsor_link = ImVec4(0.92f, 0.40f, 0.68f, 1.0f);"}) {
        Check(Contains(theme, colour), std::string("Dragon sponsor colour: ") + colour);
    }
    const std::string trg = ReadFile(kRoot / "third_party" / "trg-launcher" / "src" / "launcher.cpp");
    for (const char* usage : {"PushStyleColor(ImGuiCol_Button, theme.sponsor);",
                              "PushStyleColor(ImGuiCol_ButtonHovered, theme.sponsor_hot);",
                              "PushStyleColor(ImGuiCol_ButtonActive, theme.sponsor_active);",
                              "AddRectFilled(min, ImVec2(min.x + block, min.y + block), Col(t.sponsor), 10 * s);",
                              "Col(t.sponsor_link), shown.c_str(), sponsor.url);",
                              "SponsorButton(\"##sponsor_card\", sponsor, t,",
                              "SponsorButton(\"##sponsor_footer\", sponsor, config_.theme,"}) {
        Check(Contains(trg, usage), std::string("Sponsor control uses the Dragon colour: ") + usage);
    }
    Check(!Contains(ReadFile(kRoot / "launcher" / "launcher.cpp"), "theme.sponsor"),
          "sponsor colours are not overridden by the launcher theme");
    Check(!Contains(ReadFile(kRoot / "launcher" / "launcher_theme.h"), "sponsor"),
          "launcher palette does not carry sponsor colours");
}

unsigned Be32(const std::string& data, size_t at) {
    return (unsigned(uint8_t(data[at])) << 24) | (unsigned(uint8_t(data[at + 1])) << 16) |
           (unsigned(uint8_t(data[at + 2])) << 8) | unsigned(uint8_t(data[at + 3]));
}

unsigned Le(const std::string& data, size_t at, int bytes) {
    unsigned value = 0;
    for (int i = bytes - 1; i >= 0; --i) {
        value = (value << 8) | uint8_t(data[at + size_t(i)]);
    }
    return value;
}

void TestActionEdge() {
    using namespace sos::palette;
    Check(kActionEdgeWidth == 2.0f, "action edge is two logical pixels");
    Check(trg::layout::ActionEdgeThickness(kActionEdgeWidth, 1.0f) == 2.0f, "action edge is 2 px at 100%");
    Check(trg::layout::ActionEdgeThickness(kActionEdgeWidth, 1.5f) == 3.0f, "action edge is 3 px at 150%");
    const float large = trg::layout::ActionEdgeThickness(kActionEdgeWidth, 2.25f);
    Check(large >= 4.0f && large <= 5.0f, "action edge is 4 to 5 px at 225%");
    Check(trg::layout::ActionEdgeThickness(0.0f, 1.0f) == 1.0f, "action edge is never thinner than a pixel");
    for (const float scale : {1.0f, 1.5f, 2.25f}) {
        Check(trg::layout::ActionEdgeThickness(kActionEdgeWidth, scale) > trg::layout::LineThickness(scale),
              "action edge is thicker than an ordinary line");
        Check(trg::layout::ActionEdgeThickness(kActionEdgeWidth, scale) ==
                  std::floor(trg::layout::ActionEdgeThickness(kActionEdgeWidth, scale)),
              "action edge is whole pixels");
    }
    const std::string source = ReadFile(kRoot / "launcher" / "launcher.cpp");
    Check(Contains(source, "theme.action_edge_width = palette::kActionEdgeWidth;"), "theme sets the edge width centrally");
    const std::string patch = ReadFile(kRoot / "gpu" / "patches" / "trg-launcher" / "0020-action-edge-width.patch");
    for (const char* needle : {"+  float action_edge_width", "ActionEdgeThickness", "DrawActionEdge(dl, pos", "DrawActionEdge(dl, p,",
                               "ImGuiStyleVar_FrameBorderSize, layout::ActionEdgeThickness", "PushAccent(theme(), scale_)"}) {
        Check(Contains(patch, needle), std::string("TRG patch has ") + needle);
    }
    Check(Contains(ReadFile(kRoot / "launcher" / "launcher_theme.h"), "kActionEdge = 0xA82C26;"), "action edge keeps the dark red");
}

void TestVersion() {
    const std::string cmake = ReadFile(kRoot / "CMakeLists.txt");
    const size_t at = cmake.find("project(sons_of_sparta_pc VERSION ");
    Check(at != std::string::npos, "project version is declared");
    const std::string declared = at == std::string::npos ? "" : cmake.substr(at + 34, 5);
    Check(declared == "0.3.1", "project version is 0.3.1");
    Check(std::string(SOS_PORT_VERSION) == declared, "launcher version comes from the project version");
    const std::string tagged = "v" + declared;
    const std::string packaged = ReadFile(kRoot / "packaging" / "README.txt");
    Check(Contains(packaged, "PC Port (" + tagged + ")") && Contains(packaged, "PC Port Version: " + declared) &&
              Contains(packaged, "SonsOfSpartaPC-" + tagged + "-x86_64.AppImage"),
          "packaged README names the project version and its AppImage");
    Check(Contains(ReadFile(kRoot / "README.md"), "The PC port version (`" + declared + "`)"), "README names the project version");
    Check(Contains(ReadFile(kRoot / "docs" / "LINUX.md"), "Runtime status (" + tagged + ")"), "LINUX.md names the project version");
    Check(Contains(ReadFile(kRoot / "docs" / "BUG_REPORT.md"), "The PC port version (`" + declared + "`)"),
          "BUG_REPORT.md names the project version");
    const std::string notes = ReadFile(kRoot / "packaging" / "release-notes.md");
    Check(Contains(notes, "@RELEASE_NOTES@") &&
              Contains(ReadFile(kRoot / "docs" / ("RELEASE_NOTES_" + tagged + ".md")), "# God of War: Sons of Sparta PC " + tagged),
          "the release notes of this version exist and the template takes them");
    Check(!Contains(notes, "v" + declared) && !Contains(notes, "`" + declared + "`") && !Contains(notes, "version " + declared),
          "the release notes template never hardcodes the project version");
    Check(Contains(notes, "@WINDOWS_ASSET@") && Contains(notes, "@LINUX_ASSET@") && Contains(notes, "@WINDOWS_SHA256@") &&
              Contains(notes, "@LINUX_SHA256@") && Contains(notes, "@WINDOWS_VIRUSTOTAL@") && Contains(notes, "@LINUX_VIRUSTOTAL@") && Contains(notes, "@RECOMPLAUNCHER_UPGRADE@"),
          "release notes take asset names and hashes from the release run");
    Check(Contains(ReadFile(kRoot / "docs" / ("release-" + declared + ".md")), "**Windows users upgrading from"),
          "the manual upgrade warning of this version exists");
    Check(Contains(ReadFile(kRoot / ".recomp.json"), "Public native PC release " + tagged + ","),
          "recomp metadata names the project version");
    // "release over vX.Y.Z" names the previous release on purpose.
    const std::regex port_version(R"((release over )?[^\d.]v?(0\.\d+\.\d+)(?![\d.]))");
    for (const char* doc : {"README.md", "packaging/README.txt", "docs/LINUX.md", "docs/BUG_REPORT.md", ".recomp.json"}) {
        const std::string text = ReadFile(kRoot / doc);
        for (std::sregex_iterator it(text.begin(), text.end(), port_version), end; it != end; ++it) {
            Check((*it)[1].matched || (*it)[2].str() == declared, std::string(doc) + " has no stale port version " + (*it)[2].str());
        }
    }
    Check(Contains(cmake, "SOS_VERSION_STRING"), "Windows resource version is generated from the project version");
    Check(Contains(ReadFile(kRoot / "launcher" / "CMakeLists.txt"), "SOS_PORT_VERSION=\"${PROJECT_VERSION}\""),
          "launcher and updater definition comes from the project version");
    Check(Contains(ReadFile(kRoot / "launcher" / "update_config.cpp"), "SOS_PORT_VERSION"), "updater reports the port version");
    for (const char* folder : {"launcher", "src", "assets", "tests", "tools"}) {
        for (const fs::path& path : SourceFiles(kRoot / folder)) {
            const std::string name = Relative(path);
            if (name.find("third_party/") != std::string::npos || name == "tests/launcher_tests.cpp") {
                continue;
            }
            Check(!Contains(ReadFile(path), declared), name + " does not repeat the project version");
        }
    }
}

void TestApplicationIcon() {
    const fs::path icons = kRoot / "packaging" / "icons";
    const std::string ico = ReadFile(icons / "app-icon.ico");
    Check(ico.size() > 22 && Le(ico, 0, 2) == 0 && Le(ico, 2, 2) == 1, "app-icon.ico is an icon file");
    const unsigned frames = ico.size() > 6 ? Le(ico, 4, 2) : 0;
    Check(frames == 7, "app-icon.ico has 7 sizes");
    const unsigned expected[] = {16, 24, 32, 48, 64, 128, 256};
    for (unsigned i = 0; i < frames && i < 7 && ico.size() >= 6 + 16 * (i + 1); ++i) {
        const size_t entry = 6 + 16 * i;
        const unsigned width = uint8_t(ico[entry]) ? uint8_t(ico[entry]) : 256;
        Check(width == expected[i], "ico frame size " + std::to_string(expected[i]));
        Check(Le(ico, entry + 6, 2) == 32, "ico frame is 32-bit " + std::to_string(expected[i]));
        const size_t offset = Le(ico, entry + 12, 4), length = Le(ico, entry + 8, 4);
        Check(offset + length <= ico.size(), "ico frame inside the file " + std::to_string(expected[i]));
    }
    for (const unsigned size : {16u, 24u, 32u, 48u, 64u, 128u, 256u, 512u}) {
        const std::string png = ReadFile(icons / ("app-icon-" + std::to_string(size) + ".png"));
        Check(png.size() > 33 && png.compare(1, 3, "PNG") == 0 && Be32(png, 16) == size && Be32(png, 20) == size &&
                  uint8_t(png[24]) == 8 && uint8_t(png[25]) == 6,
              "app-icon-" + std::to_string(size) + ".png is 8-bit RGBA");
    }
    const std::string svg = Lower(ReadFile(icons / "app-icon.svg"));
    Check(Contains(svg, "#dea959") && Contains(svg, "#a82c26"), "icon source uses the launcher accent and action edge");
    Check(!Contains(svg, "#19b7a5") && !Contains(svg, "#f05a3c"), "icon source has no other project's colours");
    const std::string resource = ReadFile(kRoot / "src" / "sons_of_sparta.rc");
    for (const char* needle : {"1 ICON \"../packaging/icons/app-icon.ico\"", "VALUE \"CompanyName\", \"saulob\"",
                               "VALUE \"FileDescription\", \"God of War: Sons of Sparta PC\"",
                               "VALUE \"InternalName\", \"sons_of_sparta\"",
                               "VALUE \"OriginalFilename\", \"sons_of_sparta.exe\"",
                               "VALUE \"ProductName\", \"God of War: Sons of Sparta PC\"",
                               "VALUE \"Comments\", \"https://github.com/saulob/god-of-war-sons-of-sparta-pc\""}) {
        Check(Contains(resource, needle), std::string("resource has ") + needle);
    }
    const std::string cmake = ReadFile(kRoot / "CMakeLists.txt");
    Check(Contains(cmake, "src/sons_of_sparta.rc") && Contains(cmake, "enable_language(RC)") &&
              Contains(cmake, "packaging/icons/app-icon.ico"),
          "CMake embeds the icon resource");
    const std::string licenses = ReadFile(kRoot / "packaging" / "licenses" / "THIRD-PARTY-LICENSES.txt");
    Check(Contains(licenses, "Application icon: Game Console Ecommerce") && Contains(licenses, "svgrepo.com/svg/425126"),
          "application icon provenance and license");
}

void TestHeaderArtAsset() {
    const fs::path folder = kRoot / "assets" / "launcher";
    const std::string data = ReadFile(folder / "header-art.png");
    Check(data.size() > 33 && data.compare(1, 3, "PNG") == 0, "header-art.png is a PNG");
    if (data.size() > 33) {
        const auto be32 = [&](size_t at) {
            return (unsigned(uint8_t(data[at])) << 24) | (unsigned(uint8_t(data[at + 1])) << 16) |
                   (unsigned(uint8_t(data[at + 2])) << 8) | unsigned(uint8_t(data[at + 3]));
        };
        Check(be32(16) == 3840 && be32(20) == 432, "header-art.png is 3840 x 432");
        Check(uint8_t(data[24]) == 8 && uint8_t(data[25]) == 6, "header-art.png is 8-bit RGBA");
    }
    Check(fs::is_regular_file(folder / "header-art-source.png"), "header-art-source.png is the kept source");
    Check(fs::is_regular_file(kRoot / "tools" / "make-header-art.ps1"), "make-header-art.ps1 regenerates the art");
    Check(Contains(ReadFile(kRoot / "CMakeLists.txt"), "foreach(asset header-art.png sponsor-heart.png)"),
          "header-art.png is synced beside the executable");
    Check(Contains(ReadFile(kRoot / "tools" / "package.ps1"), "'header-art.png', 'sponsor-heart.png'"),
          "Windows package stages header-art.png");
    Check(Contains(ReadFile(kRoot / "tools" / "package-linux.sh"), "assets/launcher/header-art.png"),
          "Linux package stages header-art.png");
}

void TestHeaderArt() {
    const HeaderArtRect rect = PlaceHeaderArt(0.0f, 1000.0f, 130.4f, kHeaderArtAspect);
    Check(rect.max_x == 1000.0f && rect.min_y == 0.0f && rect.max_y == 131.0f, "header art is flush top and right, whole pixels");
    Check(rect.max_x - rect.min_x == float(int(rect.max_x - rect.min_x)), "header art width is whole pixels");
    float covered = 0.0f;
    const std::vector<HeaderArtStrip> strips = SplitHeaderArt(rect);
    for (const HeaderArtStrip& strip : strips) {
        covered += strip.max_x - strip.min_x;
        Check(strip.max_x - strip.min_x <= float(kHeaderArtStripWidth), "header art strip within the renderer limit");
    }
    Check(covered == rect.max_x - rect.min_x, "header art strips cover the art");
    const std::vector<uint8_t> source(4 * 4 * 4, 255);
    Check(ScaleArtRgba(source.data(), 4, 4, 2, 2).size() == 2 * 2 * 4, "art scales to the shown size");
    Check(ScaleArtRgba(nullptr, 4, 4, 2, 2).empty(), "bad art input gives nothing");
}

fs::path TempFolder() {
    const fs::path base = fs::canonical(fs::temp_directory_path());
    const fs::path repo = fs::canonical(kRoot);
    const auto relative = base.lexically_relative(repo);
    if ((!relative.empty() && *relative.begin() != "..") ||
        std::any_of(base.begin(), base.end(), [](const fs::path& part) {
            const auto name = Lower(part.string());
            return name == ".git" || name == ".claude";
        }))
        throw std::runtime_error("launcher tests need a temporary folder outside the repository");
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path folder = base / ("sos_launcher_test_" + std::to_string(now));
    if (!fs::create_directory(folder)) throw std::runtime_error("could not create an isolated launcher test directory");
    return folder;
}

void TestSettings() {
    const fs::path folder = TempFolder();
    const fs::path file = folder / "user" / "sons_of_sparta.ini";
    Check(SettingsPath(folder / "user") == file, "settings file is user\\sons_of_sparta.ini");
    {
        LauncherSettings settings(file);
        Check(settings.GetBool(kShowLauncherKey, true), "Show this launcher defaults to on");
        Check(settings.Get(kFrameRateKey, "60") == "60", "frame rate defaults to 60");
        Check(!settings.GetBool(kUnlockHermesModeKey, false), "Unlock Hermes Mode defaults to off");
        Check(!settings.GetBool(kUnlockThePitKey, false), "Unlock The Pit Early defaults to off");
        Check(!settings.GetBool(kRevealFullMapKey, false) && !sos_reveal_full_map_from_file(Utf8(file).c_str()),
              "Reveal Full Map defaults to Off without a file");
        settings.Set(kDisplayModeKey, "borderless");
        settings.SetBool(kVSyncKey, false);
        settings.SetInt(kSharpenStrengthKey, 40);
        settings.SetBool(kShowLauncherKey, false);
        settings.Set(kLauncherXKey, "10");
        Check(settings.Save(), "settings save");
    }
    Check(sos_hermes_unlock_from_file(Utf8(file).c_str()) == 0, "Hermes Mode early unlock defaults off when the key is absent");
    Check(sos_pit_unlock_from_file(Utf8(file).c_str()) == 0, "The Pit early unlock defaults off when the key is absent");
    Check(!sos_reveal_full_map_from_file(Utf8(file).c_str()) && !sos_reveal_full_map_from_file(nullptr),
          "an old settings file or an absent settings path leaves Reveal Full Map Off");
    Check(!sos_skip_dialogue_from_file(Utf8(file).c_str()) && !sos_skip_dialogue_from_file(nullptr),
          "an old settings file or an absent settings path leaves Skip Dialogue Off");
    const std::string text = ReadFile(file);
    Check(Contains(text, "display_mode = borderless") || Contains(text, "display_mode=borderless"), "display mode written");
    Check(Contains(text, "vsync = 0") || Contains(text, "vsync=0"), "booleans are written as 0/1");
    Check(Contains(text, "God of War: Sons of Sparta user settings"), "settings file header names the game");
    size_t temporary_files = 0;
    for (const auto& entry : fs::directory_iterator(file.parent_path()))
        temporary_files += entry.path().filename().string().find(".tmp") != std::string::npos ? 1 : 0;
    Check(temporary_files == 0, "saving settings leaves no temporary file beside the settings file");
    {
        std::ofstream(file, std::ios::app) << "custom_line = keep\n# a comment\n";
    }
    {
        LauncherSettings settings(file);
        Check(settings.Get(kDisplayModeKey, "windowed") == "borderless", "saved display mode is read back");
        Check(!settings.GetBool(kShowLauncherKey, true), "saved Show this launcher is read back");
        settings.Set(kFrameRateKey, "144");
        Check(settings.SaveNow({{kLauncherYKey, "20"}}), "placement saves at once");
        Check(settings.Get(kFrameRateKey, "60") == "144", "other edits stay pending after SaveNow");
        settings.ResetToDefaults();
        Check(settings.Get(kDisplayModeKey, "windowed") == "windowed", "reset puts display mode back");
        Check(settings.Get(kFrameRateKey, "60") == "60", "reset puts frame rate back");
        Check(settings.Get(kUnlockHermesModeKey, "") == "0", "reset puts Hermes Mode early unlock back off");
        Check(settings.Get(kUnlockThePitKey, "") == "0", "reset puts The Pit early unlock back off");
        Check(settings.Get(kLauncherXKey) == "10" && settings.Get(kLauncherYKey) == "20", "reset keeps the launcher placement");
        Check(settings.Save(), "reset settings save");
    }
    const std::string after = ReadFile(file);
    Check(Contains(after, "custom_line = keep") || Contains(after, "custom_line=keep"), "unmanaged lines are kept");
    Check(Contains(after, "# a comment"), "comments are kept");
    {
        std::ofstream(file, std::ios::app) << "frame_rate = 61\nanisotropy = 3\ndisplay_mode = sideways\n";
    }
    {
        const LauncherSettings settings(file);
        Check(settings.Get(kFrameRateKey, "60") == "60", "invalid frame rate falls back");
        Check(settings.Get(kAnisotropyKey, "0") == "0", "invalid texture filtering falls back");
        Check(settings.Get(kDisplayModeKey, "windowed") == "windowed", "invalid display mode falls back");
    }
    for (const char* rate : {"30", "60", "90", "120", "144", "165", "240", "0"}) {
        Check(IsValidSetting(kFrameRateKey, rate), std::string("frame rate valid: ") + rate);
    }
    for (const char* filtering : {"0", "2", "4", "8", "16"}) {
        Check(IsValidSetting(kAnisotropyKey, filtering), std::string("texture filtering valid: ") + filtering);
    }
    Check(!IsValidSetting(kFrameRateKey, "75"), "frame rate 75 is not offered");

    std::set<std::string> managed;
    std::string hermes_default;
    std::string pit_default;
    std::string map_default;
    for (const ManagedSetting& setting : ManagedSettings()) {
        managed.insert(std::string(setting.key));
        if (setting.key == kUnlockHermesModeKey) hermes_default = setting.default_value;
        if (setting.key == kUnlockThePitKey) pit_default = setting.default_value;
        if (setting.key == kRevealFullMapKey) map_default = setting.default_value;
    }
    Check(hermes_default == "0", "the managed Hermes Mode default is off");
    Check(pit_default == "0", "the managed The Pit default is off");
    Check(map_default == "0", "the managed Reveal Full Map default is Off");
    for (const sos::cheats::ToggleInfo& info : sos::cheats::kToggles) {
        bool found = false;
        for (const ManagedSetting& setting : ManagedSettings()) found |= setting.key == info.key && setting.default_value == "0";
        Check(found, std::string("saved cheat defaults to Off: ") + info.key);
        Check(IsValidSetting(info.key, "1") && !IsValidSetting(info.key, "2"), std::string("saved cheat is 0 or 1: ") + info.key);
    }
    for (const sos::cheats::MultiplierInfo& info : sos::cheats::kMultipliers) {
        bool found = false;
        for (const ManagedSetting& setting : ManagedSettings()) found |= setting.key == info.key && setting.default_value == "1";
        Check(found, std::string("saved multiplier defaults to Off: ") + info.key);
        for (const sos::cheats::Choice& choice : info.choices) Check(IsValidSetting(info.key, choice.saved), std::string(info.key) + " accepts " + choice.saved);
        Check(!IsValidSetting(info.key, "3") && !IsValidSetting(info.key, "x"), std::string(info.key) + " refuses an unlisted factor");
    }
    Check(!IsValidSetting("cheat_damage_multiplier", "5"), "Damage Multiplier 5x is not offered");
    Check(!IsValidSetting("cheat_damage_multiplier", "100"), "Damage Multiplier 100x is not offered");
    for (const char* key : {kShowLauncherKey, kDisplayModeKey, kWindowWidthKey, kWindowHeightKey, kMonitorKey, kVSyncKey,
                            kPresentationKey, kUpscaleKey, kSharpenKey, kSharpenStrengthKey, kGraphicsCardKey,
                            kAntiAliasingKey, kAnisotropyKey, kFrameRateKey, kShowFpsTitleKey, kShowResolutionTitleKey,
                            kShowFrameCounterKey, kSkipIntroKey, kUnlockHermesModeKey, kUnlockThePitKey, kDetailedLoggingKey,
                            kAllowOverlayProgramsKey, kLauncherXKey,
                            kLauncherYKey, kLauncherWidthKey, kLauncherHeightKey, kLauncherMaximizedKey,
                            kLauncherFullscreenKey, kQuadListRouteKey}) {
        Check(managed.count(key) == 1, std::string("managed setting: ") + key);
    }
    for (const char* route : {"default", "tessellation", "geometry", "triangles"}) {
        Check(IsValidSetting(kQuadListRouteKey, route), std::string("Quad Rendering accepts ") + route);
    }
    Check(!IsValidSetting(kQuadListRouteKey, "Triangles") && !IsValidSetting(kQuadListRouteKey, "1"), "Quad Rendering refuses unlisted routes");
    Check(managed.count("android_performance_hints") == 0, "Android Performance Hints is automatic, not a setting");
    for (const ManagedSetting& setting : ManagedSettings()) {
        if (setting.key == kQuadListRouteKey) Check(setting.default_value == "default", "Quad Rendering defaults to Default");
    }
    for (const SosKeyInfo& action : sos_key_actions) {
        Check(managed.count(action.ini_key) == 1, std::string("managed key binding: ") + action.ini_key);
    }
    Check(managed.count(SOS_SKIP_DIALOGUE_BUTTON_KEY) == 1, "managed Skip Dialogue controller button");
    Check(managed.count(SOS_ONLINE_CHORD_KEY) == 1, "managed online menu controller combination");
    Check(managed.count("asian_menu_buttons") == 0 && managed.count("local_coop") == 0, "no Asian Menu Buttons or co-op setting");
    for (const char* key : {kOnlineEnabledKey, kOnlineNameKey, kOnlineLobbyVisibleKey, kOnlineLobbyKey, kOnlineStunKey,
                            kOnlineUpnpKey, kOnlineUdpPortKey}) {
        Check(managed.count(key) == 1, std::string("managed online setting: ") + key);
    }
    Check(IsValidSetting(kOnlineEnabledKey, "0") && IsValidSetting(kOnlineEnabledKey, "1") &&
          !IsValidSetting(kOnlineEnabledKey, "2"), "online enabled is a boolean");
    Check(IsValidSetting(kOnlineNameKey, "Alpha_1") && !IsValidSetting(kOnlineNameKey, "two words"), "online name rules");
    Check(IsValidSetting(kOnlineUdpPortKey, "7201") && !IsValidSetting(kOnlineUdpPortKey, "70000"), "online port rules");

    {
        LauncherSettings settings(file);
        const SosKeyAction action = SOS_KEY_CROSS;
        SetKey(settings, action, SDL_SCANCODE_J);
        Check(SavedKey(settings, action) == SDL_SCANCODE_J, "a rebound key is saved");
        SetKey(settings, SOS_KEY_CIRCLE, SDL_SCANCODE_J);
        Check(SavedKey(settings, SOS_KEY_CIRCLE) == SDL_SCANCODE_J && SavedKey(settings, action) == SDL_SCANCODE_J,
              "a key can serve two controls");
        SetKey(settings, SOS_KEY_SQUARE, SDL_SCANCODE_ESCAPE);
        Check(SavedKey(settings, SOS_KEY_SQUARE) == sos_key_actions[SOS_KEY_SQUARE].default_scancode,
              "Escape cannot be bound");
        Check(sos_key_actions[SOS_KEY_HOTKEY_CHEATS_MENU].default_scancode == SDL_SCANCODE_F10,
              "the Cheats menu hotkey defaults to F10");
        Check(sos_key_actions[SOS_KEY_HOTKEY_WINDOW_MODE].default_scancode == SDL_SCANCODE_F11,
              "window mode hotkey is F11");
        Check(sos_key_actions[SOS_KEY_HOTKEY_SKIP_DIALOGUE].default_scancode == SDL_SCANCODE_G,
              "Skip Dialogue defaults to G: Tab is the touchpad and F is R2");
        Check(sos_key_actions[SOS_KEY_TOUCHPAD_LEFT].default_scancode == SDL_SCANCODE_TAB &&
                  sos_key_actions[SOS_KEY_R2].default_scancode == SDL_SCANCODE_F,
              "Tab and F keep their own controls");
        Check(SavedSkipDialogueButton(settings) == SDL_GAMEPAD_BUTTON_NORTH,
              "Skip Dialogue defaults to the north button (Y / Triangle / Nintendo X)");
        Check(IsValidSetting(SOS_SKIP_DIALOGUE_BUTTON_KEY, "west") &&
                  !IsValidSetting(SOS_SKIP_DIALOGUE_BUTTON_KEY, "banana"),
              "a saved controller button is a known SDL gamepad button");
        Check(PortHotkeyConflict(settings, SOS_KEY_HOTKEY_SKIP_DIALOGUE, SDL_SCANCODE_F10) != nullptr &&
                  PortHotkeyConflict(settings, SOS_KEY_HOTKEY_SKIP_DIALOGUE, SDL_SCANCODE_G) == nullptr,
              "the port hotkeys refuse each other's keys");
        SetSkipDialogueButton(settings, SDL_GAMEPAD_BUTTON_WEST);
        Check(SavedSkipDialogueButton(settings) == SDL_GAMEPAD_BUTTON_WEST, "a rebound controller button is saved");
        SetKey(settings, SOS_KEY_HOTKEY_SKIP_DIALOGUE, SDL_SCANCODE_F8);
        Check(SavedKey(settings, SOS_KEY_HOTKEY_SKIP_DIALOGUE) == SDL_SCANCODE_F8, "the Skip Dialogue key is rebindable");
        settings.SetBool(kSkipDialogueKey, true);
        ResetKeys(settings);
        Check(SavedKey(settings, action) == sos_key_actions[action].default_scancode, "keys reset to their defaults");
        for (int hotkey = SOS_KEY_FIRST_HOTKEY; hotkey < SOS_KEY_COUNT; ++hotkey) {
            Check(SavedKey(settings, static_cast<SosKeyAction>(hotkey)) ==
                      sos_key_actions[hotkey].default_scancode,
                  std::string("Reset Keys restores the port hotkey ") + sos_key_actions[hotkey].ini_key);
        }
        Check(SavedKey(settings, SOS_KEY_HOTKEY_SKIP_DIALOGUE) == SDL_SCANCODE_G &&
                  SavedSkipDialogueButton(settings) == SDL_GAMEPAD_BUTTON_NORTH,
              "Reset Keys restores both Skip Dialogue shortcuts");
        Check(settings.GetBool(kSkipDialogueKey, false), "Reset Keys leaves Skip Dialogue On");
        settings.SetBool(kSkipDialogueKey, false);
        Check(settings.Get(kDisplayModeKey, "windowed") == "windowed", "key reset touches nothing else");
        Check(KeyDisplayName(SDL_SCANCODE_RETURN) == "Enter", "Enter is shown as Enter");
        Check(KeyDisplayName(SDL_SCANCODE_ESCAPE).empty(), "Escape has no key name");
    }

    {
        const fs::path legacy = folder / "legacy" / "sons_of_sparta.ini";
        std::error_code ec;
        fs::create_directories(legacy.parent_path(), ec);
        std::ofstream(legacy) << "hotkey_window_mode = f11\n";
        const LauncherSettings settings(legacy);
        Check(SavedKey(settings, SOS_KEY_HOTKEY_CHEATS_MENU) == SDL_SCANCODE_F10 &&
                  SavedKey(settings, SOS_KEY_HOTKEY_SKIP_DIALOGUE) == SDL_SCANCODE_G &&
                  SavedSkipDialogueButton(settings) == SDL_GAMEPAD_BUTTON_NORTH,
              "an older settings file without the new shortcuts uses their defaults");
        Check(SkipDialogueHelp(settings, SOS_PROMPTS_AUTOMATIC) ==
                  "Press G or Y / Triangle to skip spoken dialogue and fast-forward supported cutscenes. Customize "
                  "shortcuts under Controls > Port hotkeys",
              "the Skip Dialogue help names the defaults");
    }
    {
        const fs::path old = folder / "old_hints" / "sons_of_sparta.ini";
        std::error_code ec;
        fs::create_directories(old.parent_path(), ec);
        std::ofstream(old) << "android_performance_hints = 0\nquad_list_route = geometry\n";
        LauncherSettings settings(old);
        settings.SetBool(kVSyncKey, false);
        Check(settings.Save() && LauncherSettings(old).Get(kQuadListRouteKey, "default") == "geometry" &&
                  !LauncherSettings(old).GetBool(kVSyncKey, true) && !LauncherSettings(old).Has("android_performance_hints"),
              "a settings file with the removed Android Performance Hints line loads and saves; the line means nothing");
    }
    {
        const fs::path saved = folder / "saved" / "sons_of_sparta.ini";
        std::error_code ec;
        fs::create_directories(saved.parent_path(), ec);
        std::ofstream(saved) << "hotkey_skip_dialogue = f8\ngamepad_skip_dialogue = west\n";
        SosKeyMap map;
        sos_keys_load(Utf8(saved).c_str(), &map);
        Check(map.scancode[SOS_KEY_HOTKEY_SKIP_DIALOGUE] == SDL_SCANCODE_F8 &&
                  map.skip_dialogue_button == SDL_GAMEPAD_BUTTON_WEST,
              "the runtime reads saved Skip Dialogue shortcuts");
        Check(sos_pad_button_ps4_bit(map.skip_dialogue_button) == 0x8000u &&
                  sos_pad_button_ps4_bit(SDL_GAMEPAD_BUTTON_NORTH) == 0x1000u &&
                  sos_pad_button_ps4_bit(SDL_GAMEPAD_BUTTON_BACK) == 0x100000u &&
                  sos_pad_button_ps4_bit(SDL_GAMEPAD_BUTTON_DPAD_LEFT) == 0x80u &&
                  sos_pad_button_ps4_bit(SDL_GAMEPAD_BUTTON_GUIDE) == 0u &&
                  sos_pad_button_ps4_bit(SDL_GAMEPAD_BUTTON_INVALID) == 0u,
              "Android's Skip Dialogue button is the saved button's PS4 bit (West is Square; Guide has none)");
        const LauncherSettings settings(saved);
        Check(SavedKey(settings, SOS_KEY_HOTKEY_SKIP_DIALOGUE) == SDL_SCANCODE_F8 &&
                  SavedSkipDialogueButton(settings) == SDL_GAMEPAD_BUTTON_WEST,
              "the launcher reads saved Skip Dialogue shortcuts");
    }
    {
        const fs::path invalid = folder / "invalid" / "sons_of_sparta.ini";
        std::error_code ec;
        fs::create_directories(invalid.parent_path(), ec);
        std::ofstream(invalid) << "hotkey_skip_dialogue = banana\ngamepad_skip_dialogue = banana\n";
        SosKeyMap map;
        sos_keys_load(Utf8(invalid).c_str(), &map);
        Check(map.scancode[SOS_KEY_HOTKEY_SKIP_DIALOGUE] == SDL_SCANCODE_G &&
                  map.skip_dialogue_button == SDL_GAMEPAD_BUTTON_NORTH,
              "the runtime returns invalid Skip Dialogue shortcuts to their defaults");
        const LauncherSettings settings(invalid);
        Check(IsValidSetting(SOS_SKIP_DIALOGUE_BUTTON_KEY, "banana") == false &&
                  SavedKey(settings, SOS_KEY_HOTKEY_SKIP_DIALOGUE) == SDL_SCANCODE_G &&
                  SavedSkipDialogueButton(settings) == SDL_GAMEPAD_BUTTON_NORTH,
              "the launcher returns invalid Skip Dialogue shortcuts to their defaults");
    }
    {
        LauncherSettings settings(file);
        SetKey(settings, SOS_KEY_HOTKEY_SKIP_DIALOGUE, SDL_SCANCODE_F8);
        SetSkipDialogueButton(settings, SDL_GAMEPAD_BUTTON_EAST);
        Check(SkipDialogueHelp(settings, SOS_PROMPTS_XBOX) ==
                  "Press F8 or B to skip spoken dialogue and fast-forward supported cutscenes. Customize shortcuts under "
                  "Controls > Port hotkeys",
              "the Skip Dialogue help follows the saved shortcuts and the Xbox prompts");
        Check(SkipDialogueHelp(settings, SOS_PROMPTS_PLAYSTATION) ==
                  "Press F8 or Circle to skip spoken dialogue and fast-forward supported cutscenes. Customize shortcuts "
                  "under Controls > Port hotkeys",
              "the Skip Dialogue help follows the PlayStation prompts");
        Check(ControllerButtonDisplayName(SDL_GAMEPAD_BUTTON_NORTH, SOS_PROMPTS_XBOX) == "Y" &&
                  ControllerButtonDisplayName(SDL_GAMEPAD_BUTTON_NORTH, SOS_PROMPTS_PLAYSTATION) == "Triangle" &&
                  ControllerButtonDisplayName(SDL_GAMEPAD_BUTTON_NORTH, SOS_PROMPTS_AUTOMATIC) == "Y / Triangle",
              "one physical button, shown as Y, Triangle or both by prompt style");
        Check(CheatsMenuHelp("Press F10 while playing.", "F8") == "Press F8 while playing.",
              "the cheats help follows the Cheats menu hotkey");
    }
    {
        LauncherSettings settings(file);
        ResetKeys(settings);
        Check(SavedKey(settings, SOS_KEY_HOTKEY_ONLINE_MENU) == SDL_SCANCODE_F9 && SavedOnlineChord(settings) == 0 &&
                  std::string(sos_online_chords[0].label) == "L3 + R3",
              "the online menu defaults to F9 and L3 + R3");
        Check(PortHotkeyConflict(settings, SOS_KEY_HOTKEY_ONLINE_MENU, SDL_SCANCODE_F10) != nullptr &&
                  PortHotkeyConflict(settings, SOS_KEY_HOTKEY_CHEATS_MENU, SDL_SCANCODE_F9) != nullptr &&
                  PortHotkeyConflict(settings, SOS_KEY_HOTKEY_ONLINE_MENU, SDL_SCANCODE_SPACE) != nullptr &&
                  PortHotkeyConflict(settings, SOS_KEY_CROSS, SDL_SCANCODE_F9) != nullptr &&
                  PortHotkeyConflict(settings, SOS_KEY_CROSS, SDL_SCANCODE_W) == nullptr &&
                  PortHotkeyConflict(settings, SOS_KEY_HOTKEY_ONLINE_MENU, SDL_SCANCODE_F7) == nullptr,
              "the online menu key is shared with no hotkey and no game control");
        Check(IsValidSetting(SOS_ONLINE_CHORD_KEY, "back+r3") && IsValidSetting(SOS_ONLINE_CHORD_KEY, "off") &&
                  !IsValidSetting(SOS_ONLINE_CHORD_KEY, "banana"),
              "a saved controller combination is one of the presets");
        Check(OnlineChordUses(0, SDL_GAMEPAD_BUTTON_LEFT_STICK) && !OnlineChordUses(0, SDL_GAMEPAD_BUTTON_NORTH) &&
                  !OnlineChordUses(sos_online_chord_from_name("off"), SDL_GAMEPAD_BUTTON_LEFT_STICK),
              "a combination knows its own buttons");
        SetKey(settings, SOS_KEY_HOTKEY_ONLINE_MENU, SDL_SCANCODE_F7);
        settings.Set(SOS_ONLINE_CHORD_KEY, "r1+l3");
        Check(settings.Save(), "the online shortcuts save");
        SosKeyMap map;
        sos_keys_load(Utf8(file).c_str(), &map);
        Check(map.scancode[SOS_KEY_HOTKEY_ONLINE_MENU] == SDL_SCANCODE_F7 &&
                  map.online_chord == sos_online_chord_from_name("r1+l3") &&
                  SavedOnlineChord(LauncherSettings(file)) == map.online_chord,
              "the runtime and the launcher read the saved online shortcuts");
        ResetKeys(settings);
        Check(SavedKey(settings, SOS_KEY_HOTKEY_ONLINE_MENU) == SDL_SCANCODE_F9 && SavedOnlineChord(settings) == 0 &&
                  settings.Save(),
              "Reset Keys restores both online shortcuts");
    }

    {
        PadCapture capture;
        constexpr uint32_t south = 1u << SDL_GAMEPAD_BUTTON_SOUTH;
        constexpr uint32_t north = 1u << SDL_GAMEPAD_BUTTON_NORTH;
        Check(!capture.Active(), "no controller capture before it starts");
        capture.Begin(south, 10);
        Check(capture.Step(south, south, 10, false) < 0 && capture.Active(),
              "the frame that starts the capture accepts no button");
        Check(capture.Step(south, south, 11, false) < 0 && capture.Active(),
              "the button that started the capture stays ignored while held");
        Check(capture.Step(0, 0, 12, false) < 0 && capture.Active(), "releasing the starting button keeps waiting");
        Check(capture.Step(0, south, 13, false) == SDL_GAMEPAD_BUTTON_SOUTH && !capture.Active(),
              "releasing and pressing A binds A");
        capture.Begin(south, 20);
        Check(capture.Step(south, north, 21, false) == SDL_GAMEPAD_BUTTON_NORTH,
              "another button pressed while A is held is captured");
        capture.Begin(0, 30);
        Check(capture.Step(0, north, 31, true) < 0 && !capture.Active(), "cancelling ends the capture");
        capture.Begin(0, 40);
        Check(capture.Step(0, north, 40, false) < 0 && capture.Active(), "the starting frame accepts nothing");
        Check(capture.Step(0, north, 41, false) == SDL_GAMEPAD_BUTTON_NORTH, "the next button is captured");
        LauncherSettings keep(file);
        SetSkipDialogueButton(keep, SDL_GAMEPAD_BUTTON_WEST);
        capture.Begin(0, 50);
        capture.Step(0, north, 51, true);
        Check(SavedSkipDialogueButton(keep) == SDL_GAMEPAD_BUTTON_WEST,
              "cancelling the capture keeps the previous controller button");
    }

    Check(sos_detailed_logging(Utf8(file).c_str()) == 1, "detailed logging defaults on");
    {
        LauncherSettings settings(file);
        settings.SetBool(kDetailedLoggingKey, false);
        settings.Save();
    }
    Check(sos_detailed_logging(Utf8(file).c_str()) == 0, "detailed logging off is read by the loader");
    Check(sos_detailed_logging(nullptr) == 1, "detailed logging without a file is on");
    Check(sos_hermes_unlock_from_file(Utf8(file).c_str()) == 0, "saved Hermes Mode off is read by the loader");
    {
        LauncherSettings settings(file);
        settings.SetBool(kUnlockHermesModeKey, false);
        settings.Save();
    }
    Check(sos_hermes_unlock_from_file(Utf8(file).c_str()) == 0, "Hermes Mode early unlock off is read by the loader");
    {
        const LauncherSettings settings(file);
        Check(!settings.GetBool(kUnlockHermesModeKey, false), "saved Hermes Mode off is read back by the launcher");
    }
    {
        LauncherSettings settings(file);
        settings.SetBool(kUnlockHermesModeKey, true);
        settings.Save();
    }
    Check(sos_hermes_unlock_from_file(Utf8(file).c_str()) == 1, "Hermes Mode early unlock on is read by the loader");
    {
        const LauncherSettings settings(file);
        Check(settings.GetBool(kUnlockHermesModeKey, false), "saved Hermes Mode on is read back by the launcher");
    }
    Check(sos_hermes_unlock_from_file(nullptr) == 0, "Hermes Mode early unlock without a file is off");
    Check(sos_pit_unlock_from_file(Utf8(file).c_str()) == 0, "turning Hermes Mode on leaves The Pit off");
    {
        LauncherSettings settings(file);
        settings.SetBool(kUnlockHermesModeKey, false);
        settings.SetBool(kUnlockThePitKey, true);
        settings.Save();
    }
    Check(sos_pit_unlock_from_file(Utf8(file).c_str()) == 1, "The Pit early unlock on is read by the loader");
    Check(sos_hermes_unlock_from_file(Utf8(file).c_str()) == 0, "turning The Pit on leaves Hermes Mode off");
    {
        LauncherSettings settings(file);
        Check(settings.GetBool(kUnlockThePitKey, false), "saved The Pit on is read back by the launcher");
        settings.SetBool(kUnlockThePitKey, false);
        settings.Save();
    }
    Check(sos_pit_unlock_from_file(Utf8(file).c_str()) == 0, "The Pit early unlock off is read by the loader");
    Check(sos_pit_unlock_from_file(nullptr) == 0, "The Pit early unlock without a file is off");

    for (const bool enabled : {true, false, true}) {
        LauncherSettings settings(file);
        settings.SetBool(kRevealFullMapKey, enabled);
        Check(settings.Save(), "Reveal Full Map saves");
        const LauncherSettings restored(file);
        Check(restored.GetBool(kRevealFullMapKey, false) == enabled &&
              static_cast<bool>(sos_reveal_full_map_from_file(Utf8(file).c_str())) == enabled,
              "Reveal Full Map round trips through the launcher and native loader");
    }
    {
        LauncherSettings settings(file);
        settings.ResetToDefaults();
        Check(settings.Get(kRevealFullMapKey) == "0" && settings.Save() && !sos_reveal_full_map_from_file(Utf8(file).c_str()),
              "reset persists Reveal Full Map Off after it was On");
    }
    {
        std::ofstream(file, std::ios::app) << "reveal_full_map = invalid\n";
        Check(!sos_reveal_full_map_from_file(Utf8(file).c_str()), "an invalid Reveal Full Map value is Off");
    }
    for (const bool enabled : {true, false, true}) {
        LauncherSettings settings(file);
        settings.SetBool(kSkipDialogueKey, enabled);
        Check(settings.Save() && LauncherSettings(file).GetBool(kSkipDialogueKey, !enabled) == enabled &&
              static_cast<bool>(sos_skip_dialogue_from_file(Utf8(file).c_str())) == enabled,
              "Skip Dialogue round trips through the launcher and native loader");
    }
    {
        LauncherSettings settings(file);
        settings.ResetToDefaults();
        Check(settings.Get(kSkipDialogueKey) == "0" && settings.Save() && !sos_skip_dialogue_from_file(Utf8(file).c_str()),
              "reset persists Skip Dialogue Off after it was On");
        LauncherSettings reset(file);
        Check(reset.Get(SOS_SKIP_DIALOGUE_BUTTON_KEY) == SOS_SKIP_DIALOGUE_BUTTON_DEFAULT &&
                  SavedKey(reset, SOS_KEY_HOTKEY_SKIP_DIALOGUE) == SDL_SCANCODE_G,
              "Reset to Default restores the Skip Dialogue shortcuts");
    }
    SetUiLocale("en", "US");
    Check(std::string(Tr(kSkipDialogueLabel)) == "Skip Dialogue" &&
          std::string(Tr(kSkipDialogueHelp)) ==
              "Press %s or %s to skip spoken dialogue and fast-forward supported cutscenes. Customize shortcuts under "
              "Controls > Port hotkeys",
          "Skip Dialogue uses the English Gameplay copy");
    SetUiLocale("pt", "BR");
    Check(std::string(Tr(kSkipDialogueLabel)) == "Pular diálogos" &&
          std::string(Tr(kSkipDialogueHelp)) ==
              "Pressione %s ou %s para pular diálogos falados e acelerar cenas compatíveis. Personalize os atalhos em "
              "Controles > Atalhos do port",
          "Skip Dialogue uses the Brazilian Portuguese Gameplay copy");
    Check(ControllerButtonDisplayName(SDL_GAMEPAD_BUTTON_NORTH, SOS_PROMPTS_AUTOMATIC) == "Y / Triângulo" &&
              SkipDialogueHelp(LauncherSettings(file), SOS_PROMPTS_AUTOMATIC) ==
                  "Pressione G ou Y / Triângulo para pular diálogos falados e acelerar cenas compatíveis. Personalize os "
                  "atalhos em Controles > Atalhos do port",
          "the Brazilian Portuguese help names the configured shortcuts");
    SetUiLocale("en", "US");
    for (const auto& build : SupportedBuilds()) {
        if (!build.consolidated) continue;
        const auto& variant = build.consolidated->metadata;
        std::ofstream(folder / "image.json") << "{\"title_id\": \"" << build.title_id << "\", \"app_ver\": \"" << variant.app_ver
            << "\", \"sfo_version\": \"" << variant.sfo_version << "\", \"category\": \"gd\", \"content_id\": \"" << build.content_id
            << "\", \"eboot_sha256\": \"" << build.eboot_sha256 << "\"}";
        SosGameBuild selected{};
        Check(sos_game_build(Utf8(folder).c_str(), &selected) && std::string_view(selected.version) == "1.01",
              "the consolidated image report selects the 1.01 profile used by Reveal Full Map");
    }
    SetUiLocale("pt", "BR");
    Check(std::string_view(Tr(kRevealFullMapLabel)) == "Revelar mapa completo" &&
          std::string_view(Tr(kRevealFullMapHelp)) ==
              "Revela áreas não exploradas e marcadores do mapa, incluindo pontos de salvamento e templos, sem alterar seu progresso de exploração",
          "Reveal Full Map uses its Brazilian Portuguese label and help");
    SetUiLocale("en", "US");
    Check(std::string_view(Tr(kRevealFullMapLabel)) == "Reveal Full Map" &&
          std::string_view(Tr(kRevealFullMapHelp)) ==
              "Reveal unexplored areas and map markers, including save points and temples, without changing your exploration progress",
          "Reveal Full Map uses its English label and help");

    // The port's own language: one saved choice, resolved over the system locale and never replaced by it.
    Check(UiLanguageIsPortuguese(kUiLanguageSystem, "pt", "BR") && !UiLanguageIsPortuguese(kUiLanguageSystem, "pt", "PT") &&
              !UiLanguageIsPortuguese(kUiLanguageSystem, "en", "US"),
          "System language follows the locale: pt-BR only");
    Check(!UiLanguageIsPortuguese("", "pt", "BR") && !UiLanguageIsPortuguese("klingon", "pt", "BR"),
          "no saved choice, or an unknown one, is English even on a pt-BR system");
    Check(UiLanguageIsPortuguese(kUiLanguagePortugueseBrazil, "en", "US") &&
              !UiLanguageIsPortuguese(kUiLanguageEnglish, "pt", "BR"),
          "an explicit language wins over the system locale");
    Check(IsValidSetting(kLauncherLanguageKey, kUiLanguageSystem) && IsValidSetting(kLauncherLanguageKey, kUiLanguageEnglish) &&
              IsValidSetting(kLauncherLanguageKey, kUiLanguagePortugueseBrazil) &&
              !IsValidSetting(kLauncherLanguageKey, "pt_BR") && !IsValidSetting(kLauncherLanguageKey, ""),
          "launcher_language takes system, english or brazilian_portuguese");
    {
        const fs::path language_file = folder / "language.ini";
        const LauncherSettings fresh(language_file);
        bool english_default = false;
        for (const ManagedSetting& setting : ManagedSettings()) {
            if (setting.key == kLauncherLanguageKey) english_default = setting.default_value == kUiLanguageEnglish;
        }
        SetUiLanguage(fresh.Get(kLauncherLanguageKey, kUiLanguageDefault), "pt", "BR");
        Check(!fresh.Has(kLauncherLanguageKey) && english_default && !UiPortuguese(),
              "a new settings file is English on a pt-BR system");
        LauncherSettings chosen(language_file);
        Check(chosen.SaveNow({{kLauncherLanguageKey, kUiLanguagePortugueseBrazil}}), "the language is saved at once");
        const std::string saved = LauncherSettings(language_file).Get(kLauncherLanguageKey, kUiLanguageDefault);
        SetUiLanguage(saved, "en", "US");
        Check(saved == kUiLanguagePortugueseBrazil && std::string(Tr("Language")) == "Idioma" &&
                  std::string(Tr("Play")) == "Jogar" && std::string(Tr("Settings")) == "Configurações" &&
                  std::string(Tr("Unlock The Pit Early")) == "Desbloquear o Poço antecipadamente",
              "a saved Portuguese (Brazil) survives a restart on an English system");
        SetUiLanguage(kUiLanguageEnglish, "pt", "BR");
        Check(!UiPortuguese() && std::string(Tr("Language")) == "Language" && std::string(Tr("Play")) == "Play",
              "a saved English stays English on a pt-BR system");
        SetUiLanguage(kUiLanguageSystem, "pt", "BR");
        Check(UiPortuguese() && std::string(Tr("Gameplay")) == "Jogabilidade", "a saved System language on a pt-BR system");
        Check(LauncherSettings(language_file).SaveNow({{kLauncherLanguageKey, kUiLanguageSystem}}) &&
                  LauncherSettings(language_file).Get(kLauncherLanguageKey, kUiLanguageDefault) == kUiLanguageSystem,
              "a saved System language is kept, not replaced by the English default");
        const std::string launcher = ReadFile(kRoot / "launcher" / "launcher.cpp");
        const size_t reset = launcher.find("settings_.ResetToDefaults();");
        Check(reset != std::string::npos &&
                  launcher.find("ApplyUiLanguage(", reset) < launcher.find("settings reset to defaults", reset),
              "resetting the settings also puts the default language on screen");
    }
    {
        const UiTextTable& table = PortugueseBrazilUiText();
        Check(table.errors.empty() && table.rows.size() > 1000, "the Portuguese (Brazil) table parses without errors");
        const auto conversions = [](const std::string& text) {
            std::string found;
            for (size_t at = text.find('%'); at != std::string::npos && at + 1 < text.size(); at = text.find('%', at + 2)) {
                found += text.substr(at, 2);
            }
            return found;
        };
        size_t mismatched = 0;
        std::string first;
        for (const UiTextRow& row : table.rows) {
            if (conversions(row.english) != conversions(row.text)) {
                if (!mismatched++) first = row.english;
            }
        }
        Check(mismatched == 0, "every translation keeps the format conversions of its English text (" + first + ")");
        const UiTextRow* value_row = nullptr;
        for (const UiTextRow& row : table.rows) {
            if (row.english.find("%s") != std::string::npos && row.english.find("%s") == row.english.rfind("%s") &&
                row.english.find('%') == row.english.rfind('%')) {
                value_row = &row;
                break;
            }
        }
        Check(value_row != nullptr, "the table has rows built around one value");
        if (value_row) {
            const auto with = [](std::string text) { return text.replace(text.find("%s"), 2, "VALUE-7"); };
            Check(TrValue(with(value_row->english)) == with(value_row->text), "text built at runtime is translated: " + value_row->english);
        }
    }
    SetUiLocale("en", "US");
    Check(std::string(Tr("Language")) == "Language" && TrValue("Waiting for VALUE") == "Waiting for VALUE",
          "English needs no table");

    Check(LauncherWanted(false, false, false, true), "an unready game always shows the launcher");
    Check(LauncherWanted(true, true, false, false), "Show this launcher on shows it");
    Check(!LauncherWanted(true, false, false, false), "Show this launcher off starts the game directly");
    Check(LauncherWanted(true, false, true, false), "Shift brings the launcher back");
    Check(!LauncherWanted(true, true, false, true), "skip once skips a ready game");

    Check(FrameRateLabel(0) == "Unlimited" && FrameRateLabel(60) == "60 FPS (Original)" && FrameRateLabel(144) == "144 FPS",
          "frame rate labels");

    std::error_code ec;
    const bool safe = fs::canonical(folder, ec) == folder && !ec;
    Check(safe, "launcher test directory is still canonical");
    if (safe) {
        fs::remove_all(folder, ec);
        Check(!ec, "launcher test directory is removed");
    }
}

void TestOptions() {
    const std::vector<WindowSize> sizes = WindowSizesFor(sos_aspect_ratios[0]);
    Check(sizes.size() == 5 && sizes.front() == WindowSize{1280, 720} && sizes[2] == kGamePictureSize &&
              sizes.back() == WindowSize{3840, 2160},
          "window sizes are the 16:9 ladder");
    const WindowSize wide = WindowSizeOf(1080, sos_aspect_ratios[sos_aspect_index("21:9")]);
    Check(wide.height == 1080 && wide.width == 2520, "window sizes follow the aspect ratio");
    Check(!ResolutionLabel(sos_resolutions[0]).empty() && IsValidSetting(kRenderResolutionKey, "4K") &&
              !IsValidSetting(kRenderResolutionKey, "480p") && IsValidSetting(kAspectRatioKey, "21:9") &&
              !IsValidSetting(kAspectRatioKey, "3:1") && IsValidSetting(kAspectRatioKey, SOS_ASPECT_AUTO_KEY) &&
              !IsValidSetting(kAspectRatioKey, "Auto"),
          "render resolution and aspect ratio values, Automatic included");
    Check(Contains(WindowSizeLabel(kGamePictureSize), "(the game's own size)"), "the game's own size is marked");
    Check(!Contains(WindowSizeLabel(WindowSize{1280, 720}), "own size"), "other sizes are not marked");
    Display small;
    small.bounds = SDL_Rect{0, 0, 1366, 768};
    small.usable = small.bounds;
    Check(WindowSizeFits(WindowSize{1280, 720}, small) && !WindowSizeFits(WindowSize{3840, 2160}, small),
          "window sizes that do not fit the display are not offered");
    Check(MonitorLabel(3, {small}).find("not connected") != std::string::npos, "missing monitor says so");
    Check(MonitorLabel(1, {small}).find("1366") != std::string::npos, "monitor label has its size");
}

void TestGameProcess() {
    Check(!SeparateGameProcessWanted(false, true) && SeparateGameProcessWanted(true, true) &&
              !SeparateGameProcessWanted(true, false),
          "overlay programs start a separate process only when available and on");
    const std::vector<std::string> arguments =
        GameProcessArguments({"--launcher", "--sos-skip-launcher", "--user", "u", "--log", "old.log", "--cpu-only"},
                             "new.log");
    const std::vector<std::string> expected = {"--user", "u", "--cpu-only", "--sos-game", "--log", "new.log"};
    Check(arguments == expected, "game process arguments drop launcher and log choices, then continue the log");
    Check(GameProcessArguments({}, "").size() == 1 && GameProcessArguments({}, "")[0] == kGameProcessArgument,
          "game process without a log is just the marker");
#ifdef _WIN32
    const std::wstring line = WindowsCommandLine(L"C:\\Program Files\\sons_of_sparta.exe", {"--log", "a b.log"});
    Check(line == L"\"C:\\Program Files\\sons_of_sparta.exe\" --log \"a b.log\"", "Windows command line quoting");
#endif
}

void TestProfile() {
    const std::span<const GameBuild> builds = SupportedBuilds();
    Check(builds.size() == 2, "two supported builds");
    for (const GameBuild& build : builds) {
        Check(std::string(build.title_id) == "CUSA57767", "supported build is a Sons title");
    }
    Check(BuildDisplayName(builds[0]) == "CUSA57767 1.00 \xC2\xB7 USA", "base build display name");
    Check(BuildMetadataText(builds[0]) == "APP_VER 1.00 \xC2\xB7 VERSION 01.00", "base build metadata text");
    Check(SupportedBuildsText() == "CUSA57767 1.00 \xC2\xB7 USA and CUSA57767 1.01 \xC2\xB7 USA", "supported builds text");
    Check(std::string(kGameTitle) == "God of War: Sons of Sparta", "game title");
    Check(std::string(kPortRepository) == "github.com/saulob/god-of-war-sons-of-sparta-pc", "port repository");
    Check(std::string(kAuthorUrl) == "https://github.com/saulob", "author URL");
    Check(std::string(kSponsorUrl) == "https://github.com/sponsors/saulob", "sponsor URL");
    const std::string summary = SettingsSummary(LauncherSettings(fs::path()), &builds[0]);
    Check(Contains(summary, "Settings: God of War: Sons of Sparta PC v") && Contains(summary, "CUSA57767 1.00"),
          "run log settings line names the game and build");
    Check(Contains(Lower(summary), "online play"), "run log settings names online play");
}

// Clears are gold; Defeats and Deaths red; every other card keeps a neutral icon. Deaths show a dash until a run observed
// them, and an unknown value never takes an accent.
void TestLeaderboardCards() {
    const std::string page = ReadFile(kRoot / "launcher" / "leaderboard_page.cpp");
    Check(Contains(page, "{\"Clears\", CountText(c->clears), M::kClears, StatAccent::kClear}") &&
              Contains(page, "{\"Defeats\", CountText(c->defeats), M::kDefeats, StatAccent::kDefeat}") &&
              Contains(page, "{\"Total Deaths\", Optional(c->deaths), M::kDeaths, StatAccent::kDefeat,"),
          "Community: Clears gold, Defeats and Total Deaths red");
    for (const char* neutral : {"{\"Pit Runs\", CountText(c->runs), M::kRuns}", "{\"Win Rate\", rate(c->win_rate), M::kWinRate}",
                                "{\"Unique Participants\", CountText(c->participants), M::kParticipants}",
                                "{\"Solo Runs\", CountText(c->solo_runs), M::kSolo}",
                                "{\"Local Co-op Runs\", CountText(c->local_runs), M::kLocalCoop}",
                                "{\"Online Co-op Runs\", CountText(c->online_runs), M::kOnlineCoop}",
                                "{\"Online Duos\", CountText(c->duos), M::kDuos}", "{\"Rooms Cleared\", CountText(c->rooms_cleared), M::kRooms}",
                                "{\"Time Played\", FormatDuration(c->play_ms), M::kTime}"}) {
        Check(Contains(page, neutral), std::string("Community neutral card with its icon: ") + neutral);
    }
    const size_t records = page.find("void LeaderboardPage::DrawMyRecords(");
    const std::string mine = records == std::string::npos ? std::string() : page.substr(records);
    size_t cards = 0;
    for (size_t at = mine.find("DrawCards(ui, {"); at != std::string::npos; at = mine.find("DrawCards(ui, {", at + 1)) ++cards;
    Check(cards == 1 && !Contains(mine, "Competitive Records") && !Contains(mine, "The Pit Progress"),
          "My Records: one card section, not Pit Progress plus Competitive Records");
    std::string last = "";
    bool order = true;
    for (const char* label : {"\"Total Runs\"", "\"Clears\"", "\"Defeats\"", "\"Deaths\"", "\"Personal Best\"", "\"Deepest Run\"",
                              "\"Global Rank\"", "\"Friends Rank\""}) {
        const size_t at = mine.find(std::string("{") + label);
        order = order && at != std::string::npos && (last.empty() || at > mine.find(last));
        last = std::string("{") + label;
    }
    Check(order && Contains(mine, "              4);"), "My Records: eight cards in four columns, in the approved order");
    Check(Contains(mine, "local(&LocalRecords::played), MetricIcon::kRuns") &&
              Contains(mine, "local(&LocalRecords::cleared), MetricIcon::kClears, StatAccent::kClear") &&
              Contains(mine, "local(&LocalRecords::defeated), MetricIcon::kDefeats, StatAccent::kDefeat") &&
              Contains(mine, "Optional(local_deaths), MetricIcon::kDeaths, StatAccent::kDefeat"),
          "My Records: Runs, Clears, Defeats and Deaths come from the local history");
    Check(Contains(mine, "mine ? Optional(mine->best_score) : \"--\", MetricIcon::kTrophy") &&
              Contains(mine, "MetricIcon::kRooms") && Contains(mine, "rank(&MyRecords::score_rank), MetricIcon::kGlobe") &&
              Contains(mine, "rank(&MyRecords::friends_score_rank), MetricIcon::kFriends"),
          "My Records: Personal Best, Deepest Run and the ranks come from the server answer and dash without it");
    Check(!Contains(mine, "r->played + mine") && !Contains(mine, "mine->runs") && !Contains(mine, "mine->clears"),
          "My Records: local and server counters are never added or repeated");
    Check(Contains(page, "void LeaderboardPage::DrawEligibilitySummary(") && Contains(mine, "DrawEligibilitySummary(ui, *r)") &&
              Contains(page, "\"Pending Submissions\"") && Contains(page, "r.ineligible() > 0 ? IntegrityColor(t, IntegrityTone::kIneligible) : t.dim"),
          "My Records: a compact eligibility summary follows the cards; ineligible turns red only above zero");
    Check(Contains(page, "Optional(r.PendingDelivery(account_))") && !Contains(page, "r.pending") && Contains(page, "DeliveryLabel(run, local_->records)"),
          "Pending Submissions come from the delivery queue and show a dash when it cannot be read; runs are labelled by delivery");
    const std::string service = ReadFile(kRoot / "src" / "pit_telemetry_service.cpp");
    Check(Contains(service, "event.set(\"publish\", bool(g_sender))") && Contains(service, "MarkDelivery(g_user_dir"),
          "history runs record their publication consent and the lobby's answer");
    Check(Contains(mine, "DrawLocalRuns(ui)") && Contains(mine, "mine->duos") && Contains(mine, "mine->notes") && Contains(mine, "mine->has_trophies"),
          "My Records: run history, mode, duo, trophy and rejected-result details are kept");
    Check(Contains(page, "Pit Runs: every run that started. Clears: runs completed successfully. Defeats: runs that ended in defeat. "),
          "the page tells Runs, Clears, Defeats and Deaths apart");
    Check(Contains(page, "Historical death data unavailable"), "older runs say their deaths are unavailable");
    Check(!Contains(page, "deaths are not counted by the game") && !Contains(page, "Enemies defeated and deaths"),
          "the page no longer claims deaths cannot be counted");
    Check(page.find("DrawMetricIcon(draw, ImVec2(min.x + layout.icon_x") < page.find("draw->AddText(number_font, number_h, ImVec2(min.x + layout.value_x") &&
              page.find("CardLayout(pad, number_h, s,") != std::string::npos,
          "the icon is drawn before the value, through the one shared layout");
    Check(Contains(page, "known ? card.accent") && Contains(page, "card.value != \"--\""), "an unknown value never takes an accent");
    Check(Contains(page, "StarMark()") && Contains(page, "MetricShapes(icon)") && Contains(page, "accent == StatAccent::kNone ? t.dim : tint"),
          "icons come from the shared shapes; neutral icons are muted");
    Check(Contains(page, "case Column::kClears:") && Contains(page, "RightAligned(CountText(row.clears), kGold)") &&
              Contains(page, "row.deaths ? AccentTint(t, StatAccent::kDefeat) : t.dim"),
          "Players table: gold Clears, red Deaths and a neutral dash when unknown");
}

void TestLauncherSource() {
    const std::string source = ReadFile(kRoot / "launcher" / "launcher.cpp");
    const auto has = [&](std::string_view needle, const std::string& what) { Check(Contains(source, needle), what); };
    has("c.hints = kLauncherHints;", "footer hints come from launcher_input.h (Start is PLAY too)");
    has("c.note = \"Play applies the changes. Save keeps them without starting.\";", "footer note is exact");
    has("c.sponsor = {\"Sponsor on GitHub\", kSponsorUrl, sponsor_icon_};", "footer Sponsor on GitHub configured");
    has("c.save_on_play = false;", "Save and Play are separate");
    Check(Contains(source, "WithAction(") && Contains(source, "kAccent, Hex(palette::kActionEdge), Hex(palette::kActionLink)"),
          "Midnight theme with palette actions");
    has("c.branding.fade_into_page = false;", "header does not fade into the page");
    has("{\"PC PORT   \\xC2\\xB7   \", \"\"}", "subtitle: PC PORT");
    has("{\"v\" SOS_PORT_VERSION \"   \\xC2\\xB7   \", \"\"}", "subtitle: version");
    has("{\"BY SAULOB\", kAuthorUrl}", "subtitle: author link");
    Check(!Contains(source, "SAULO B"), "BY SAULO B is absent");
    has("c.branding.title = \"GOD OF WAR: SONS OF SPARTA\";", "header title");
    has("DisplayFramebufferScale", "header art follows the framebuffer scale");
    has("page_icons_.try_emplace({page, pixels})", "icon textures are cached per size");
    has("PageIconTexture(page, pixels)", "every page gets its icon");
    has("trg::SetTranslator(&TranslateLauncherText)", "translator installed");
    has("PlacementTracker", "window placement tracked");
    has("SavePlacement(placement_.Flush())", "window placement saved on exit");
    has("ShiftHeldAtStart() || config->force_show != 0", "Shift and --launcher bring the launcher back");
    has("ui.Toggle(\"Show this launcher\", kShowLauncherHelp, kShowLauncherKey, true, \"Off\", \"On\")", "Show this launcher row");

    for (const char* label : {"\"Display mode\"", "\"Window size\"", "\"Monitor\"", "\"Aspect Ratio\"", "\"Graphics card\"", "\"VSync\"",
                              "\"Presentation\"", "\"Scaling and sharpening\"", "\"Upscaling\"", "\"Sharpening\"",
                              "\"Sharpening strength\""}) {
        has(label, std::string("Display page row ") + label);
    }
    has("{\"windowed\", \"Windowed\"}, {\"borderless\", \"Borderless Fullscreen\"}", "Display modes");
    has("\"Off\", \"FSR 1\"", "Upscaling off/FSR 1");
    for (const char* label : {"\"Render resolution\"", "\"Anti-aliasing\"", "\"Texture filtering\""}) {
        has(label, std::string("Graphics page row ") + label);
    }
    has("\"Off\", \"SMAA\"", "Anti-aliasing off/SMAA");
    has("{{\"0\", \"Game\"}, {\"2\", \"2x\"}, {\"4\", \"4x\"}, {\"8\", \"8x\"}, {\"16\", \"16x\"}}", "Texture filtering choices");
    for (const char* label : {"\"Frame rate\"", "\"Frame rate in title\"", "\"Render resolution in title\"", "\"Frame counter\"",
                              "\"Skip Intro\"", "\"Unlock Hermes Mode\"", "\"Unlock The Pit Early\"", "\"Allow overlay programs\""}) {
        has(label, std::string("Gameplay page row ") + label);
    }
    has("for (const int fps : {30, 60, 90, 120, 144, 165, 240, 0})", "frame rate choices");
    has("ui.Toggle(\"Frame counter\", kFrameCounterHelp, kShowFrameCounterKey, false, \"Hidden\", \"Shown\")", "Frame counter toggle");
    has("build_ && build_->skip_intro", "Skip Intro only where the build supports it");
    has("ui.Toggle(\"Unlock Hermes Mode\", kUnlockHermesModeHelp, kUnlockHermesModeKey, false, \"Off\", \"On\")",
        "Unlock Hermes Mode toggle defaults off");
    has("ui.Toggle(\"Unlock The Pit Early\", kUnlockThePitHelp, kUnlockThePitKey, false, \"Off\", \"On\")",
        "Unlock The Pit Early toggle defaults off");
    has("Unlock The Pit of Agonies without completing the main story", "Unlock The Pit Early description");
    const size_t skip_intro = source.find("ui.Toggle(\"Skip Intro\"");
    const size_t hermes = source.find("ui.Toggle(\"Unlock Hermes Mode\"");
    const size_t overlay = source.find("ui.Toggle(\"Allow overlay programs\"");
    Check(skip_intro != std::string::npos && skip_intro < hermes && hermes < overlay, "Hermes follows Skip Intro in Gameplay");
    const size_t pit = source.find("ui.Toggle(\"Unlock The Pit Early\"");
    Check(pit != std::string::npos && hermes < pit && pit < overlay, "The Pit follows Hermes in Gameplay");
    const size_t map = source.find("ui.Toggle(kRevealFullMapLabel, kRevealFullMapHelp, kRevealFullMapKey, false, \"Off\", \"On\")");
    Check(map != std::string::npos && pit < map && map < overlay, "Reveal Full Map follows The Pit in Gameplay and defaults to Off");
    Check(!Contains(source, "Asian Menu Buttons") && !Contains(source, "Local co-op") && !Contains(source, "kAsianMenuButtons"),
          "Controls has no Asian Menu Buttons or Local co-op");
    Check(!Contains(source, "\"Not available\"") && !Contains(source, "\"Unavailable\""), "no unavailable row text outside the cheat model");
    for (const char* label : {"\"Keyboard defaults\"", "\"Keyboard controls\"", "\"Port hotkeys\"", "\"Reset to defaults\"",
                              "ui.KeyBindRow", "\"Click a key, then press the new one. Esc cancels. A key can be used for more than one control.\"",
                              "\"Controller\"", "\"Keyboard\""}) {
        has(label, std::string("Controls page ") + label);
    }
    has("SkipDialogueHelp(settings_, PromptStyle())", "the Gameplay description names the saved Skip Dialogue shortcuts");
    has("ControllerButtonRow(ui)", "Port hotkeys lists the Skip Dialogue controller button");
    has("action == SOS_KEY_HOTKEY_SKIP_DIALOGUE", "the controller button follows Window mode in Port hotkeys");
    has("PortHotkeyConflict(settings_, action, scancode)", "the port hotkeys refuse each other's keys");
    has("OnlineChordRow(ui)", "Controls offers the online menu controller combination");
    has("OnlineChordUses(SavedOnlineChord(settings_), button)", "Skip Dialogue refuses a button of the combination");
    has("CheatsMenuHelp(Tr(cheats::kLauncherHelp), menu_key)", "the Cheats page names the saved Cheats menu key");
    for (const char* label : {"ui.SponsorCard", "\"Game files\"", "\"Saves and settings\"", "\"Settings file\"", "\"Show settings file\"",
                              "\"Reset settings\"", "\"Reset all settings\"", "\"Diagnostics\"", "\"Detailed logging\"",
                              "\"Logs folder\"", "{\"Port version\"", "{\"Game\"", "{\"Renderer\"", "{\"Platform\"",
                              "\"Libraries\"", "SDL %d.%d.%d", "Dear ImGui %s", "TRG Launcher %s", "ui.Link(kPortRepository, kPortUrl)"}) {
        has(label, std::string("About page ") + label);
    }
    for (const char* label : {"\"Reinstall game...\"", "\"Install game...\"", "\"Install update...\"", "\"Remove update\"",
                              "ui.StatusCard", "ui.TaskProgress(install_)", "\"Ready to play\"", "BuildMetadataText(*build_)"}) {
        has(label, std::string("Play page ") + label);
    }
    Check(Contains(source, "case PageId::kCheats:") && Contains(source, "PageCheats(ui)"), "the Cheats page is drawn by PageCheats");
    Check(Contains(source, "case PageId::kOnline:") && Contains(source, "online_page_->Draw(ui)") &&
              Contains(source, "online_page_->Tick(settings_") && Contains(source, "online_page_->PlayNeedsTest(settings_)") &&
              Contains(source, "online_page_->PointToConnectionTest()"),
          "the Online page is drawn by OnlinePage and gates PLAY on its Connection test");
    Check(fs::is_regular_file(kRoot / "launcher" / "online_page.cpp") && fs::is_regular_file(kRoot / "launcher" / "online_page.h"),
          "the Online page implementation is present");
    Check(Contains(ReadFile(kRoot / "launcher" / "options.h"), "kCheats") &&
              Contains(ReadFile(kRoot / "launcher" / "page_icons.cpp"), "{PageId::kCheats, \"cheats.svg\""),
          "Cheats page id and icon are present");
    has("bug_report_page_->Draw(ui, facts)", "Bug Report page draws the bug report page");
    has("trophy_page_->Draw(ui)", "Trophies page draws the trophy page");
    has("trg::update::UpdateController", "updater is part of the launcher");
    has("DrawUpdateBanner", "update banner is drawn");
    Check(Contains(source, "kInstallTitle[] = \"Select your Sons of Sparta base game package\""), "install chooser title");

    int pages = 0;
    for (size_t at = source.find("case PageId::k"); at != std::string::npos; at = source.find("case PageId::k", at + 1)) {
        ++pages;
    }
    Check(pages >= 8, "every page is built");
}

void TestDocumentation() {
    const std::string readme = ReadFile(kRoot / "README.md");
    Check(Contains(readme, "## Hermes Mode"), "README has a Hermes Mode section");
    Check(Contains(readme, "Unlock Hermes Mode") && Contains(readme, "speedrun mode"),
          "README explains the Hermes Mode option and the original mode");
    {
        // The Hermes section must state the default the code actually has (kDefaults, "0"): off. Wording may vary
        // ("off by default" or "disabled by default"), but it must say so inside the Hermes Mode section itself.
        const size_t from = readme.find("## Hermes Mode");
        const size_t to = from == std::string::npos ? from : readme.find("\n## ", from + 3);
        const std::string section = from == std::string::npos ? std::string() : readme.substr(from, to == std::string::npos ? std::string::npos : to - from);
        std::string hermes_default;
        for (const ManagedSetting& setting : ManagedSettings()) {
            if (setting.key == kUnlockHermesModeKey) hermes_default = setting.default_value;
        }
        const bool says_off = Contains(section, "off by default") || Contains(section, "disabled by default");
        const bool says_on = Contains(section, "on by default") || Contains(section, "enabled by default");
        Check(hermes_default == "0" && says_off && !says_on,
              "README's Hermes Mode section states the option is off by default, as the code default is");
    }
    Check(Contains(readme, "cannot be changed afterward"), "README states the save's mode is fixed");
    Check(Contains(readme, "## The Pit of Agonies") && Contains(readme, "Unlock The Pit Early"), "README explains The Pit option");
}

void TestOnlineBackend() {
    Check(fs::is_regular_file(kRoot / "launcher" / "online_page.cpp") && fs::is_regular_file(kRoot / "launcher" / "online_page.h"),
          "the launcher has the Online page");
    Check(fs::is_regular_file(kRoot / "src" / "online" / "online_service.cpp") &&
              fs::is_regular_file(kRoot / "src" / "online" / "pit_sync.cpp"),
          "the game has the online service and Pit sync");
    const std::vector<std::string> forbidden = {"DCP_DASHBOARD_TOKEN", "dcp-lobby", "DragonsCrownPro", "alienation-lobby",
                                                "ALN_DASHBOARD_TOKEN", "el-chavo-kart-pc", "ECK_LOBBY"};
    for (const fs::path& path : SourceFiles(kRoot / "launcher")) {
        const std::string name = Relative(path);
        if (name.find("launcher/third_party/") == 0 || name.find("launcher/updater/third_party/") == 0) continue;
        const std::string text = ReadFile(path);
        for (const std::string& word : forbidden) Check(!Contains(text, word), name + " has no " + word);
    }
    Check(Contains(ReadFile(kRoot / "launcher" / "bug_report_page.h"), "MyReports"),
          "the Bug Report page includes My reports");
    Check(Contains(ReadFile(kRoot / "launcher" / "bug_report_link.h"), "ResolveBugReportConfig"),
          "one endpoint resolver configures the report service");
    const std::string launcher_source = ReadFile(kRoot / "launcher" / "launcher.cpp");
    Check(Contains(launcher_source, "OnlinePlayRequested(settings_)") &&
              Contains(launcher_source, "cheats::kOnlineLockoutText") &&
              Contains(launcher_source, "KeepCheatsOffOnline();"),
          "Online Play locks the launcher Cheats page and turns cheats off");
    Check(Contains(launcher_source, "HandOnlineToGame(EffectiveOnlineConfig(settings))"),
          "direct startup hands the same Online configuration to the game");
}
void TestNoAlienationLeftovers() {
    const std::string a = "alien", b = "ation";
    const std::vector<std::string> words = {a + b, "aln_", "cusa04430", "cusa00062", "alienation-pc", "ALN_", "AlnPng"};
    std::vector<fs::path> files;
    for (const char* folder : {"launcher", "assets", "packaging", "tests", "src/trophies"}) {
        for (const fs::path& path : SourceFiles(kRoot / folder)) {
            files.push_back(path);
        }
    }
    for (const char* script : {"tools/test_launcher.ps1", "tools/test_updater.ps1", "tools/test_trophies.ps1"}) {
        files.push_back(kRoot / script);
    }
    for (const fs::path& path : files) {
        const std::string name = Relative(path);
        if (name == "tests/launcher_tests.cpp" || name.find("third_party/") != std::string::npos) {
            continue;
        }
        const std::string text = Lower(ReadFile(path));
        for (const std::string& word : words) {
            Check(!Contains(text, Lower(word)), name + " has no " + word);
        }
    }
    const std::string patches = ReadFile(kRoot / "gpu" / "patches" / "trg-launcher" / "0016-download-watchdog.patch");
    Check(!Contains(patches, "ALNHTTP") && !Contains(patches, "DCPHTTP"), "TRG download patch has no other project's marker");
}

void TestTrgPatchSet() {
    const fs::path folder = kRoot / "gpu" / "patches" / "trg-launcher";
    std::vector<std::string> names;
    for (const fs::directory_entry& entry : fs::directory_iterator(folder)) {
        if (entry.path().extension() == ".patch") {
            names.push_back(entry.path().filename().string());
        }
    }
    std::sort(names.begin(), names.end());
    Check(names.size() >= 21, "TRG launcher keeps the patches the launcher tests read");
    for (size_t i = 0; i < names.size(); ++i) {
        char prefix[8];
        std::snprintf(prefix, sizeof(prefix), "%04zu-", i + 1);
        Check(names[i].rfind(prefix, 0) == 0, "TRG patch numbering is continuous: " + names[i]);
    }
    Check(names.size() > 20 && names[19] == "0020-action-edge-width.patch", "TRG action edge width patch is twentieth");
    Check(names.size() > 20 && names[20] == "0021-download-hardening.patch", "TRG download hardening patch is twenty-first");
    const std::string hardening = names.size() > 20 ? ReadFile(folder / names[20]) : std::string();
    for (const char* needle : {"enum class HttpFailure", "IsSensitiveHeader", "ResolveRedirect", "retry_after_ms",
                               "kConnectTimeout", "kReceiveTimeout", "kTotalTimeout", "kHttpsDowngrade", "kSizeLimit"}) {
        Check(Contains(hardening, needle), std::string("TRG download hardening patch has ") + needle);
    }
    Check(!Contains(hardening, "ALNHTTP") && !Contains(hardening, "DCPHTTP"), "TRG download hardening patch has no other project's marker");
    const std::string deps = ReadFile(kRoot / "gpu" / "deps.txt");
    Check(Contains(deps, "b384a28c712c9320eea8f9d50639dec49981b6c1"), "TRG Launcher 1.1.0 pin");
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--settings") {
        TestSettings();
        std::printf("%d checks, %d failures\n", g_checks, g_failures);
        return g_failures == 0 ? 0 : 1;
    }
    TestPages();
    TestIcons();
    TestSponsorAsset();
    TestPalette();
    TestSponsorPalette();
    TestActionEdge();
    TestVersion();
    TestApplicationIcon();
    TestHeaderArt();
    TestHeaderArtAsset();
    TestSettings();
    TestOptions();
    TestGameProcess();
    TestProfile();
    TestLauncherSource();
    TestLeaderboardCards();
    TestDocumentation();
    TestOnlineBackend();
    TestNoAlienationLeftovers();
    TestTrgPatchSet();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
