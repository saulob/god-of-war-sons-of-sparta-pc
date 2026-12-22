// Installs the game from the player's own fake PKG (or an already extracted game folder): checks it, unpacks or lays
// it out in staging folders next to the prepared game, builds the boot image, checks the result and only then swaps it
// in. Settings, saves, logs and the shader cache live elsewhere and are never touched.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "game_files.h"
#include "install_fs.h"

namespace sos {

enum class InstallStatus {
    kInstalled,
    kCancelled,
    kNotPackage,
    kUnsupportedPackage,
    kNotGameFolder,
    kWrongGame,
    kWrongVersion,
    kIncomplete,
    kIncompatibleContent,
    kReadFailed,
    kOverlapping,
    kForeignFolder,
    kNoSpace,
    kWriteFailed,
    kPrepareFailed,
    kUpdateNeedsBase,
    kUpToDate,
    kUnsupportedBuild,
    kExpectedBasePackage,
    kExpectedUpdatePackage,
    kUpdateForOtherTitle,
    kIncompatibleUpdate,
    // The installed game's longest file would not fit MAX_PATH and the process has no long paths.
    kPathTooLong,
};

const char* InstallStatusKey(InstallStatus status);

struct InstallPaths {
    size_t target = 0;
    size_t staging = 0;
    size_t longest_final = 0;
    size_t longest_staging = 0;
    std::string longest_relative;
    bool long_paths = true;
};

// What the player asked to install. An update and a base package are refused for each other's action.
enum class PackageKind { kAny, kBase, kUpdate };

struct InstallResult {
    InstallStatus status = InstallStatus::kInstalled;
    std::string detail; // for the log, not the UI
    std::vector<std::string> diagnostics; // kUnsupportedBuild: the block for the log
    std::string recognition; // a recognized package: its file, build, kind and layer, for the log
    std::string update_title_id, installed_title_id; // kUpdateForOtherTitle
    installfs::FsError fs_error;
    std::string stage; // failures only, like the two below
    uint64_t stage_done = 0, stage_total = 0;
    std::vector<std::string> leftovers;
    InstallPaths paths;
    uint64_t bytes = 0;
    size_t files = 0, linked = 0;
    const GameBuild* build = nullptr; // the build that was installed
    bool ok() const {
        return status == InstallStatus::kInstalled || status == InstallStatus::kUpToDate;
    }
};

struct InstallHooks {
    std::function<void(const char* phase)> phase;
    // Returns false to cancel. Cancelling is possible until the new files are activated.
    std::function<bool(uint64_t done, uint64_t total)> progress;
    bool replace_active = false; // install the package even when its build is the active, ready one
    PackageKind expected = PackageKind::kAny;
    // Empty: BuildBootImage. Tests replace it so synthetic files reach activation.
    std::function<std::string(const std::filesystem::path& app0, const std::filesystem::path& image)> build_image;
};

// The build is the one the source identifies as; it is installed into BuildPaths(roots, build). An update is laid over the
// installed base build of its title (kUpdateNeedsBase when that is not installed). Install update (expected kUpdate)
// refuses an update of another title than the active build's (kUpdateForOtherTitle) before anything is written. On any
// failure or cancellation that build's current installation is left as it was. The source is a .pkg file or a game folder.
InstallResult InstallGame(const std::filesystem::path& source, const GameRoots& roots, const InstallHooks& hooks = {},
                          std::span<const GameBuild> builds = SupportedBuilds());
InstallResult InstallFromPackage(const std::filesystem::path& package, const GameRoots& roots,
                                 const InstallHooks& hooks = {}, std::span<const GameBuild> builds = SupportedBuilds());
InstallResult InstallFromFolder(const std::filesystem::path& source, const GameRoots& roots,
                                const InstallHooks& hooks = {}, std::span<const GameBuild> builds = SupportedBuilds());
#ifndef _WIN32
// InstallFromPackage for a package only reachable through an open descriptor (an Android document): read with pread,
// never reopened by path. `name` stands for the source in messages and the preparation marker.
InstallResult InstallPackageDescriptor(int fd, const std::string& name, const GameRoots& roots,
                                       const InstallHooks& hooks = {},
                                       std::span<const GameBuild> builds = SupportedBuilds());
#endif

// Lays an unpacked update over an installed base game in `staged_app0`, which must not exist yet. The base game is not
// changed: its files are linked, and the update's files replace the links.
InstallResult StageUpdate(const std::filesystem::path& base_app0, const std::filesystem::path& update_dir,
                          const std::filesystem::path& staged_app0);

// True when this build's own folder is completely and correctly prepared. There is nothing to "activate": the
// effective active build is always the highest-precedence one LastPreparedBuild finds ready, automatically.
bool ActivateInstalledBuild(const GameRoots& roots, const GameBuild& build, std::span<const GameBuild> builds = SupportedBuilds());

enum class RemoveStatus { kRemoved, kNotUpdate, kNotInstalled, kForeignFolder, kInUse };

struct RemoveResult {
    RemoveStatus status = RemoveStatus::kRemoved;
    std::string detail;            // for the log, not the UI
    bool base_selected = false;    // the base is the effective active build after this removal
    bool ok() const { return status == RemoveStatus::kRemoved; }
};

// Removes an installed update build: its game folder and boot image, nothing else. The base build, the other updates,
// saves, trophies and settings live elsewhere or in other folders and are not touched; the update's files that are links
// into the base only lose that link. Both folders are first renamed aside, so a removal that cannot start changes nothing
// and one that stops halfway leaves no folder that passes as installed. The effective active build (LastPreparedBuild)
// is whichever remains highest in precedence; it is never forced.
RemoveResult RemoveInstalledUpdate(const GameRoots& roots, const GameBuild& build,
                                   std::span<const GameBuild> builds = SupportedBuilds());

// The prepared (ready) updates of one title, newest last.
std::vector<const GameBuild*> InstalledUpdatesOf(const GameRoots& roots, std::string_view title_id,
                                                 std::span<const GameBuild> builds = SupportedBuilds());

struct RemoveAllResult {
    size_t removed = 0;
    size_t failed = 0;
    std::string detail;         // for the log, not the UI
    bool base_selected = false; // the title's base build is the effective active build afterwards
    bool ok() const { return failed == 0; }
};

// Removes every installed update of one title, never the base and never another title. Each update is removed as
// RemoveInstalledUpdate does; a failure on one does not stop the others.
RemoveAllResult RemoveInstalledUpdatesOf(const GameRoots& roots, std::string_view title_id,
                                         std::span<const GameBuild> builds = SupportedBuilds());

// Deletes what an interrupted removal left aside. True when nothing is left.
bool FinishInterruptedRemovals(const GameRoots& roots, std::span<const GameBuild> builds = SupportedBuilds());

// Puts back what an installation stopped during its swap left: the previous installation when the new one was not fully
// in place, else the new one. False when something is left or another installation holds the lock.
bool FinishInterruptedInstalls(const GameRoots& roots, std::span<const GameBuild> builds = SupportedBuilds());

// True when the game was chosen in the wrong action: the update package in Install game, or the reverse.
bool RefusedPackageKind(InstallStatus status);

struct InstallMessage {
    std::string title;
    std::string text;
};
InstallMessage DescribeInstall(InstallStatus status);
InstallMessage DescribeInstall(const InstallResult& result);

} // namespace sos
