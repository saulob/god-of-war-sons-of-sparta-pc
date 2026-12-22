#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace trg::update {

// Beside the launcher while an installation is being replaced; its presence means the replacement must be undone.
inline constexpr std::string_view kInstallJournalName = "trg-updater.pending";
// Other launchers delete any "trg-update-*" folder after a day, so this program's workspaces must not match that.
inline constexpr std::string_view kWorkspacePrefix = "sons-of-sparta-update-";
inline constexpr std::string_view kWorkspaceOwnerName = "owner.txt";
inline constexpr std::string_view kWorkspaceOwner = "god-of-war-sons-of-sparta-pc";

std::string Utf8Path(const std::filesystem::path& path);
std::filesystem::path PathFromUtf8(std::string_view text);

bool NormalizeRelativePath(std::string_view input, std::string& normalized, std::string* reason = nullptr);
bool IsSafeRelativePath(std::string_view path, std::string* reason = nullptr);
bool IsProtectedRelativePath(std::string_view normalized_path);
inline constexpr std::string_view kReleaseManifest = "recomplauncher.json";
bool PathIsWithin(const std::filesystem::path& path, const std::filesystem::path& root);
bool IsRegularFile(const std::filesystem::path& path);
bool HasReparseAncestor(const std::filesystem::path& path, const std::filesystem::path& root);

// Whether appimage is the AppImage the running program was started from: a regular Sons of Sparta AppImage outside its
// own mount, with the running program inside `appdir`.
bool IsRunningAppImage(const std::filesystem::path& appimage, const std::filesystem::path& appdir,
                       const std::filesystem::path& executable);

bool MarkUpdateWorkspace(const std::filesystem::path& path);
// Creates and marks a new workspace; nothing is left when either fails.
bool CreateUpdateWorkspace(const std::filesystem::path& path);
// A real folder directly inside the temporary folder, named and marked as this program's.
bool IsUpdateWorkspace(const std::filesystem::path& path);
// Removes a workspace or a folder inside one. Anything else, or a tree holding a link, is refused.
bool RemoveUpdateFolder(const std::filesystem::path& path);
// Removes the workspaces untouched since `cutoff`, except those still holding a backup; `stopped` ends the scan early.
// Returns how many were removed.
size_t RemoveStaleUpdateWorkspaces(std::filesystem::file_time_type cutoff, const std::function<bool()>& stopped = {});

}  // namespace trg::update
