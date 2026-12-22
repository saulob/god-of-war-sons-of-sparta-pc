// SPDX-License-Identifier: GPL-2.0-or-later
// The Android game installation: the desktop installer (launcher/game_install.cpp) run on a package document's
// descriptor or on a copied game folder, with its phases reported as seven stages, a storage check before anything is
// written, and the result described for the session log. Plain C++, so desktop tests can build it.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>

#include "game_files.h"
#include "game_install.h"

namespace sos::android {

enum class Stage {
    kMetadata = 1,
    kValidate,
    kExtract,
    kExecutable,
    kRuntimeData,
    kVerify,
    kActivate,
};

const char* StageName(Stage stage);
Stage StageOfPhase(std::string_view phase);

// The desktop layout, prepared/<build> and image/<build>, at the active Game Storage location (game_storage.h); the
// app's game folder itself on internal storage.
GameRoots RootsOf(const std::filesystem::path& game_dir);

struct SourceInfo {
    std::string title, title_id, content_id, app_ver, version, category;
    const GameBuild* build = nullptr;
    bool update = false;
    std::string identity; // why the source is not a supported build, when it is not
};

SourceInfo DescribeSfo(const std::string& sfo, std::span<const GameBuild> builds = SupportedBuilds());
std::string SourceText(const SourceInfo& info);
// "God of War: Sons of Sparta, CUSA57767, USA, version 1.01" for the progress display.
std::string SourceSummary(const SourceInfo& info);

// What a source is, read before anything is written, for the Install Game confirmation.
struct SourceAnalysis {
    bool ok = false;
    std::string error;
    SourceInfo info;
    uint64_t payload = 0, largest_file = 0;
    size_t files = 0;
    bool installed = false;       // this build is installed and ready at `roots`
    bool base_installed = false;  // its base game is installed at `roots`
    bool title_installed = false; // any build of its title is
    uint64_t base_bytes = 0;
};
SourceAnalysis AnalyzeSfo(const std::string& sfo, const GameRoots& roots,
                          std::span<const GameBuild> builds = SupportedBuilds());
// A package's metadata and file table, read through `fd` (POSIX) or `path`; nothing is unpacked.
SourceAnalysis AnalyzePackage(int fd, const std::filesystem::path& path, const GameRoots& roots,
                              std::span<const GameBuild> builds = SupportedBuilds());

struct StoragePlan {
    uint64_t required = 0;
    uint64_t available = 0;
    bool enough() const { return available >= required; }
};
inline constexpr uint64_t kStorageMargin = 256ull << 20;
StoragePlan PlanStorage(uint64_t payload_bytes, uint64_t available_bytes);
std::string StorageText(const StoragePlan& plan);

std::string RuntimeStatus(const GameBuild* build);

struct InstallRequest {
    int fd = -1;                    // a package document's descriptor, kept open by the caller until the call returns
    std::string name;               // the source's display name
    std::filesystem::path source;   // a package file or a game folder, when there is no descriptor
    std::filesystem::path game_dir; // the app's game folder
    bool prepared = false;          // the folder is a copy of another installation's prepared build
    bool reinstall = false;         // install in full even when the package's build is the active, ready one
    std::string environment;        // build and crypto backend, for the install log
    double heartbeat_seconds = 0;   // a heartbeat line this often from its own thread; 0 for none
};

struct InstallObserver {
    std::function<void(Stage stage, const std::string& phase)> stage;
    std::function<void(const SourceInfo& source)> source;
    std::function<void(const std::string& file)> file; // not called: the desktop installer reports no file names
    std::function<bool(uint64_t done, uint64_t total)> progress; // false cancels
    std::function<void(const std::string& line)> log;
};

struct InstallOutcome {
    InstallStatus status = InstallStatus::kInstalled;
    SourceInfo source;
    std::string report;
    bool ok() const { return status == InstallStatus::kInstalled || status == InstallStatus::kUpToDate; }
};

InstallOutcome RunInstall(const InstallRequest& request, const InstallObserver& observer,
                          std::span<const GameBuild> builds = SupportedBuilds());

std::string InstalledGameInfo(const std::filesystem::path& game_dir, std::span<const GameBuild> builds = SupportedBuilds());

} // namespace sos::android
