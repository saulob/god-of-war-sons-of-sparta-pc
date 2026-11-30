#pragma once

#include <cstdio>
#include <span>

#include "game_install.h"

namespace sos {

struct RecompData {
    std::filesystem::path root;
    std::string error;
};

bool RecompLauncherManaged();
RecompData ValidateRecompData(const std::filesystem::path& data, const std::filesystem::path& executable_dir);
RecompData RecompDataFromEnvironment(const std::filesystem::path& executable_dir);

struct PrepareRequest {
    std::filesystem::path game;
    std::filesystem::path update;
};

enum PrepareExit { kPrepareOk, kPrepareUsage, kPrepareNoData, kPrepareRejected, kPrepareFailed, kPrepareCancelled };

std::string ParsePrepareArguments(std::span<const std::string> args, PrepareRequest& request);
int RunPrepare(const PrepareRequest& request, const GameRoots& roots, const std::function<bool()>& cancelled,
               std::FILE* out, InstallHooks hooks = {}, std::span<const GameBuild> builds = SupportedBuilds());

} // namespace sos
