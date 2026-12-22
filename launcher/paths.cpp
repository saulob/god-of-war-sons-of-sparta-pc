#include "paths.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "sos_launcher.h"
#include "game_files.h"
#include "recomplauncher.h"
#include "sos_instance.h"
#include "utf8.h"

namespace fs = std::filesystem;

namespace sos {
namespace {

struct Defaults {
    GameRoots roots;
    fs::path user_dir;
    fs::path logs_dir;
};

Defaults DefaultsFor(const fs::path& exe_dir) {
#ifdef __ANDROID__
    // exe_dir is the app's game folder: prepared/<build>, image/<build> and user, with the logs beside it.
    return {{exe_dir / "prepared", exe_dir / "image"}, exe_dir / "user", exe_dir.parent_path() / "logs"};
#endif
    const fs::path build = exe_dir.parent_path().parent_path().parent_path();
    const bool in_build_tree = exe_dir.filename() == "bin" && exe_dir.parent_path().parent_path().filename() == "cmake" &&
                               build.filename() == "build";
    if (in_build_tree) {
        const fs::path root = build.parent_path();
        return {{root / "game" / "prepared", build / "image"}, root / "user", build / "logs"};
    }
    return {{exe_dir / "game" / "prepared", exe_dir / "game" / "image"}, exe_dir / "user", exe_dir / "logs"};
}

fs::path OrDefault(const std::string& given, const fs::path& fallback) {
    return given.empty() ? fallback : PathFromUtf8(given);
}

bool Copy(char (&out)[4096], const fs::path& path) {
    const std::string text = Utf8(path);
    if (text.size() >= sizeof(out)) {
        return false;
    }
    std::memcpy(out, text.c_str(), text.size() + 1);
    return true;
}

} // namespace

GameRoots RecompGameRoots(const fs::path& root) { return {root / "game" / "prepared", root / "game" / "image"}; }

fs::path ControllerIconCachePath(const fs::path& image_dir, const fs::path& user_dir) {
    if (InstanceSuffix().empty()) return image_dir / "controller_icons";
    return user_dir / "controller_icons" / image_dir.filename();
}

Paths ResolvePaths(const PathRequest& request, const fs::path& exe_dir) {
    const bool managed = RecompLauncherManaged();
    Defaults defaults;
    if (managed) {
        const auto data = RecompDataFromEnvironment(exe_dir);
        if (!data.error.empty()) {
            Paths invalid;
            invalid.error = data.error;
            return invalid;
        }
        defaults = {RecompGameRoots(data.root), data.root / "user", data.root / "logs"};
    } else {
        defaults = DefaultsFor(exe_dir);
    }
    const PinnedBuild pin = managed ? PinnedBuild{} : PinnedBuildFromEnvironment(defaults.roots);
    const GamePaths active = pin.build ? BuildPaths(defaults.roots, *pin.build) : ActiveBuildPaths(defaults.roots);
    Paths paths;
    paths.error = pin.error;
    if (managed || request.boot.empty()) {
        paths.image_dir = active.image_dir;
        paths.boot = paths.image_dir / "boot.bin";
    } else {
        paths.boot = PathFromUtf8(request.boot);
        paths.image_dir = paths.boot.has_parent_path() ? paths.boot.parent_path() : fs::path(".");
    }
    paths.content_profile = managed || request.content_profile.empty() ? paths.image_dir / "content.bin"
                                                            : PathFromUtf8(request.content_profile);
    paths.app0 = OrDefault(managed ? "" : request.app0, active.app0);
    paths.user_dir = OrDefault(managed ? "" : request.user_dir, defaults.user_dir);
    paths.logs_dir = OrDefault(managed ? "" : request.logs_dir, defaults.logs_dir);
    return paths;
}

} // namespace sos

namespace sos {

#ifdef _WIN32
bool ExecutableDirectory(fs::path& dir) {
    std::wstring module(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    if (length == 0 || length >= module.size()) {
        return false;
    }
    dir = fs::path(module.substr(0, length)).parent_path();
    return true;
}
#else
bool ExecutableDirectory(fs::path& dir) {
    std::error_code ec;
    const fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    if (ec || !exe.has_parent_path()) {
        return false;
    }
    dir = exe.parent_path();
    return true;
}
#endif

namespace {

#if !defined(_WIN32) && !defined(__ANDROID__)
bool Writable(const fs::path& dir) { return access(dir.c_str(), W_OK | X_OK) == 0; }

// The portable folder (game, user, logs): SOS_PORTABLE_DIR, else the folder holding the AppImage (the AppImage's own
// mount is read-only), else next to the executable. An AppImage in a read-only folder keeps its data under
// $XDG_DATA_HOME/SonsOfSpartaPC.
fs::path PortableRoot(const fs::path& exe_dir) {
    if (const char* given = std::getenv("SOS_PORTABLE_DIR"); given && *given) {
        return PathFromUtf8(given);
    }
    const char* image = std::getenv("APPIMAGE");
    if (!image || !*image) {
        return exe_dir;
    }
    const fs::path beside = fs::path(PathFromUtf8(image)).parent_path();
    if (Writable(beside)) {
        return beside;
    }
    const char* data = std::getenv("XDG_DATA_HOME");
    const char* home = std::getenv("HOME");
    const fs::path base = data && *data ? fs::path(data) : fs::path(home ? home : ".") / ".local" / "share";
    return base / "SonsOfSpartaPC";
}
#endif

} // namespace
} // namespace sos

extern "C" int sos_logs_directory(const char* logs_dir, const char* log_file, char* out, size_t size) {
    if (!out || size == 0) {
        return 0;
    }
    fs::path directory = logs_dir && *logs_dir ? sos::PathFromUtf8(logs_dir) : fs::path();
    if (log_file && *log_file) {
        std::error_code ec;
        const fs::path file = sos::PathFromUtf8(log_file);
        const fs::path absolute = fs::absolute(file, ec);
        directory = (ec ? file : absolute).parent_path();
    }
    if (directory.empty()) {
        return 0;
    }
    const std::string text = sos::Utf8(directory);
    if (text.size() >= size) {
        return 0;
    }
    std::memcpy(out, text.c_str(), text.size() + 1);
    return 1;
}

extern "C" int sos_managed_child_log(const char* logs_dir, const char* log_file) {
    if (!log_file || !*log_file) return 0;
    std::error_code ec;
    const auto log = sos::PathFromUtf8(log_file);
    const auto name = sos::Utf8(log.filename());
    return log.is_absolute() && name.starts_with("sons_of_sparta_") && name.ends_with(".log") &&
           fs::is_regular_file(fs::symlink_status(log, ec)) && !ec &&
           fs::equivalent(log.parent_path(), sos::PathFromUtf8(logs_dir), ec) && !ec;
}

#ifdef __ANDROID__
namespace sos {
namespace {

// The executable is app_process: the game folder is the one the explicit paths name (game/user, game/image/<build>/boot.bin
// or game/prepared/<build>).
bool AndroidGameDirectory(const SosPathRequest& request, fs::path& dir) {
    if (request.user_dir && *request.user_dir) {
        dir = PathFromUtf8(request.user_dir).parent_path();
    } else if (request.boot && *request.boot) {
        dir = PathFromUtf8(request.boot).parent_path().parent_path().parent_path();
    } else if (request.app0 && *request.app0) {
        dir = PathFromUtf8(request.app0).parent_path().parent_path();
    }
    return !dir.empty() && dir.is_absolute();
}

} // namespace
} // namespace sos
#endif

extern "C" int sos_resolve_paths(const SosPathRequest* request, SosPaths* out) {
    fs::path exe_dir;
#ifdef __ANDROID__
    if (!sos::AndroidGameDirectory(*request, exe_dir)) {
        std::snprintf(out->error, sizeof(out->error), "%s", "Android needs an absolute --user, boot or --app0 path");
        return 0;
    }
#else
    if (!sos::ExecutableDirectory(exe_dir)) {
        return 0;
    }
#ifndef _WIN32
    if (!sos::RecompLauncherManaged()) exe_dir = sos::PortableRoot(exe_dir);
#endif
#endif
    const auto text = [](const char* value) { return std::string(value ? value : ""); };
    const sos::PathRequest asked{text(request->boot), text(request->content_profile), text(request->app0),
                                 text(request->user_dir), text(request->logs_dir)};
    const sos::Paths paths = sos::ResolvePaths(asked, exe_dir);
    std::snprintf(out->error, sizeof(out->error), "%s", paths.error.c_str());
    if (!paths.error.empty()) {
        return 0;
    }
    return sos::Copy(out->boot, paths.boot) && sos::Copy(out->content_profile, paths.content_profile) &&
           sos::Copy(out->app0, paths.app0) && sos::Copy(out->image_dir, paths.image_dir) &&
           sos::Copy(out->user_dir, paths.user_dir) && sos::Copy(out->logs_dir, paths.logs_dir);
}
