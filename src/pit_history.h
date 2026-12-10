// The Pit runs played on this PC, ranked or not (user/pit_history.dat, the newest kMax), and the open record of a run in
// progress (user/pit_run_open.json), which the next start turns into an interrupted run. Never a native save.
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "net/json.h"

namespace sos::pit_history {

inline constexpr char kFile[] = "pit_history.dat";
inline constexpr char kOpenFile[] = "pit_run_open.json";
inline constexpr size_t kMax = 100;

bool Append(const std::filesystem::path& user_dir, const net::Json& run);
// Records what the lobby answered for a run ("accepted" or "rejected"); a run no longer in the history is ignored.
bool MarkDelivery(const std::filesystem::path& user_dir, const std::string& run, const std::string& status, const std::string& reason);
// Oldest first; unreadable lines are skipped.
std::vector<net::Json> Read(const std::filesystem::path& user_dir);
// The results waiting in the telemetry queue file (pit_telemetry.dat), for the launcher. Nullopt when the file cannot be read;
// a missing file is an empty queue.
struct QueuedRun {
    std::string run;
    bool eligible = false;
};
struct QueueView {
    std::string account;
    std::vector<QueuedRun> runs;
};
std::optional<QueueView> ReadQueue(const std::filesystem::path& user_dir);
bool SaveOpen(const std::filesystem::path& user_dir, const net::Json& run);
void ClearOpen(const std::filesystem::path& user_dir);
// A run the last game left open: appended to the history as interrupted, once.
std::optional<net::Json> RecoverOpen(const std::filesystem::path& user_dir);

} // namespace sos::pit_history
