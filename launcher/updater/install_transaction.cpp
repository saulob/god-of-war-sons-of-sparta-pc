#include "updater/install_transaction.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <set>
#include <string>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "updater/sha256.h"
#include "updater/update_paths.h"
#include "updater/update_platform.h"

namespace trg::update {
namespace {

constexpr std::string_view kStateBackup = "backup";
constexpr std::string_view kStateReplace = "replace";
constexpr std::uintmax_t kSpaceMargin = 16ull << 20;

unsigned long CurrentProcessIdValue() {
#if defined(_WIN32)
  return GetCurrentProcessId();
#else
  return static_cast<unsigned long>(getpid());
#endif
}

struct ManifestEntry {
  std::string relative;
  std::filesystem::path source;
  std::filesystem::path target;
  std::filesystem::path backup;
  bool existed = false;
};

// The installation's state while it is being replaced, kept until every file is new or old again.
struct Journal {
  std::string state;
  std::filesystem::path backup_dir;
  std::filesystem::path restart;
  std::vector<std::string> arguments;
  std::vector<std::pair<std::string, bool>> entries;
};

enum class RollbackResult { kRestored, kFailed, kInterrupted };

std::string RelativePath(const std::filesystem::path& path, const std::filesystem::path& root) {
  return Utf8Path(path.lexically_relative(root));
}

void Log(const InstallOptions& options, std::string_view text) {
  if (options.log) {
    options.log(text);
  }
}

bool Stopped(const InstallOptions& options, std::string_view stage, size_t index) {
  return options.checkpoint && !options.checkpoint(stage, index);
}

std::filesystem::path JournalPath(const std::filesystem::path& install_dir) {
  return install_dir / PathFromUtf8(kInstallJournalName);
}

// The working folders of a job or record must be inside the temporary folder, apart from the installation.
bool IsDisposableFolder(const std::filesystem::path& path, const std::filesystem::path& install_dir) {
  if (path.empty() || !path.is_absolute()) {
    return false;
  }
  std::error_code ec;
  const std::filesystem::path temp = std::filesystem::temp_directory_path(ec);
  if (ec || temp.empty()) {
    return false;
  }
  return PathIsWithin(path, temp) && !PathIsWithin(temp, path) && !PathIsWithin(path, install_dir) &&
         !PathIsWithin(install_dir, path);
}

// Only a folder of this program's own workspace is deleted; one that a record merely names is kept.
void RemoveFolder(const std::filesystem::path& path, const std::filesystem::path& install_dir) {
  if (IsDisposableFolder(path, install_dir)) {
    RemoveUpdateFolder(path);
  }
}

bool ValidValue(const std::string& value) {
  return value.find_first_of("\r\n") == std::string::npos;
}

// A rename can reach the disk before the data it names, so a power cut could leave the new name empty.
bool FlushToDisk(const std::filesystem::path& path) {
#if defined(_WIN32)
  for (int attempt = 0;; ++attempt) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
      const bool flushed = FlushFileBuffers(file) != 0;
      CloseHandle(file);
      return flushed;
    }
    const DWORD error = GetLastError();
    if (attempt == 20 || (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION)) {
      return false;
    }
    Sleep(100);
  }
#else
  const int file = open(path.c_str(), O_RDONLY);
  if (file < 0) {
    return false;
  }
  const bool flushed = fsync(file) == 0;
  close(file);
  return flushed;
#endif
}

bool WriteJournal(const std::filesystem::path& install_dir, const Journal& journal) {
  std::string text = "format=1\nstate=" + journal.state + "\n";
  const std::string backup = Utf8Path(journal.backup_dir);
  const std::string restart = Utf8Path(journal.restart);
  if (!ValidValue(backup) || !ValidValue(restart)) {
    return false;
  }
  text += "backup_dir=" + backup + "\nrestart=" + restart + "\n";
  for (const std::string& argument : journal.arguments) {
    if (!ValidValue(argument)) {
      return false;
    }
    text += "arg=" + argument + "\n";
  }
  for (const auto& [relative, existed] : journal.entries) {
    text += (existed ? "old=" : "new=") + relative + "\n";
  }

  const std::filesystem::path temporary = install_dir / ".trg-update-journal.tmp";
  std::error_code ec;
  {
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    out.write(text.data(), std::streamsize(text.size()));
    out.close();
    if (!out || !FlushToDisk(temporary)) {
      std::filesystem::remove(temporary, ec);
      return false;
    }
  }
#if defined(_WIN32)
  if (MoveFileExW(temporary.c_str(), JournalPath(install_dir).c_str(),
                  MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0) {
#else
  if (rename(temporary.c_str(), JournalPath(install_dir).c_str()) != 0) {
#endif
    std::filesystem::remove(temporary, ec);
    return false;
  }
  return true;
}

bool RemoveJournal(const std::filesystem::path& install_dir) {
  std::error_code ec;
  std::filesystem::remove(JournalPath(install_dir), ec);
  return !ec;
}

bool ReadJournal(const std::filesystem::path& install_dir, Journal& journal, std::string& error) {
  const std::filesystem::path path = JournalPath(install_dir);
  if (!IsRegularFile(path)) {
    error = "The record of the interrupted update is not a file.";
    return false;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    error = "Cannot read the record of the interrupted update.";
    return false;
  }
  bool format_seen = false;
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (line.empty()) {
      continue;
    }
    const size_t equals = line.find('=');
    if (equals == std::string::npos) {
      error = "The record of the interrupted update is damaged.";
      return false;
    }
    const std::string key = line.substr(0, equals);
    const std::string value = line.substr(equals + 1);
    if (key == "format") {
      format_seen = value == "1";
    } else if (key == "state") {
      journal.state = value;
    } else if (key == "backup_dir") {
      journal.backup_dir = PathFromUtf8(value);
    } else if (key == "restart") {
      journal.restart = PathFromUtf8(value);
    } else if (key == "arg") {
      journal.arguments.push_back(value);
    } else if (key == "old" || key == "new") {
      journal.entries.emplace_back(value, key == "old");
    }
  }
  if (!format_seen || (journal.state != kStateBackup && journal.state != kStateReplace) ||
      journal.entries.empty() || journal.entries.size() > 10000) {
    error = "The record of the interrupted update is damaged.";
    return false;
  }
  return true;
}

Journal MakeJournal(const UpdateJob& job, const std::vector<ManifestEntry>& entries, std::string_view state) {
  Journal journal;
  journal.state = state;
  journal.backup_dir = job.backup_dir;
  journal.restart = job.restart_executable;
  journal.arguments = job.restart_arguments;
  for (const ManifestEntry& entry : entries) {
    journal.entries.emplace_back(entry.relative, entry.existed);
  }
  return journal;
}

bool ReadManifest(const UpdateJob& job, const InstallOptions& options, std::vector<ManifestEntry>& entries,
                  std::string& error) {
  std::ifstream in(job.manifest_file, std::ios::binary);
  if (!in) {
    error = "Cannot read the update manifest.";
    return false;
  }
  std::set<std::string> seen;
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (line.empty()) {
      continue;
    }
    std::string normalized;
    std::string reason;
    if (!NormalizeRelativePath(line, normalized, &reason)) {
      error = "The update manifest contains an unsafe path (" + reason + ").";
      return false;
    }
    if (IsProtectedRelativePath(normalized)) {
      error = "The update manifest contains a protected path: " + normalized + ".";
      return false;
    }
    if (normalized == kReleaseManifest &&
        (line != normalized || !IsRegularFile(job.staging_dir / "sons_of_sparta.exe") ||
         !IsRegularFile(job.install_dir / "sons_of_sparta.exe") || seen.contains(normalized))) {
      error = "The update manifest contains an invalid release manifest entry.";
      return false;
    }
    if (!seen.insert(normalized).second) {
      continue;
    }
    ManifestEntry entry;
    entry.relative = normalized;
    entry.source = job.staging_dir / PathFromUtf8(normalized);
    entry.target = job.install_dir / PathFromUtf8(normalized);
    entry.backup = job.backup_dir / PathFromUtf8(normalized);
    if (normalized == kReleaseManifest) {
      std::error_code ec;
      const auto status = std::filesystem::symlink_status(entry.target, ec);
      if (status.type() != std::filesystem::file_type::not_found &&
          (ec || !IsRegularFile(entry.target) || std::filesystem::hard_link_count(entry.target, ec) != 1 || ec ||
           Utf8Path(std::filesystem::canonical(entry.target, ec).filename()) != kReleaseManifest || ec)) {
        error = "The installed release manifest has an unexpected name or file type.";
        return false;
      }
    }
    if (!PathIsWithin(entry.source, job.staging_dir) || HasReparseAncestor(entry.source, job.staging_dir) ||
        !IsRegularFile(entry.source)) {
      error = "The update is missing " + normalized + ".";
      return false;
    }
    if (!PathIsWithin(entry.target, job.install_dir)) {
      error = "The update manifest points outside the installation.";
      return false;
    }
    if (HasReparseAncestor(entry.target, job.install_dir)) {
      error = "The installation contains a link that the update will not follow.";
      return false;
    }
    entries.push_back(std::move(entry));
    if (entries.size() > 10000) {
      error = "The update manifest holds too many files.";
      return false;
    }
  }
  if (entries.empty()) {
    error = "The update manifest is empty.";
    return false;
  }
  Log(options, "manifest entries: " + std::to_string(entries.size()));
  return true;
}

bool ReadExisting(std::vector<ManifestEntry>& entries, std::string& error) {
  for (ManifestEntry& entry : entries) {
    std::error_code ec;
    const std::filesystem::file_status status = std::filesystem::symlink_status(entry.target, ec);
    if (status.type() == std::filesystem::file_type::not_found) {
      entry.existed = false;
      continue;
    }
    if (ec) {
      error = "Cannot inspect " + entry.relative + ".";
      return false;
    }
    if (std::filesystem::is_symlink(status) || (std::filesystem::exists(status) && !IsRegularFile(entry.target))) {
      error = "The installation has an unexpected file at " + entry.relative + ".";
      return false;
    }
    entry.existed = std::filesystem::exists(status);
  }
  return true;
}

std::optional<std::uintmax_t> FreeSpace(const std::filesystem::path& folder, const InstallOptions& options) {
  std::filesystem::path existing = folder;
  std::error_code ec;
  while (!existing.empty() && !std::filesystem::exists(existing, ec)) {
    const std::filesystem::path parent = existing.parent_path();
    if (parent == existing) {
      break;
    }
    existing = parent;
  }
  if (options.free_space) {
    return options.free_space(existing);
  }
  const std::filesystem::space_info info = std::filesystem::space(existing, ec);
  if (ec) {
    return std::nullopt;
  }
  return info.available;
}

bool HasSpace(const UpdateJob& job, const std::vector<ManifestEntry>& entries, const InstallOptions& options,
              std::string& error) {
  std::uintmax_t install_need = kSpaceMargin;
  std::uintmax_t backup_need = kSpaceMargin;
  for (const ManifestEntry& entry : entries) {
    std::error_code ec;
    install_need += std::filesystem::file_size(entry.source, ec);
    if (entry.existed) {
      backup_need += std::filesystem::file_size(entry.target, ec);
    }
  }
  const std::optional<std::uintmax_t> install_free = FreeSpace(job.install_dir, options);
  const std::optional<std::uintmax_t> backup_free = FreeSpace(job.backup_dir, options);
  std::error_code ec;
  const bool same_volume = std::filesystem::weakly_canonical(job.install_dir, ec).root_name() ==
                           std::filesystem::weakly_canonical(job.backup_dir, ec).root_name();
  if (same_volume) {
    install_need += backup_need;
  }
  if ((install_free && *install_free < install_need) || (!same_volume && backup_free && *backup_free < backup_need)) {
    error = "There is not enough free disk space to install the update.";
    return false;
  }
  if (!install_free || !backup_free) {
    Log(options, "free disk space unknown");
  }
  return true;
}

bool ReplaceFile(const std::filesystem::path& from, const std::filesystem::path& to) {
#if defined(_WIN32)
  // A virus scanner briefly holds a freshly written file; only those errors are retried, for up to two seconds.
  for (int attempt = 0;; ++attempt) {
    if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0) {
      return true;
    }
    const DWORD error = GetLastError();
    if (attempt == 20 ||
        (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION && error != ERROR_ACCESS_DENIED)) {
      return false;
    }
    Sleep(100);
  }
#else
  return rename(from.c_str(), to.c_str()) == 0;
#endif
}

bool ReplaceFileOr(const std::filesystem::path& from, const std::filesystem::path& to,
                   const InstallOptions& options) {
  return options.replace ? options.replace(from, to) : ReplaceFile(from, to);
}

bool SameContent(const std::filesystem::path& left, const std::filesystem::path& right) {
  std::string error;
  const std::string left_hash = Sha256FileHex(left, error);
  return !left_hash.empty() && left_hash == Sha256FileHex(right, error);
}

bool MakeBackup(const std::vector<ManifestEntry>& entries, const InstallOptions& options, bool& interrupted,
                std::string& error) {
  Log(options, "backup start");
  for (size_t index = 0; index < entries.size(); ++index) {
    const ManifestEntry& entry = entries[index];
    if (!entry.existed) {
      continue;
    }
    std::error_code ec;
    std::filesystem::create_directories(entry.backup.parent_path(), ec);
    if (ec) {
      error = "Cannot create the update backup folder.";
      return false;
    }
    std::filesystem::copy_file(entry.target, entry.backup, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec || !FlushToDisk(entry.backup) || !SameContent(entry.target, entry.backup)) {
      error = "Cannot back up " + entry.relative + ".";
      return false;
    }
    if (Stopped(options, "backup", index)) {
      interrupted = true;
      return false;
    }
  }
  Log(options, "backup complete");
  return true;
}

bool VerifyCopy(const ManifestEntry& entry, std::string& error) {
  std::string hash_error;
  const std::string source_hash = Sha256FileHex(entry.source, hash_error);
  if (source_hash.empty()) {
    error = "Cannot verify " + entry.relative + ".";
    return false;
  }
  if (Sha256FileHex(entry.target, hash_error) != source_hash) {
    error = "The installed file does not match the update: " + entry.relative + ".";
    return false;
  }
  return true;
}

// Copies of the backup replace files, so the backup itself stays whole until the journal is gone.
RollbackResult Rollback(const std::vector<ManifestEntry>& installed, const InstallOptions& options,
                        std::string& error) {
  Log(options, "rollback start");
  bool ok = true;
  size_t done = 0;
  for (auto it = installed.rbegin(); it != installed.rend(); ++it) {
    const ManifestEntry& entry = *it;
    std::error_code ec;
    if (!entry.existed) {
      std::filesystem::remove(entry.target, ec);
      if (ec) {
        ok = false;
      }
    } else if (!SameContent(entry.target, entry.backup)) {  // A file still holding its old content may be in use.
      std::filesystem::path temporary;
      bool found = false;
      for (int attempt = 0; attempt < 100; ++attempt) {
        temporary = entry.target.parent_path() / (".trg-update-rollback-" + std::to_string(CurrentProcessIdValue()) +
                                                   "-" + std::to_string(attempt) + ".tmp");
        if (!std::filesystem::exists(temporary, ec) && !ec) {
          found = true;
          break;
        }
        ec.clear();
      }
      if (!found) {
        ok = false;
      } else {
        std::filesystem::create_directories(entry.target.parent_path(), ec);
        std::filesystem::copy_file(entry.backup, temporary, std::filesystem::copy_options::overwrite_existing, ec);
        if (!ec) {
          FlushToDisk(temporary);  // Restoring matters more than a failed flush.
        }
        if (ec || !ReplaceFile(temporary, entry.target)) {
          std::filesystem::remove(temporary, ec);
          ok = false;
        }
      }
    }
    if (Stopped(options, "rollback", done++)) {
      return RollbackResult::kInterrupted;
    }
  }
  if (!ok) {
    error = "The previous files could not be restored.";
    Log(options, "rollback failed");
    return RollbackResult::kFailed;
  }
  Log(options, "rollback complete");
  return RollbackResult::kRestored;
}

// Temporary copies a killed helper left beside the files it was replacing.
void RemoveLeftovers(const std::vector<ManifestEntry>& entries, const std::filesystem::path& install_dir) {
  std::set<std::filesystem::path> folders = {install_dir};
  for (const ManifestEntry& entry : entries) {
    folders.insert(entry.target.parent_path());
  }
  for (const std::filesystem::path& folder : folders) {
    std::error_code ec;
    if (!PathIsWithin(folder, install_dir) || HasReparseAncestor(folder / "x", install_dir)) {
      continue;
    }
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
      const std::string name = Utf8Path(it->path().filename());
      if (name.starts_with(".trg-update-") && name.ends_with(".tmp") && IsRegularFile(it->path())) {
        std::error_code remove_error;
        std::filesystem::remove(it->path(), remove_error);
      }
    }
  }
}

// After the journal is gone the installation is final; only then may the backup go.
void FinishTransaction(const UpdateJob& job) {
  RemoveFolder(job.backup_dir, job.install_dir);
  RemoveFolder(job.staging_dir, job.install_dir);
}

InstallOutcome RollBackInstall(const UpdateJob& job, const std::vector<ManifestEntry>& installed,
                               const InstallOptions& options, std::string error, InstallStatus restored_status,
                               InstallStatus failed_status) {
  InstallOutcome outcome;
  outcome.error = std::move(error);
  switch (Rollback(installed, options, outcome.error)) {
    case RollbackResult::kInterrupted:
      outcome.status = InstallStatus::kInterrupted;
      return outcome;
    case RollbackResult::kFailed:
      outcome.status = failed_status;
      return outcome;
    case RollbackResult::kRestored:
      break;
  }
  if (RemoveJournal(job.install_dir)) {
    FinishTransaction(job);
  }
  outcome.status = restored_status;
  return outcome;
}

bool BuildRecoveryEntries(const std::filesystem::path& install_dir, const Journal& journal,
                          std::vector<ManifestEntry>& entries, std::string& error) {
  if (!IsDisposableFolder(journal.backup_dir, install_dir)) {
    error = "The record of the interrupted update names unsafe folders.";
    return false;
  }
  if (!journal.restart.is_absolute() || !PathIsWithin(journal.restart, install_dir)) {
    error = "The record of the interrupted update names a program outside the installation.";
    return false;
  }
  for (const auto& [relative, existed] : journal.entries) {
    std::string normalized;
    if (!NormalizeRelativePath(relative, normalized) || IsProtectedRelativePath(normalized)) {
      error = "The record of the interrupted update contains an unsafe path.";
      return false;
    }
    ManifestEntry entry;
    entry.relative = normalized;
    entry.target = install_dir / PathFromUtf8(normalized);
    entry.backup = journal.backup_dir / PathFromUtf8(normalized);
    entry.existed = existed;
    if (!PathIsWithin(entry.target, install_dir) || HasReparseAncestor(entry.target, install_dir)) {
      error = "The record of the interrupted update points outside the installation.";
      return false;
    }
    if (journal.state == kStateReplace && existed && !IsRegularFile(entry.backup)) {
      error = "The backup of " + normalized + " is missing.";
      return false;
    }
    entries.push_back(std::move(entry));
  }
  return true;
}

}  // namespace

bool ValidateInstallJob(const UpdateJob& job, std::string& error) {
  error.clear();
  if (job.parent_pid == 0) {
    error = "The update job has no launcher process.";
    return false;
  }
  for (const std::filesystem::path* path : {&job.install_dir, &job.staging_dir, &job.backup_dir, &job.manifest_file,
                                            &job.restart_executable, &job.log_file}) {
    if (path->empty() || !path->is_absolute()) {
      error = "The update job contains a relative path.";
      return false;
    }
  }
  std::error_code ec;
  if (!std::filesystem::is_directory(job.install_dir, ec) || !std::filesystem::is_directory(job.staging_dir, ec)) {
    error = "The update job names a missing folder.";
    return false;
  }
  if (PathIsWithin(job.staging_dir, job.install_dir) || PathIsWithin(job.install_dir, job.staging_dir) ||
      PathIsWithin(job.backup_dir, job.install_dir) || PathIsWithin(job.install_dir, job.backup_dir) ||
      PathIsWithin(job.backup_dir, job.staging_dir) || PathIsWithin(job.staging_dir, job.backup_dir)) {
    error = "The update staging and backup folders must be separate from the installation and each other.";
    return false;
  }
  if (!IsDisposableFolder(job.staging_dir, job.install_dir) || !IsDisposableFolder(job.backup_dir, job.install_dir)) {
    error = "The update staging and backup folders must be inside the temporary folder.";
    return false;
  }
  if (PathIsWithin(job.manifest_file, job.install_dir) || PathIsWithin(job.log_file, job.install_dir)) {
    error = "The update job must not write into the installation before replacement.";
    return false;
  }
  if (!IsRegularFile(job.manifest_file)) {
    error = "The update manifest is missing.";
    return false;
  }
  if (!PathIsWithin(job.restart_executable, job.install_dir)) {
    error = "The restart program is outside the installation.";
    return false;
  }
  return true;
}

bool HasInterruptedInstall(const std::filesystem::path& install_dir) {
  std::error_code ec;
  return std::filesystem::symlink_status(JournalPath(install_dir), ec).type() != std::filesystem::file_type::not_found;
}

void MarkRecoveryFailed(const std::filesystem::path& install_dir) {
  if (IsRegularFile(JournalPath(install_dir))) {
    std::ofstream out(JournalPath(install_dir), std::ios::binary | std::ios::app);
    out << "\nrecovery_failed=1\n";
  }
}

RecoveryOutcome RecoverInterruptedInstall(const std::filesystem::path& install_dir, const InstallOptions& options) {
  RecoveryOutcome outcome;
  if (!HasInterruptedInstall(install_dir)) {
    return outcome;
  }
  Journal journal;
  std::vector<ManifestEntry> entries;
  if (!ReadJournal(install_dir, journal, outcome.error) ||
      !BuildRecoveryEntries(install_dir, journal, entries, outcome.error)) {
    Log(options, "recovery refused: " + outcome.error);
    MarkRecoveryFailed(install_dir);
    outcome.status = RecoveryStatus::kFailed;
    return outcome;
  }
  outcome.restart_executable = journal.restart;
  outcome.restart_arguments = journal.arguments;
  Log(options, "recovering interrupted update (" + journal.state + ")");

  if (journal.state == kStateReplace) {
    RemoveLeftovers(entries, install_dir);
    switch (Rollback(entries, options, outcome.error)) {
      case RollbackResult::kInterrupted:
        outcome.status = RecoveryStatus::kInterrupted;
        return outcome;
      case RollbackResult::kFailed:
        Log(options, "recovery failed: " + outcome.error);
        MarkRecoveryFailed(install_dir);
        outcome.status = RecoveryStatus::kFailed;
        return outcome;
      case RollbackResult::kRestored:
        break;
    }
  }
  RemoveLeftovers(entries, install_dir);
  if (!RemoveJournal(install_dir)) {
    outcome.error = "Cannot remove the record of the interrupted update.";
    MarkRecoveryFailed(install_dir);
    outcome.status = RecoveryStatus::kFailed;
    return outcome;
  }
  RemoveFolder(journal.backup_dir, install_dir);
  Log(options, "recovery complete");
  outcome.status = RecoveryStatus::kRecovered;
  return outcome;
}

InstallOutcome InstallFiles(const UpdateJob& job, const InstallOptions& options, bool restart) {
  InstallOutcome outcome;
  if (!ValidateInstallJob(job, outcome.error)) {
    outcome.status = InstallStatus::kInvalidJob;
    return outcome;
  }

  if (HasInterruptedInstall(job.install_dir)) {
    const RecoveryOutcome recovered = RecoverInterruptedInstall(job.install_dir, options);
    if (recovered.status != RecoveryStatus::kRecovered) {
      outcome.error = recovered.error.empty() ? "An interrupted update could not be undone." : recovered.error;
      outcome.status = recovered.status == RecoveryStatus::kInterrupted ? InstallStatus::kInterrupted
                                                                         : InstallStatus::kRecoveryFailed;
      return outcome;
    }
  }

  std::vector<ManifestEntry> entries;
  if (!ReadManifest(job, options, entries, outcome.error)) {
    outcome.status = InstallStatus::kInvalidJob;
    return outcome;
  }

  std::string restart_relative;
  if (!NormalizeRelativePath(RelativePath(job.restart_executable, job.install_dir), restart_relative)) {
    outcome.error = "The restart program is not inside the installation.";
    outcome.status = InstallStatus::kInvalidJob;
    return outcome;
  }
  if (std::none_of(entries.begin(), entries.end(),
                   [&](const ManifestEntry& entry) { return entry.relative == restart_relative; })) {
    outcome.error = "The update does not contain the launcher program.";
    outcome.status = InstallStatus::kInvalidJob;
    return outcome;
  }
  if (!ReadExisting(entries, outcome.error)) {
    outcome.status = InstallStatus::kInvalidJob;
    return outcome;
  }
  if (!HasSpace(job, entries, options, outcome.error)) {
    Log(options, "install refused: " + outcome.error);
    FinishTransaction(job);
    outcome.status = InstallStatus::kInsufficientSpace;
    return outcome;
  }

  bool interrupted = false;
  if (!WriteJournal(job.install_dir, MakeJournal(job, entries, kStateBackup))) {
    outcome.error = "Cannot record the update in the installation folder.";
  } else if (!MakeBackup(entries, options, interrupted, outcome.error)) {
    if (interrupted) {
      outcome.status = InstallStatus::kInterrupted;
      return outcome;
    }
  } else if (!WriteJournal(job.install_dir, MakeJournal(job, entries, kStateReplace))) {
    outcome.error = "Cannot record the update in the installation folder.";
  }
  if (!outcome.error.empty()) {
    Log(options, "backup failed: " + outcome.error);
    if (RemoveJournal(job.install_dir)) {
      FinishTransaction(job);
    }
    outcome.status = InstallStatus::kBackupFailed;
    return outcome;
  }

  Log(options, "replacing " + std::to_string(entries.size()) + " files");
  std::vector<ManifestEntry> installed;
  std::string failure;
  for (size_t index = 0; index < entries.size(); ++index) {
    ManifestEntry& entry = entries[index];
    std::error_code ec;
    std::filesystem::create_directories(entry.target.parent_path(), ec);
    if (ec) {
      failure = "Cannot create the folder for " + entry.relative + ".";
      break;
    }
    std::filesystem::path temporary;
    bool found = false;
    for (int attempt = 0; attempt < 100; ++attempt) {
      temporary = entry.target.parent_path() / (".trg-update-" + std::to_string(CurrentProcessIdValue()) + "-" +
                                                 std::to_string(index) + "-" + std::to_string(attempt) + ".tmp");
      if (!std::filesystem::exists(temporary, ec) && !ec) {
        found = true;
        break;
      }
      ec.clear();
    }
    if (!found) {
      failure = "Cannot find a free temporary name for " + entry.relative + ".";
      break;
    }
    std::filesystem::copy_file(entry.source, temporary, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec || !FlushToDisk(temporary)) {
      std::filesystem::remove(temporary, ec);
      failure = "Cannot write " + entry.relative + ".";
      break;
    }
    if (!ReplaceFileOr(temporary, entry.target, options)) {
      std::filesystem::remove(temporary, ec);
      failure = "Cannot replace " + entry.relative + ".";
      break;
    }
    installed.push_back(entry);
    if (!VerifyCopy(entry, failure)) {
      break;
    }
    if (Stopped(options, "replace", index)) {
      outcome.status = InstallStatus::kInterrupted;
      return outcome;
    }
  }

  if (!failure.empty()) {
    Log(options, "install failed: " + failure);
    return RollBackInstall(job, installed, options, failure, InstallStatus::kInstallFailedRolledBack,
                           InstallStatus::kInstallFailedRollbackFailed);
  }
  Log(options, "replacement complete");
  Log(options, "verification complete");

  // Removing the journal commits the update: from here on a restart keeps the new files.
  if (!RemoveJournal(job.install_dir)) {
    return RollBackInstall(job, installed, options, "Cannot finish the update record.",
                           InstallStatus::kInstallFailedRolledBack, InstallStatus::kInstallFailedRollbackFailed);
  }
  if (Stopped(options, "commit", 0)) {
    outcome.status = InstallStatus::kInterrupted;
    return outcome;
  }

  if (restart) {
    Log(options, "restart start");
    std::string restart_error;
    if (!LaunchApplication(job.restart_executable, job.restart_arguments, job.install_dir, restart_error, true)) {
      Log(options, "restart failed: " + restart_error);
      if (!WriteJournal(job.install_dir, MakeJournal(job, entries, kStateReplace))) {
        outcome.error = restart_error;
        outcome.status = InstallStatus::kRestartFailedRollbackFailed;
        return outcome;
      }
      return RollBackInstall(job, installed, options, restart_error, InstallStatus::kRestartFailedRolledBack,
                             InstallStatus::kRestartFailedRollbackFailed);
    }
    Log(options, "restart complete");
  }

  FinishTransaction(job);
  outcome.status = InstallStatus::kSuccess;
  return outcome;
}

}  // namespace trg::update
