#pragma once

#include <filesystem>
#include <string>

#include "game_files.h"

namespace sos {

bool ExecutableDirectory(std::filesystem::path& dir);
GameRoots RecompGameRoots(const std::filesystem::path& root);

// Empty strings ask for the default.
struct PathRequest {
    std::string boot;
    std::string content_profile;
    std::string app0;
    std::string user_dir;
    std::string logs_dir;
};

struct Paths {
    std::filesystem::path boot;
    std::filesystem::path content_profile;
    std::filesystem::path app0;
    std::filesystem::path image_dir;
    std::filesystem::path user_dir;
    std::filesystem::path logs_dir;
    std::string error; // set when SOS_GAME_BUILD names a build that cannot be used; the paths are then not usable
};

// Explicit paths win; SOS_GAME_BUILD replaces the active build. The rest are next to the executable: game\prepared\<build>, game\image\<build>, user and logs; or,
// for an executable in build\cmake\<toolchain>\bin, the repository's game\prepared\<build>, build\image\<build>, user
// and build\logs. <build> is the active build's folder (ActiveBuildPaths).
Paths ResolvePaths(const PathRequest& request, const std::filesystem::path& exe_dir);
std::filesystem::path ControllerIconCachePath(const std::filesystem::path& image_dir,
                                              const std::filesystem::path& user_dir);

} // namespace sos
