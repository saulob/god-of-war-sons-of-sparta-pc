#pragma once

// Temporary folders of the updater tests. Each has one owner, and what a scenario leaves behind is a failure that names
// the scenario and the path.

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace update_test {

inline int& FolderFailures() {
  static int failures = 0;
  return failures;
}

inline std::string PathText(const std::filesystem::path& path) {
  const std::u8string text = path.u8string();
  return std::string(text.begin(), text.end());
}

// The temporary folder of this process and of the programs it starts, until the scope ends.
class ScopedTemporaryFolder {
 public:
  explicit ScopedTemporaryFolder(const std::filesystem::path& folder) {
    for (const char* name : kNames) {
      const char* value = std::getenv(name);
      old_.push_back(value ? std::optional<std::string>(value) : std::nullopt);
      Set(name, folder.string());
    }
  }
  ~ScopedTemporaryFolder() {
    for (size_t i = 0; i < old_.size(); ++i) Set(kNames[i], old_[i]);
  }
  ScopedTemporaryFolder(const ScopedTemporaryFolder&) = delete;
  ScopedTemporaryFolder& operator=(const ScopedTemporaryFolder&) = delete;

 private:
  static constexpr const char* kNames[] = {"TMP", "TEMP", "TMPDIR"};
  static void Set(const char* name, const std::optional<std::string>& value) {
#if defined(_WIN32)
    _putenv_s(name, value ? value->c_str() : "");
#else
    if (value) {
      setenv(name, value->c_str(), 1);
    } else {
      unsetenv(name);
    }
#endif
  }
  std::vector<std::optional<std::string>> old_;
};

// A new folder in the temporary folder, removed by its owner only while it is still that folder and holds no link.
class TestFolder {
  const std::filesystem::path base_ = std::filesystem::canonical(std::filesystem::temp_directory_path());

 public:
  explicit TestFolder(const std::string& prefix)
      : path(base_ / (prefix + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    const auto repo = std::filesystem::canonical(SOS_SOURCE_DIR);
    if (!base_.is_absolute() || base_ == base_.root_path()) throw std::runtime_error("invalid updater test root");
    for (auto dir = base_; dir != dir.root_path(); dir = dir.parent_path()) {
      if (dir == repo || dir.filename() == ".git" || dir.filename() == ".claude") {
        throw std::runtime_error("invalid updater test root");
      }
    }
    if (!std::filesystem::create_directory(path)) throw std::runtime_error("could not create updater test directory");
  }
  ~TestFolder() {
    std::string problem;
    // A program the test started may hold its own file until it has exited.
    for (int attempt = 0; attempt < 50; ++attempt) {
      problem = Remove(attempt > 0);
      if (problem.empty()) return;
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    std::printf("  FAIL %s\n", problem.c_str());
    ++FolderFailures();
  }
  TestFolder(const TestFolder&) = delete;
  TestFolder& operator=(const TestFolder&) = delete;

  const std::filesystem::path path;

 private:
  std::string Remove(bool again) const {
    std::error_code ec;
    if (again && std::filesystem::symlink_status(path, ec).type() == std::filesystem::file_type::not_found) return {};
    const auto resolved = std::filesystem::canonical(path, ec);
    if (ec || resolved != path || resolved.parent_path() != base_) return "unsafe updater test directory: " + PathText(path);
    for (std::filesystem::recursive_directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) {
      std::error_code entry_error;
      const auto name = it->path().filename();
      if (it->is_symlink(entry_error) || name == ".git" || name == ".claude" ||
          std::filesystem::canonical(it->path(), entry_error) != it->path()) {
        return "unexpected updater test entry: " + PathText(it->path());
      }
    }
    if (!ec) std::filesystem::remove_all(path, ec);
    return ec ? "could not remove updater test directory: " + PathText(path) + " (" + ec.message() + ")" : std::string();
  }
};

// Runs a scenario with a temporary folder of its own, which it must leave empty.
template <class Run>
void RunScenario(const char* name, Run&& run) {
  std::string thrown;
  {
    TestFolder folder("u");
    try {
      const ScopedTemporaryFolder scope(folder.path);
      run();
    } catch (const std::exception& error) {
      thrown = error.what();
    }
    std::error_code ec;
    for (std::filesystem::directory_iterator it(folder.path, ec), end; !ec && it != end; it.increment(ec)) {
      std::printf("  FAIL scenario '%s' left %s\n", name, PathText(it->path()).c_str());
      ++FolderFailures();
    }
    if (ec) {
      std::printf("  FAIL scenario '%s': cannot list %s\n", name, PathText(folder.path).c_str());
      ++FolderFailures();
    }
  }
  // A broken run, not a failed check: it ends with abort's code, which no mutation gate takes for a verdict.
  if (!thrown.empty()) {
    std::printf("  scenario '%s' could not run: %s\n", name, thrown.c_str());
    std::exit(3);
  }
}

}  // namespace update_test
