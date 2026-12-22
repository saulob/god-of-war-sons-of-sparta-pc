#include <cstdint>
#include <cstdlib>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#include "updater/install_transaction.h"
#include "updater/update_job.h"
#include "updater/update_paths.h"
#include "updater/update_platform.h"

namespace {

enum ExitCode {
  kSuccess = 0,
  kBadJob = 2,
  kParentWaitFailed = 3,
  kInvalidJob = 4,
  kBackupFailed = 5,
  kInstallFailedRolledBack = 6,
  kRestartFailedRolledBack = 7,
  kInstallFailedRollbackFailed = 8,
  kRestartFailedRollbackFailed = 9,
  kUpdateInProgress = 10,
  kInsufficientSpace = 11,
  kRecoveryFailed = 12,
  kInterrupted = 13,
};

ExitCode CodeFor(trg::update::InstallStatus status) {
  using trg::update::InstallStatus;
  switch (status) {
    case InstallStatus::kSuccess:
      return kSuccess;
    case InstallStatus::kInvalidJob:
      return kInvalidJob;
    case InstallStatus::kBackupFailed:
      return kBackupFailed;
    case InstallStatus::kInstallFailedRolledBack:
      return kInstallFailedRolledBack;
    case InstallStatus::kInstallFailedRollbackFailed:
      return kInstallFailedRollbackFailed;
    case InstallStatus::kRestartFailedRolledBack:
      return kRestartFailedRolledBack;
    case InstallStatus::kRestartFailedRollbackFailed:
      return kRestartFailedRollbackFailed;
    case InstallStatus::kInsufficientSpace:
      return kInsufficientSpace;
    case InstallStatus::kRecoveryFailed:
      return kRecoveryFailed;
    case InstallStatus::kInterrupted:
      return kInterrupted;
  }
  return kInvalidJob;
}

// One installation is replaced by one helper at a time, however many launchers started one.
std::wstring InstallLockName(const std::filesystem::path& install_dir) {
  std::error_code ec;
  const std::filesystem::path canonical = std::filesystem::weakly_canonical(install_dir, ec);
  const std::wstring text = (ec ? install_dir : canonical).wstring();
  std::uint64_t hash = 14695981039346656037ull;
  for (const wchar_t c : text) {
    hash ^= std::uint64_t(std::towlower(c));
    hash *= 1099511628211ull;
  }
  static constexpr wchar_t kDigits[] = L"0123456789abcdef";
  std::wstring name = L"Local\\TrgUpdate-";
  for (int shift = 60; shift >= 0; shift -= 4) {
    name += kDigits[(hash >> shift) & 0xF];
  }
  return name;
}

// A job that failed validation must not start a program outside the installation it names.
bool RestartAllowed(const trg::update::UpdateJob& job) {
  return job.install_dir.is_absolute() && job.restart_executable.is_absolute() &&
         trg::update::PathIsWithin(job.restart_executable, job.install_dir);
}

std::string ArgumentsText(const std::vector<std::string>& arguments) {
  std::string text;
  for (const std::string& argument : arguments) {
    if (!text.empty()) {
      text += ' ';
    }
    text += argument;
  }
  return text;
}

// The copy inside the installation may itself be one of the files to restore, so a copy outside it does the work.
int RelaunchOutsideInstallation(const std::filesystem::path& self, const std::filesystem::path& install_dir,
                                unsigned long parent_pid) {
  std::error_code ec;
  const std::filesystem::path temp = std::filesystem::temp_directory_path(ec);
  if (ec || temp.empty()) {
    return kRecoveryFailed;
  }
  const std::filesystem::path folder = temp / (std::string(trg::update::kWorkspacePrefix) + "recover-" +
                                               std::to_string(GetCurrentProcessId()) + "-" +
                                               std::to_string(GetTickCount64()));
  if (!trg::update::CreateUpdateWorkspace(folder)) {
    return kRecoveryFailed;
  }
  const auto abandon = [&folder](int code) {
    trg::update::RemoveUpdateFolder(folder);
    return code;
  };
  const std::filesystem::path copy = folder / "trg-updater.exe";
  std::filesystem::copy_file(self, copy, std::filesystem::copy_options::overwrite_existing, ec);
  if (ec) {
    return abandon(kRecoveryFailed);
  }
  std::string error;
  if (parent_pid != 0 && !trg::update::WaitForProcess(parent_pid, 120000, error)) {
    return abandon(kParentWaitFailed);
  }
  const std::vector<std::string> arguments = {"--recover", trg::update::Utf8Path(install_dir), "--parent",
                                              std::to_string(GetCurrentProcessId())};
  return trg::update::LaunchApplication(copy, arguments, folder, error) ? int(kSuccess) : abandon(kRecoveryFailed);
}

int RecoverInstallation(const std::filesystem::path& install_dir, unsigned long parent_pid) {
  const std::filesystem::path self = trg::update::CurrentExecutablePath();
  if (self.empty() || !install_dir.is_absolute()) {
    return kBadJob;
  }
  if (!trg::update::HasInterruptedInstall(install_dir)) {
    return kSuccess;
  }
  if (trg::update::PathIsWithin(self, install_dir)) {
    const int code = RelaunchOutsideInstallation(self, install_dir, parent_pid);
    if (code == kRecoveryFailed) {
      trg::update::MarkRecoveryFailed(install_dir);
    }
    return code;
  }

  std::ofstream log(self.parent_path() / "trg-updater.log", std::ios::binary | std::ios::app);
  auto write = [&log](std::string_view text) {
    log << text << '\n';
    log.flush();
  };
  write("trg-updater recovery starting");
  write("install root: " + trg::update::Utf8Path(install_dir));
  const HANDLE install_lock = CreateMutexW(nullptr, TRUE, InstallLockName(install_dir).c_str());
  if (!install_lock || GetLastError() == ERROR_ALREADY_EXISTS) {
    write("another update of this installation is running");
    write("exit code: " + std::to_string(kUpdateInProgress));
    return kUpdateInProgress;
  }
  std::string error;
  if (parent_pid != 0) {
    write("waiting for parent pid " + std::to_string(parent_pid));
    if (!trg::update::WaitForProcess(parent_pid, 120000, error)) {
      write("parent wait failed: " + error);
      write("exit code: " + std::to_string(kParentWaitFailed));
      return kParentWaitFailed;
    }
  }

  trg::update::InstallOptions options;
  options.log = write;
  const trg::update::RecoveryOutcome outcome = trg::update::RecoverInterruptedInstall(install_dir, options);
  const int code = outcome.status == trg::update::RecoveryStatus::kRecovered ||
                           outcome.status == trg::update::RecoveryStatus::kNothingPending
                       ? kSuccess
                       : kRecoveryFailed;
  if (code != kSuccess) {
    write("recovery result: " + outcome.error);
  }
  if (!outcome.restart_executable.empty() && trg::update::PathIsWithin(outcome.restart_executable, install_dir)) {
    if (trg::update::LaunchApplication(outcome.restart_executable, outcome.restart_arguments, install_dir, error,
                                       true)) {
      write("previous launcher restarted");
    } else {
      write("could not restart the previous launcher: " + error);
    }
  }
  write("exit code: " + std::to_string(code));
  return code;
}

}  // namespace

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
  // It runs from a temporary folder and imports only Windows: later DLL loads come from System32 alone.
  SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
  int argument_count = 0;
  wchar_t** arguments = CommandLineToArgvW(GetCommandLineW(), &argument_count);
  if (!arguments) {
    return kBadJob;
  }
  std::filesystem::path job_path;
  std::optional<std::filesystem::path> recover_dir;
  unsigned long parent_pid = 0;
  for (int i = 1; i + 1 < argument_count; ++i) {
    const std::wstring_view name(arguments[i]);
    if (name == L"--job") {
      job_path = std::filesystem::path(arguments[++i]);
    } else if (name == L"--recover") {
      recover_dir = std::filesystem::path(arguments[++i]);
    } else if (name == L"--parent") {
      parent_pid = std::wcstoul(arguments[++i], nullptr, 10);
    }
  }
  const bool bare = argument_count <= 1;
  LocalFree(arguments);
  if (recover_dir) {
    return RecoverInstallation(*recover_dir, parent_pid);
  }
  // Started by hand from the installation: undo an update that was interrupted there.
  if (bare) {
    return RecoverInstallation(trg::update::CurrentExecutablePath().parent_path(), 0);
  }
  if (job_path.empty()) {
    return kBadJob;
  }

  std::ofstream log(job_path.parent_path() / "trg-updater.log", std::ios::binary | std::ios::app);
  auto write = [&log](std::string_view text) {
    log << text << '\n';
    log.flush();
  };

  write("trg-updater starting");
  write("job: " + trg::update::Utf8Path(job_path));

  std::string error;
  const std::optional<trg::update::UpdateJob> job = trg::update::ReadUpdateJob(job_path, error);
  if (!job) {
    write("job read failed: " + error);
    write("exit code: " + std::to_string(kBadJob));
    return kBadJob;
  }
  if (!job->log_file.empty()) {
    log.close();
    log.open(job->log_file, std::ios::binary | std::ios::app);
  }
  const HANDLE install_lock = CreateMutexW(nullptr, TRUE, InstallLockName(job->install_dir).c_str());
  if (!install_lock || GetLastError() == ERROR_ALREADY_EXISTS) {
    write("another update of this installation is running");
    write("exit code: " + std::to_string(kUpdateInProgress));
    return kUpdateInProgress;
  }
  write("install root: " + trg::update::Utf8Path(job->install_dir));
  write("staging root: " + trg::update::Utf8Path(job->staging_dir));
  write("manifest: " + trg::update::Utf8Path(job->manifest_file));
  write("restart executable: " + trg::update::Utf8Path(job->restart_executable));
  write("restart arguments: " + ArgumentsText(job->restart_arguments));
  write("waiting for parent pid " + std::to_string(job->parent_pid));
  if (!trg::update::WaitForProcess(job->parent_pid, 120000, error)) {
    write("parent wait failed: " + error);
    write("exit code: " + std::to_string(kParentWaitFailed));
    return kParentWaitFailed;
  }
  write("parent exited");

  trg::update::InstallOptions options;
  options.log = write;
  const trg::update::InstallOutcome outcome = trg::update::InstallFiles(*job, options, true);
  const ExitCode code = CodeFor(outcome.status);
  if (outcome.status == trg::update::InstallStatus::kSuccess) {
    write("install result: success");
    write("update installed and restarted");
    std::error_code ec;
    std::filesystem::remove(job_path, ec);
  } else {
    write("install result: " + outcome.error);
    std::string recovery;
    if (!RestartAllowed(*job)) {
      write("restart refused: the program is outside the installation");
    } else if (trg::update::LaunchApplication(job->restart_executable, job->restart_arguments, job->install_dir,
                                              recovery, true)) {
      write("previous launcher restarted");
    } else {
      write("could not restart the previous launcher: " + recovery);
    }
  }
  write("exit code: " + std::to_string(code));
  return code;
}
