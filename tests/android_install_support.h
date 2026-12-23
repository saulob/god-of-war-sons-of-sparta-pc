// Helpers for the Game Storage tests: checks, an isolated temporary directory and synthetic installations of every
// supported build.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "boot_image.h"
#include "game_files.h"
#include "game_install.h"
#include "game_profile.h"
#include "install_session.h"
#include "updater/update_paths.h"
#include "utf8.h"

namespace sos {

namespace fs = std::filesystem;

inline int g_failures = 0;
inline int g_checks = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            ++g_failures;                                                 \
            std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
        }                                                                 \
    } while (0)

inline bool Contains(const std::string& text, std::string_view part) {
    return text.find(part) != std::string::npos;
}

class TempDir {
public:
    TempDir() {
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        std::error_code ec;
        const fs::path raw = fs::temp_directory_path(ec);
        if (ec || raw.empty()) throw std::runtime_error("Cannot resolve the temporary directory.");
        parent_ = fs::canonical(raw, ec).lexically_normal();
        if (ec || !parent_.is_absolute() || parent_ == parent_.root_path() ||
            trg::update::PathIsWithin(parent_, SOS_SOURCE_DIR) ||
            std::any_of(parent_.begin(), parent_.end(), [](const auto& part) { return part == ".git" || part == ".claude"; })) {
            throw std::runtime_error("The storage tests need a temporary directory outside the repository.");
        }
        char name[32];
        std::snprintf(name, sizeof name, "sos-as-%08x-%d", static_cast<unsigned>(now), ++count_);
        path = (parent_ / name).lexically_normal();
        if (!fs::create_directory(path)) throw std::runtime_error("Cannot create a unique test directory.");
    }

    ~TempDir() {
        std::error_code ec;
        const fs::path resolved = fs::weakly_canonical(path, ec).lexically_normal();
        if (path.parent_path() != parent_ || !Utf8(path.filename()).starts_with("sos-as-") || ec ||
            resolved != path) {
            std::fputs("Unexpected storage test directory. Cleanup stopped.\n", stderr);
            std::abort();
        }
        fs::remove_all(path, ec);
        if (ec) {
            std::fprintf(stderr, "Cannot clean the storage test directory: %s\n", Utf8(path).c_str());
            std::abort();
        }
    }

    fs::path path;

private:
    fs::path parent_;
    static inline int count_ = 0;
};

inline void WriteAll(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("Cannot write " + Utf8(path));
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

inline std::string ReadAll(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return in ? std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()) : std::string();
}

inline std::string MakeSfo(const std::vector<std::pair<std::string, std::string>>& items) {
    std::string keys, values, entries;
    const auto le16 = [](std::string& out, unsigned v) {
        out += static_cast<char>(v & 255u);
        out += static_cast<char>((v >> 8) & 255u);
    };
    const auto le32 = [](std::string& out, unsigned v) {
        for (int i = 0; i < 4; ++i) out += static_cast<char>((v >> (8 * i)) & 255u);
    };
    for (const auto& [key, value] : items) {
        le16(entries, static_cast<unsigned>(keys.size()));
        le16(entries, 0x0204);
        le32(entries, static_cast<unsigned>(value.size() + 1));
        le32(entries, static_cast<unsigned>(value.size() + 1));
        le32(entries, static_cast<unsigned>(values.size()));
        keys += key + '\0';
        values += value + '\0';
    }
    while (keys.size() % 4 != 0) keys += '\0';
    std::string sfo(1, '\0');
    sfo += "PSF";
    le32(sfo, 0x101);
    le32(sfo, static_cast<unsigned>(20 + entries.size()));
    le32(sfo, static_cast<unsigned>(20 + entries.size() + keys.size()));
    le32(sfo, static_cast<unsigned>(items.size()));
    return sfo + entries + keys + values;
}

inline std::string LayerSfo(const GameBuild& build, const PackageLayer& layer, const char* category) {
    return MakeSfo({{"TITLE", kGameTitle},
                    {"TITLE_ID", build.title_id},
                    {"CONTENT_ID", build.content_id},
                    {"APP_VER", layer.app_ver},
                    {"VERSION", layer.sfo_version},
                    {"CATEGORY", category}});
}

// The supported builds with synthetic executables, so a synthetic installation passes the readiness check.
struct SyntheticBuilds {
    TempDir temp;
    std::vector<GameBuild> builds;
    std::vector<std::string> shas;

    SyntheticBuilds() {
        const auto supported = SupportedBuilds();
        builds.assign(supported.begin(), supported.end());
        shas.resize(builds.size());
        for (size_t i = 0; i < builds.size(); ++i) {
            const fs::path scratch = temp.path / ("eboot_" + std::to_string(i) + ".bin");
            WriteAll(scratch, Eboot(i));
            shas[i] = Sha256Hex(scratch);
            builds[i].eboot_sha256 = shas[i].c_str();
            builds[i].alternate_eboots = {};
            builds[i].consolidated = nullptr;
            builds[i].update_discmap = nullptr;
            fs::remove(scratch);
        }
    }

    std::string Eboot(size_t index) const { return std::string("synthetic-eboot-") + builds[index].folder; }

    // A game tree as a PS4 folder holds it, without preparation.
    void WriteGame(const fs::path& app0, size_t index) const {
        const GameBuild& build = builds[index];
        for (const char* name : kSharedGameFiles) WriteAll(app0 / name, "data");
        if (build.regional_archive) WriteAll(app0 / build.regional_archive, "data");
        for (const char* name : build.extra_files) WriteAll(app0 / name, "data");
        WriteAll(app0 / "eboot.bin", Eboot(index));
        WriteAll(app0 / "sce_sys" / "param.sfo", LayerSfo(build, FinishedLayer(build), "gd"));
    }

    // An installation as the installer leaves it, in the app's game folder layout.
    void Install(const fs::path& game_dir, size_t index) const { InstallAt(android::RootsOf(game_dir), index); }

    void InstallAt(const GameRoots& roots, size_t index) const {
        const GameBuild& build = builds[index];
        const GamePaths paths = BuildPaths(roots, build);
        WriteGame(paths.app0, index);
        WriteAll(paths.app0 / kPreparedMarker,
                 "{\n  \"version\": \"" + std::string(build.version) + "\",\n  \"scope\": \"full\"\n}");
        WriteAll(paths.image_dir / "boot.bin", std::string(kBootImageMagic) + "boot");
        WriteAll(paths.image_dir / "content.bin", std::string(kContentProfileMagic) + "content");
        WriteAll(paths.image_dir / "image.json", "{\n  \"title_id\": \"" + std::string(build.title_id) +
                                                     "\",\n  \"app_ver\": \"" + FinishedLayer(build).app_ver +
                                                     "\",\n  \"eboot_sha256\": \"" + shas[index] + "\"\n}");
    }

    bool Valid(const fs::path& game_dir, size_t index) const { return ValidAt(android::RootsOf(game_dir), index); }

    bool ValidAt(const GameRoots& roots, size_t index) const {
        const GameCheck check = CheckGameFiles(BuildPaths(roots, builds[index]), builds);
        return check.state == GameFileState::kValid && check.build == &builds[index];
    }
};

// Indices in SupportedBuilds().
inline constexpr size_t kBase100 = 0;
inline constexpr size_t kUpdate101 = 1;

} // namespace sos
