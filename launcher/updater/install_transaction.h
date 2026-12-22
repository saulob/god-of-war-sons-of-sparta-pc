#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "updater/update_job.h"

namespace trg::update {

enum class InstallStatus {
  kSuccess,
  kInvalidJob,
  kBackupFailed,
  kInstallFailedRolledBack,
  kInstallFailedRollbackFailed,
  kRestartFailedRolledBack,
  kRestartFailedRollbackFailed,
  kInsufficientSpace,
  kRecoveryFailed,
  kInterrupted,
};

struct InstallOutcome {
  InstallStatus status = InstallStatus::kInvalidJob;
  std::string error;
};

struct InstallOptions {
  std::function<bool(const std::filesystem::path& from, const std::filesystem::path& to)> replace;
  std::function<void(std::string_view)> log;
  // Free bytes on the volume of a folder; nullopt when unknown.
  std::function<std::optional<std::uintmax_t>(const std::filesystem::path&)> free_space;
  // Tests only: returning false stops the transaction there, as if the helper had been killed.
  std::function<bool(std::string_view stage, size_t index)> checkpoint;
};

enum class RecoveryStatus { kNothingPending, kRecovered, kFailed, kInterrupted };

struct RecoveryOutcome {
  RecoveryStatus status = RecoveryStatus::kNothingPending;
  std::string error;
  std::filesystem::path restart_executable;
  std::vector<std::string> restart_arguments;
};

bool ValidateInstallJob(const UpdateJob& job, std::string& error);
InstallOutcome InstallFiles(const UpdateJob& job, const InstallOptions& options, bool restart);

bool HasInterruptedInstall(const std::filesystem::path& install_dir);
// The launcher hands an interrupted update to the helper only while it is unmarked, so a failure cannot loop.
void MarkRecoveryFailed(const std::filesystem::path& install_dir);
// Puts back every file an interrupted InstallFiles had replaced, from its verified backup.
RecoveryOutcome RecoverInterruptedInstall(const std::filesystem::path& install_dir, const InstallOptions& options);

}  // namespace trg::update
