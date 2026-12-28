// Updater tests: semantic versions, release parsing, SHA-256, ZIP path safety, staging validation and rollback.
// Run: sos-update-tests

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#endif

#include "update_restart_arguments.h"
#include "update_test_folder.h"
#include "updater/github_release.h"
#include "updater/install_transaction.h"
#include "updater/sha256.h"
#include "updater/third_party/miniz/miniz.h"
#include "release_assets.h"
#include "updater/update_job.h"
#include "updater/update_paths.h"
#include "updater/update_zip.h"
#include "updater/url_policy.h"
#include "updater/version.h"

using namespace trg::update;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                 \
  do {                                                              \
    ++g_checks;                                                     \
    if (!(cond)) {                                                  \
      ++g_failures;                                                 \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                               \
  } while (0)

#define CHECK_OUTCOME(job, expected, reason)                                                            \
  do {                                                                                                  \
    ++g_checks;                                                                                         \
    const InstallOutcome outcome_ = InstallFiles(job, {}, false);                                       \
    if (outcome_.status != (expected) || outcome_.error.find(reason) == std::string::npos) {            \
      ++g_failures;                                                                                     \
      std::printf("  FAIL %s:%d  expected status %d with \"%s\", got status %d: \"%s\"\n", __FILE__,    \
                  __LINE__, int(expected), reason, int(outcome_.status), outcome_.error.c_str());       \
    }                                                                                                   \
  } while (0)

class TempDir : public update_test::TestFolder {
 public:
  TempDir() : TestFolder("sos-update-tests-") {}
};

void WriteFile(const std::filesystem::path& path, const std::string& content) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file.write(content.data(), std::streamsize(content.size()));
}

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

std::string MakeZip(const std::vector<std::pair<std::string, std::string>>& entries) {
  mz_zip_archive archive{};
  if (mz_zip_writer_init_heap(&archive, 0, 0) == MZ_FALSE) {
    return {};
  }
  for (const auto& [name, content] : entries) {
    if (mz_zip_writer_add_mem(&archive, name.c_str(), content.data(), content.size(), MZ_BEST_COMPRESSION) ==
        MZ_FALSE) {
      mz_zip_writer_end(&archive);
      return {};
    }
  }
  void* data = nullptr;
  size_t size = 0;
  if (mz_zip_writer_finalize_heap_archive(&archive, &data, &size) == MZ_FALSE) {
    mz_zip_writer_end(&archive);
    return {};
  }
  std::string result(static_cast<const char*>(data), size);
  mz_free(data);
  mz_zip_writer_end(&archive);
  return result;
}

// The temporary folder of this process, until the scope ends: update workspaces are made inside the test's own folder.
using update_test::ScopedTemporaryFolder;

std::filesystem::path MakeWorkspace() {
  static int count = 0;
  const std::filesystem::path workspace =
      std::filesystem::temp_directory_path() / (std::string(kWorkspacePrefix) + "test-" + std::to_string(++count));
  if (!std::filesystem::create_directory(workspace) || !MarkUpdateWorkspace(workspace)) {
    throw std::runtime_error("Cannot create a test workspace.");
  }
  return workspace;
}

using FileList = std::vector<std::pair<std::string, std::string>>;
using Hashes = std::map<std::string, std::string>;

void WriteFiles(const std::filesystem::path& root, const FileList& files) {
  for (const auto& [name, content] : files) WriteFile(root / PathFromUtf8(name), content);
}

bool FilesIntact(const std::filesystem::path& root, const FileList& files) {
  return std::all_of(files.begin(), files.end(),
                     [&](const auto& file) { return ReadFile(root / PathFromUtf8(file.first)) == file.second; });
}

const FileList kPlayerFiles = {{"user/sons_of_sparta.ini", "launcher_language = english\n"},
                               {"user/savedata/GOWSOSSAVE000/save.dat", "progress"},
                               {"logs/last_run.log", "log"}};

bool HasLeftovers(const std::filesystem::path& install) {
  std::error_code ec;
  for (std::filesystem::recursive_directory_iterator it(install, ec), end; !ec && it != end; it.increment(ec)) {
    if (Utf8Path(it->path().filename()).starts_with(".trg-update-")) return true;
  }
  return false;
}

// An installation with player data and a staged update that renames a DLL and replaces the helper. The job's
// staging and backup folders are in an update workspace, as the launcher makes them.
struct TransactionScenario {
  TempDir temp;
  ScopedTemporaryFolder scope{temp.path};
  UpdateJob job;
  FileList old_files = {{"sons_of_sparta.exe", "old launcher"}, {"trg-updater.exe", "old helper"},
                        {"SDL3.dll", "old sdl"}, {"avcodec-61.dll", "old codec"}, {"README.md", "old readme"}};
  FileList new_files = {{"sons_of_sparta.exe", "new launcher"}, {"trg-updater.exe", "new helper"},
                        {"SDL3.dll", "new sdl"}, {"avcodec-62.dll", "new codec"}, {"README.md", "new readme"},
                        {"assets/launcher/new.png", "new art"}};

  TransactionScenario() {
    const std::filesystem::path workspace = MakeWorkspace();
    job.parent_pid = 1234;
    job.install_dir = temp.path / "install dir";
    job.staging_dir = workspace / "staging";
    job.backup_dir = workspace / "backup";
    job.manifest_file = temp.path / "manifest.txt";
    job.restart_executable = job.install_dir / "sons_of_sparta.exe";
    job.log_file = temp.path / "updater.log";
    std::string manifest;
    for (const auto& [name, content] : new_files) manifest += name + "\n";
    WriteFile(job.manifest_file, manifest);
    WriteFiles(job.install_dir, old_files);
    WriteFiles(job.install_dir, kPlayerFiles);
    WriteFiles(job.staging_dir, new_files);
  }
  const std::filesystem::path& install() const { return job.install_dir; }
  bool Old() const {
    return FilesIntact(install(), old_files) && !std::filesystem::exists(install() / "avcodec-62.dll") &&
           !std::filesystem::exists(install() / "assets" / "launcher" / "new.png");
  }
  bool New() const { return FilesIntact(install(), new_files); }
  bool PlayerIntact() const { return FilesIntact(install(), kPlayerFiles); }
  bool Pending() const { return HasInterruptedInstall(install()); }
};

InstallOptions StopAt(std::string stage, size_t at) {
  InstallOptions options;
  options.checkpoint = [stage, at](std::string_view now, size_t index) { return !(now == stage && index == at); };
  return options;
}

void TestInterruptedInstalls() {
  std::printf("interrupted updates are undone from the journal\n");
  {
    TransactionScenario s;
    CHECK(InstallFiles(s.job, StopAt("backup", 1), false).status == InstallStatus::kInterrupted);
    CHECK(s.Pending() && s.Old() && s.PlayerIntact());
    const RecoveryOutcome recovered = RecoverInterruptedInstall(s.install(), {});
    CHECK(recovered.status == RecoveryStatus::kRecovered);
    CHECK(recovered.restart_executable == s.job.restart_executable);
    CHECK(!s.Pending() && s.Old() && s.PlayerIntact());
    CHECK(!std::filesystem::exists(s.job.backup_dir) && !HasLeftovers(s.install()));
    CHECK(InstallFiles(s.job, {}, false).status == InstallStatus::kSuccess);
    CHECK(s.New() && s.PlayerIntact() && !s.Pending());
  }
  {
    TransactionScenario s;
    CHECK(InstallFiles(s.job, StopAt("replace", 2), false).status == InstallStatus::kInterrupted);
    CHECK(s.Pending() && ReadFile(s.install() / "sons_of_sparta.exe") == "new launcher");
    CHECK(ReadFile(s.install() / "trg-updater.exe") == "new helper");
    WriteFile(s.install() / ".trg-update-999-3-0.tmp", "partial copy");
    CHECK(RecoverInterruptedInstall(s.install(), {}).status == RecoveryStatus::kRecovered);
    CHECK(!s.Pending() && s.Old() && s.PlayerIntact());
    CHECK(!std::filesystem::exists(s.job.backup_dir) && !HasLeftovers(s.install()));
  }
  {
    TransactionScenario s;
    int replacements = 0;
    InstallOptions options = StopAt("rollback", 1);
    options.replace = [&replacements](const std::filesystem::path& from, const std::filesystem::path& to) {
      if (++replacements == 4) return false;
      std::error_code ec;
      std::filesystem::rename(from, to, ec);
      return !ec;
    };
    CHECK(InstallFiles(s.job, options, false).status == InstallStatus::kInterrupted);
    CHECK(s.Pending() && s.PlayerIntact());
    CHECK(RecoverInterruptedInstall(s.install(), StopAt("rollback", 0)).status == RecoveryStatus::kInterrupted);
    CHECK(s.Pending() && ReadFile(s.job.backup_dir / "sons_of_sparta.exe") == "old launcher");
    CHECK(RecoverInterruptedInstall(s.install(), {}).status == RecoveryStatus::kRecovered);
    CHECK(!s.Pending() && s.Old() && s.PlayerIntact() && !HasLeftovers(s.install()));
  }
  {
    TransactionScenario s;
    CHECK(InstallFiles(s.job, StopAt("commit", 0), false).status == InstallStatus::kInterrupted);
    CHECK(!s.Pending() && s.New() && s.PlayerIntact());
    CHECK(RecoverInterruptedInstall(s.install(), {}).status == RecoveryStatus::kNothingPending && s.New());
  }
  {
    TransactionScenario s;
    CHECK(InstallFiles(s.job, StopAt("replace", 1), false).status == InstallStatus::kInterrupted);
    CHECK(InstallFiles(s.job, {}, false).status == InstallStatus::kSuccess);
    CHECK(!s.Pending() && s.New() && s.PlayerIntact() && !HasLeftovers(s.install()));
  }
}

void TestUnsafeJournals() {
  std::printf("unsafe interrupted-update records\n");
  TransactionScenario s;
  const std::filesystem::path journal = s.install() / PathFromUtf8(kInstallJournalName);
  const std::filesystem::path sentinel = s.temp.path / "keep.txt";
  WriteFile(sentinel, "outside");
  const std::string restart = "restart=" + Utf8Path(s.job.restart_executable) + "\n";
  const std::vector<std::string> bodies = {
      "backup_dir=" + Utf8Path(s.temp.path) + "\n" + restart + "old=sons_of_sparta.exe\n",
      "backup_dir=" + Utf8Path(s.temp.path.root_path()) + "\n" + restart + "old=sons_of_sparta.exe\n",
      "backup_dir=" + Utf8Path(s.job.backup_dir) + "\n" + restart + "old=user/sons_of_sparta.ini\n",
      "backup_dir=" + Utf8Path(s.job.backup_dir) + "\nrestart=" + Utf8Path(s.temp.path / "x.exe") +
          "\nold=sons_of_sparta.exe\n",
      "backup_dir=" + Utf8Path(s.job.backup_dir) + "\n" + restart + "old=sons_of_sparta.exe\n",
      "damaged",
  };
  for (const std::string& body : bodies) {
    WriteFile(journal, "format=1\nstate=replace\n" + body);
    CHECK(RecoverInterruptedInstall(s.install(), {}).status == RecoveryStatus::kFailed);
    CHECK(ReadFile(journal).find("recovery_failed=1") != std::string::npos);
    CHECK(ReadFile(sentinel) == "outside" && s.Old() && s.PlayerIntact());
  }
  CHECK(InstallFiles(s.job, {}, false).status == InstallStatus::kRecoveryFailed);
  CHECK(s.Old() && s.PlayerIntact());
  CHECK(IsProtectedRelativePath(std::string(kInstallJournalName)));
}

void TestInsufficientSpace() {
  std::printf("insufficient disk space\n");
  {
    TransactionScenario s;
    InstallOptions full;
    full.free_space = [](const std::filesystem::path&) { return std::optional<std::uintmax_t>(1u << 20); };
    CHECK(InstallFiles(s.job, full, false).status == InstallStatus::kInsufficientSpace);
    CHECK(!s.Pending() && s.Old() && s.PlayerIntact() && !HasLeftovers(s.install()));
    CHECK(!std::filesystem::exists(s.job.backup_dir));
  }
  {
    TransactionScenario s;
    InstallOptions unmeasured;
    unmeasured.free_space = [](const std::filesystem::path&) { return std::optional<std::uintmax_t>(); };
    CHECK(InstallFiles(s.job, unmeasured, false).status == InstallStatus::kSuccess);
    CHECK(s.New() && s.PlayerIntact());
  }
}

void Age(const std::filesystem::path& folder, int days) {
  std::error_code ec;
  std::filesystem::last_write_time(folder,
                                   std::filesystem::file_time_type::clock::now() - std::chrono::hours(24 * days), ec);
  CHECK(!ec);
}

void TestUpdateWorkspaces() {
  std::printf("update workspaces of this program only\n");
  TempDir temp;
  const ScopedTemporaryFolder scope(temp.path);
  const std::filesystem::path expired = MakeWorkspace();
  WriteFile(expired / "staging" / "file.bin", "staged");
  const std::filesystem::path fresh = MakeWorkspace();
  const std::filesystem::path pending = MakeWorkspace();
  WriteFile(pending / "backup" / "sons_of_sparta.exe", "old launcher");
  const std::filesystem::path unmarked = temp.path / (std::string(kWorkspacePrefix) + "unmarked");
  WriteFile(unmarked / "keep.txt", "keep");
  const std::filesystem::path other_owner = temp.path / (std::string(kWorkspacePrefix) + "other-owner");
  WriteFile(other_owner / "owner.txt", "another-program");
  const std::filesystem::path generic = temp.path / "trg-update-4242-1700000000000";
  WriteFile(generic / "backup" / "game.exe", "their backup");
  for (const std::filesystem::path& folder : {expired, pending, unmarked, other_owner, generic}) Age(folder, 400);
  CHECK(!std::string_view(kWorkspacePrefix).starts_with("trg-update-"));

  CHECK(RemoveStaleUpdateWorkspaces(std::filesystem::file_time_type::max(), [] { return true; }) == 0);
  CHECK(std::filesystem::exists(expired) && std::filesystem::exists(fresh));
  CHECK(RemoveStaleUpdateWorkspaces(std::filesystem::file_time_type::clock::now() - std::chrono::hours(24)) == 1);
  CHECK(!std::filesystem::exists(expired) && std::filesystem::exists(fresh));
  CHECK(ReadFile(pending / "backup" / "sons_of_sparta.exe") == "old launcher");
  CHECK(ReadFile(unmarked / "keep.txt") == "keep" && ReadFile(other_owner / "owner.txt") == "another-program");
  CHECK(ReadFile(generic / "backup" / "game.exe") == "their backup");

  CHECK(!RemoveUpdateFolder({}) && !RemoveUpdateFolder(temp.path) && !RemoveUpdateFolder(temp.path.parent_path()));
  CHECK(!RemoveUpdateFolder(generic) && !RemoveUpdateFolder(unmarked) && !RemoveUpdateFolder(fresh.filename()));
  CHECK(!RemoveUpdateFolder(fresh / ".." / generic.filename()));
  CHECK(std::filesystem::exists(generic) && std::filesystem::exists(unmarked));
  CHECK(RemoveUpdateFolder(fresh / "staging") && std::filesystem::exists(fresh));
  CHECK(RemoveUpdateFolder(fresh) && !std::filesystem::exists(fresh));
}

void TestVersions() {
  std::printf("semantic versions\n");
  const auto v060 = ParseVersion("v0.6.0");
  const auto v060_plain = ParseVersion("0.6.0");
  const auto v0610 = ParseVersion("0.6.10");
  const auto v070 = ParseVersion("0.7.0");
  const auto v100 = ParseVersion("1.0.0");
  CHECK(v060 && v060_plain && v0610 && v070 && v100);
  CHECK(*v060 == *v060_plain);
  CHECK(!(*v0610 < *v060));
  CHECK(*v060 < *v0610);
  CHECK(*v0610 < *v070);
  CHECK(*v070 < *v100);
  CHECK(v060->CoreString() == "0.6.0");
  CHECK(v100->ToString() == "1.0.0");

  const auto rc = ParseVersion("0.3.2-rc1");
  const auto rc2 = ParseVersion("0.3.2-rc.2");
  const auto rc10 = ParseVersion("0.3.2-rc.10");
  const auto stable = ParseVersion("0.3.2");
  CHECK(rc && rc2 && rc10 && stable);
  CHECK(*rc < *stable);
  CHECK(*rc2 < *rc10);
  const auto with_build = ParseVersion("0.3.2+abc");
  CHECK(with_build && with_build->build == "abc");
  CHECK(with_build && SemanticVersion::Compare(*with_build, *stable) == 0);
  CHECK(ParseVersion("0.3.2-rc1+build.5")->prerelease.size() == 1);

  CHECK(!ParseVersion("1.0"));
  CHECK(!ParseVersion("1.0.0.0"));
  CHECK(!ParseVersion("01.0.0"));
  CHECK(!ParseVersion("1.0.0-"));
  CHECK(!ParseVersion("v"));
  CHECK(ParseVersion("V0.6.1").has_value());
}

void TestReleases() {
  std::printf("release JSON\n");
  constexpr const char* kJson = R"({
    "tag_name": "v0.7.0",
    "draft": false,
    "prerelease": false,
    "html_url": "https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/tag/v0.7.0",
    "assets": [
      {"name": "SonsOfSpartaPC-v0.7.0-windows-x64.zip",
       "browser_download_url": "https://github.com/example/release.zip",
       "size": 123456,
       "digest": "sha256:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"},
      {"name": "SonsOfSpartaPC-v0.7.0-windows-x64.zip.sha256",
       "browser_download_url": "https://github.com/example/release.zip.sha256",
       "size": 107,
       "digest": "sha256:BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB"}
    ]
  })";

  std::string error;
  const std::optional<Release> release = ParseRelease(kJson, &error);
  CHECK(release.has_value());
  CHECK(error.empty());
  if (!release) {
    return;
  }
  CHECK(release->tag == "v0.7.0");
  CHECK(release->version.CoreString() == "0.7.0");
  CHECK(IsInstallableRelease(*release));
  CHECK(release->html_url.rfind("https://", 0) == 0);
  CHECK(release->assets.size() == 2);
  const ReleaseAsset* asset = FindAsset(*release, "SonsOfSpartaPC-v0.7.0-windows-x64.zip");
  CHECK(asset != nullptr);
  CHECK(asset && asset->size == 123456);
  CHECK(asset && asset->sha256() ==
                     "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
  CHECK(FindAsset(*release, "SonsOfSpartaPC-v0.7.1-windows-x64.zip") == nullptr);
  CHECK(FindAsset(*release, "SonsOfSparta-v0.7.0-windows-x64.zip") == nullptr);
  CHECK(FindAsset(*release, "SonsOfSpartaPC-v0.7.0-x86_64.AppImage") == nullptr);

  const std::optional<Release> draft = ParseRelease(R"({
    "tag_name":"v0.7.1","draft":true,"prerelease":false,"assets":[]
  })");
  CHECK(draft && !IsInstallableRelease(*draft));
  const std::optional<Release> prerelease = ParseRelease(R"({
    "tag_name":"v0.7.1-rc1","draft":false,"prerelease":true,"assets":[]
  })");
  CHECK(prerelease && !IsInstallableRelease(*prerelease));
  const std::optional<Release> prerelease_tag = ParseRelease(R"({
    "tag_name":"v0.7.1-rc1","draft":false,"prerelease":false,"assets":[]
  })");
  CHECK(prerelease_tag && !IsInstallableRelease(*prerelease_tag));

  CHECK(!ParseRelease(R"({"tag_name": 42})").has_value());
  CHECK(!ParseRelease(R"({"tag_name": "not-a-version"})").has_value());
  CHECK(!ParseRelease("[]").has_value());
  CHECK(!ParseRelease("{").has_value());
  CHECK(!ParseRelease(R"({"tag_name":"v0.7.0","assets":{}})").has_value());
  CHECK(!ParseRelease(R"({"tag_name":"v0.7.0","assets":[{"name":"x"}]})").has_value());

  CHECK(ParseSha256Digest("sha256:abc") == std::nullopt);
  CHECK(ParseSha256Digest("md5:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa") == std::nullopt);
  CHECK(ParseSha256Digest("SHA256:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA") ==
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
  CHECK(ParseSha256File("ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789  "
                        "SonsOfSpartaPC-v0.7.0-windows-x64.zip\n") ==
        "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789");
  CHECK(ParseSha256File("not-a-hash  SonsOfSpartaPC-v0.7.0-windows-x64.zip") == std::nullopt);
}

void TestSha256() {
  std::printf("SHA-256\n");
  CHECK(Sha256Hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  CHECK(Sha256Hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  const std::string long_text(1000000, 'a');
  CHECK(Sha256Hex(long_text) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
  CHECK(Sha256Hex("The quick brown fox jumps over the lazy dog") ==
        "d7a8fbb307d7809469ca9abcb0082e4f8d5651e46d3cdb762d02d0bf37c9e592");
  CHECK(Sha256Hex("tampered") != Sha256Hex("original"));

  TempDir temp;
  const std::filesystem::path file = temp.path / "hash.bin";
  WriteFile(file, "abc");
  std::string error;
  CHECK(Sha256FileHex(file, error) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  CHECK(error.empty());
}

void TestZipAndStaging() {
  std::printf("ZIP extraction and staging\n");
  TempDir temp;
  std::string error;

  const std::filesystem::path wrapped_archive = temp.path / "wrapped.zip";
  const std::string wrapped = MakeZip({
      {"SonsOfSpartaPC-v0.7.0-windows-x64/sons_of_sparta.exe", "launcher"},
      {"SonsOfSpartaPC-v0.7.0-windows-x64/assets/launcher/header-art.png", "art"},
      {"SonsOfSpartaPC-v0.7.0-windows-x64/licenses/THIRD-PARTY-LICENSES.txt", "license"},
  });
  CHECK(!wrapped.empty());
  WriteFile(wrapped_archive, wrapped);
  const std::filesystem::path wrapped_staging = temp.path / "wrapped-staging";
  CHECK(ExtractZip(wrapped_archive, wrapped_staging, {}, error));
  std::filesystem::path wrapped_root;
  CHECK(ResolveStagingRoot(wrapped_staging, {"sons_of_sparta.exe"}, wrapped_root, error));
  CHECK(wrapped_root == wrapped_staging / "SonsOfSpartaPC-v0.7.0-windows-x64");
  CHECK(ReadFile(wrapped_root / "sons_of_sparta.exe") == "launcher");
  CHECK(ValidateStaging(wrapped_root, {"sons_of_sparta.exe", "assets/launcher/header-art.png"}, error));
  const std::vector<std::string> listed = ListStagingFiles(wrapped_root, error);
  CHECK(listed.size() == 3);
  CHECK(std::find(listed.begin(), listed.end(), "assets/launcher/header-art.png") != listed.end());
  CHECK(std::all_of(listed.begin(), listed.end(), [](const std::string& entry) { return entry.find('\\') == std::string::npos; }));

  const std::filesystem::path flat_archive = temp.path / "flat.zip";
  WriteFile(flat_archive, MakeZip({{"sons_of_sparta.exe", "launcher"},
                                   {"assets/launcher/header-art.png", "art"},
                                   {"licenses/THIRD-PARTY-LICENSES.txt", "license"}}));
  const std::filesystem::path flat_staging = temp.path / "flat-staging";
  CHECK(ExtractZip(flat_archive, flat_staging, {}, error));
  std::filesystem::path flat_root;
  CHECK(ResolveStagingRoot(flat_staging, {"sons_of_sparta.exe"}, flat_root, error));
  CHECK(flat_root == flat_staging);

  WriteFile(flat_root / "game" / "eboot.bin", "game");
  CHECK(!ValidateStaging(flat_root, {"sons_of_sparta.exe"}, error));
  std::filesystem::remove_all(flat_root / "game");

  WriteFile(flat_root / "sons_of_sparta.ini", "settings");
  CHECK(!ValidateStaging(flat_root, {"sons_of_sparta.exe"}, error));
  std::filesystem::remove(flat_root / "sons_of_sparta.ini");

  WriteFile(flat_root / "logs" / "a.log", "log");
  CHECK(!ValidateStaging(flat_root, {"sons_of_sparta.exe"}, error));
  std::filesystem::remove_all(flat_root / "logs");

  for (const char* folder : {"game", "user", "logs", "cache", "settings", "saves", "profiles"}) {
    WriteFile(flat_root / folder / "nested" / "note.txt", "x");
    CHECK(!ValidateStaging(flat_root, {"sons_of_sparta.exe"}, error));
    CHECK(ListStagingFiles(flat_root, error).empty() && !error.empty());
    std::filesystem::remove_all(flat_root / folder);
  }

  CHECK(!ValidateStaging(flat_root, {"missing.exe"}, error));

  const std::vector<std::string> unsafe_names = {
      "../evil",        "C:/evil",         "C:\\evil",       "\\\\server\\share", "a/../../b",
      "a\\..\\b",       "a//b",            "game/eboot.bin", "user/sons_of_sparta.ini",      "user_data/settings",
      "logs/a.log",     "cache/a.spv",     "savedata/SAVE0.DAT", "CUSA57767/eboot.bin", "sce_sys/param.sfo",
      "sons_of_sparta.ini",        "eboot.bin",       "param.sfo",      "game.zip",          "a/b.",
      "con",            "C:evil",
  };
  int rejected = 0;
  for (const std::string& name : unsafe_names) {
    const std::filesystem::path unsafe_archive = temp.path / "unsafe.zip";
    const std::string bytes = MakeZip({{name, "payload"}});
    CHECK(!bytes.empty());
    WriteFile(unsafe_archive, bytes);
    const std::filesystem::path unsafe_staging = temp.path / "unsafe-staging";
    std::filesystem::remove_all(unsafe_staging);
    if (!ExtractZip(unsafe_archive, unsafe_staging, {}, error)) {
      ++rejected;
    }
    CHECK(!std::filesystem::exists(temp.path / "evil"));
  }
  CHECK(rejected == int(unsafe_names.size()));
  CHECK(IsSymlinkZipEntry(0120000u << 16));
  CHECK(!IsSymlinkZipEntry(0100644u << 16));
  CHECK(!IsSymlinkZipEntry(0));

  const std::filesystem::path two_folders = temp.path / "two-folders.zip";
  WriteFile(two_folders, MakeZip({{"one/sons_of_sparta.exe", "one"}, {"two/sons_of_sparta.exe", "two"}}));
  const std::filesystem::path two_staging = temp.path / "two-staging";
  CHECK(ExtractZip(two_folders, two_staging, {}, error));
  std::filesystem::path two_root;
  CHECK(!ResolveStagingRoot(two_staging, {"sons_of_sparta.exe"}, two_root, error));

  const std::filesystem::path dot_archive = temp.path / "dot.zip";
  WriteFile(dot_archive, MakeZip({{"./sons_of_sparta.exe", "launcher"}}));
  const std::filesystem::path dot_staging = temp.path / "dot-staging";
  CHECK(ExtractZip(dot_archive, dot_staging, {}, error));
  CHECK(std::filesystem::exists(dot_staging / "sons_of_sparta.exe"));
}

std::filesystem::path MakeJob(UpdateJob& job, const std::filesystem::path& temp, const std::string& manifest_text) {
  const std::filesystem::path install = temp / "install dir";
  const std::filesystem::path staging = temp / "staging dir";
  const std::filesystem::path backup = temp / "backup dir";
  const std::filesystem::path manifest = temp / "manifest.txt";
  std::filesystem::create_directories(install);
  std::filesystem::create_directories(staging);
  WriteFile(manifest, manifest_text);
  job = {};
  job.parent_pid = 1234;
  job.install_dir = install;
  job.staging_dir = staging;
  job.backup_dir = backup;
  job.manifest_file = manifest;
  job.restart_executable = install / "sons_of_sparta.exe";
  job.log_file = temp / "updater.log";
  return install;
}

void TestJobs() {
  std::printf("update jobs\n");
  TempDir temp;
  UpdateJob job;
  const std::filesystem::path install = MakeJob(job, temp.path, "sons_of_sparta.exe\n");
  WriteFile(install / "sons_of_sparta.exe", "old launcher");
  WriteFile(job.staging_dir / "sons_of_sparta.exe", "launcher");
  job.restart_arguments = {"--user=with space", "--launcher", ""};

  std::string error;
  const std::filesystem::path job_file = temp.path / "job.txt";
  CHECK(WriteUpdateJob(job_file, job, error));
  const std::optional<UpdateJob> read = ReadUpdateJob(job_file, error);
  CHECK(read.has_value());
  if (read) {
    CHECK(read->parent_pid == 1234);
    CHECK(read->install_dir == install);
    CHECK(read->restart_arguments == job.restart_arguments);
  }

  CHECK(ValidateInstallJob(job, error));

  UpdateJob inside = job;
  inside.staging_dir = install / "staging";
  std::filesystem::create_directories(inside.staging_dir);
  CHECK(!ValidateInstallJob(inside, error));

  UpdateJob relative = job;
  relative.manifest_file = "manifest.txt";
  CHECK(!ValidateInstallJob(relative, error));

  UpdateJob outside = job;
  outside.restart_executable = temp.path / "elsewhere.exe";
  CHECK(!ValidateInstallJob(outside, error));

  UpdateJob no_manifest = job;
  no_manifest.manifest_file = temp.path / "missing.txt";
  CHECK(!ValidateInstallJob(no_manifest, error));
}

void TestManifest() {
  std::printf("manifest validation\n");
  TempDir temp;
  UpdateJob job;
  const std::filesystem::path install = MakeJob(job, temp.path, "../evil\n");
  WriteFile(install / "sons_of_sparta.exe", "old launcher");
  WriteFile(job.staging_dir / "sons_of_sparta.exe", "new launcher");
  std::string error;
  InstallOutcome outcome = InstallFiles(job, {}, false);
  CHECK(outcome.status == InstallStatus::kInvalidJob);
  CHECK(ReadFile(install / "sons_of_sparta.exe") == "old launcher");

  WriteFile(job.manifest_file, "user/sons_of_sparta.ini\n");
  WriteFile(job.staging_dir / "user" / "sons_of_sparta.ini", "replacement");
  outcome = InstallFiles(job, {}, false);
  CHECK(outcome.status == InstallStatus::kInvalidJob);
  CHECK(ReadFile(install / "sons_of_sparta.exe") == "old launcher");

  WriteFile(job.manifest_file, "missing.dll\n");
  outcome = InstallFiles(job, {}, false);
  CHECK(outcome.status == InstallStatus::kInvalidJob);

  WriteFile(job.manifest_file, "");
  outcome = InstallFiles(job, {}, false);
  CHECK(outcome.status == InstallStatus::kInvalidJob);

  WriteFile(job.manifest_file, "sons_of_sparta.exe\nrexruntime.dll\nsons_of_sparta.exe\n");
  WriteFile(job.staging_dir / "rexruntime.dll", "new runtime");
  outcome = InstallFiles(job, {}, false);
  CHECK(outcome.status == InstallStatus::kSuccess);
  CHECK(ReadFile(install / "sons_of_sparta.exe") == "new launcher");
  CHECK(ReadFile(install / "rexruntime.dll") == "new runtime");
}

void TestSameVersionReplacement() {
  std::printf("same-version replacement\n");
  TempDir temp;
  UpdateJob job;
  const std::filesystem::path install = MakeJob(job, temp.path, "app.exe\nrelease-version.txt\n");
  job.restart_executable = install / "app.exe";
  WriteFile(install / "app.exe", "DEVELOPMENT_BUILD");
  WriteFile(install / "release-version.txt", "0.6.0");
  WriteFile(install / "user" / "sons_of_sparta.ini", "player settings");
  WriteFile(install / "notes.txt", "keep me");
  WriteFile(job.staging_dir / "app.exe", "PUBLIC_RELEASE");
  WriteFile(job.staging_dir / "release-version.txt", "0.6.0");

  const InstallOutcome outcome = InstallFiles(job, {}, false);
  CHECK(outcome.status == InstallStatus::kSuccess);
  CHECK(ReadFile(install / "app.exe") == "PUBLIC_RELEASE");
  CHECK(ReadFile(install / "release-version.txt") == "0.6.0");
  CHECK(ReadFile(install / "user" / "sons_of_sparta.ini") == "player settings");
  CHECK(ReadFile(install / "notes.txt") == "keep me");
}

void TestRecompManifestArchive() {
  TempDir temp;
  const auto archive = temp.path / "update.zip";
  const std::string wrapper = "SonsOfSpartaPC-v0.1.3-windows-x64/";
  const auto contents = ReadFile(std::filesystem::path(SOS_SOURCE_DIR) / "recomplauncher.json");
  CHECK(!contents.empty());
  std::string error;
  for (const std::string& prefix : {std::string(), wrapper}) {
    const auto stage = temp.path / (prefix.empty() ? "flat-stage" : "wrapped-stage");
    WriteFile(archive, MakeZip({{prefix + "sons_of_sparta.exe", "exe"}, {prefix + "recomplauncher.json", contents}}));
    CHECK(ExtractZip(archive, stage, {}, error));
    std::filesystem::path root;
    CHECK(ResolveStagingRoot(stage, {"sons_of_sparta.exe"}, root, error));
    CHECK(ValidateStaging(root, {"sons_of_sparta.exe"}, error));
    CHECK(ListStagingFiles(root, error) == std::vector<std::string>({"recomplauncher.json", "sons_of_sparta.exe"}));
    CHECK(ReadFile(root / "recomplauncher.json") == contents);
  }
  int index = 0;
  for (const auto& bad : {std::string("RecompLauncher.json"), wrapper + "nested/recomplauncher.json",
                          wrapper + "settings.json", wrapper + "../recomplauncher.json",
                          wrapper + "./recomplauncher.json", wrapper + "recomplauncher.json/",
                          std::string("other/recomplauncher.json"), std::string("user/recomplauncher.json")}) {
    WriteFile(archive, MakeZip({{wrapper + "sons_of_sparta.exe", "exe"}, {bad, contents}}));
    CHECK(!ExtractZip(archive, temp.path / std::to_string(index++), {}, error));
  }
  WriteFile(archive, MakeZip({{wrapper + "sons_of_sparta.exe", "exe"}, {wrapper + "recomplauncher.json", contents},
                              {wrapper + "recomplauncher.json", contents}}));
  CHECK(!ExtractZip(archive, temp.path / "duplicate", {}, error));
  WriteFile(archive, MakeZip({{wrapper + "sons_of_sparta.exe", "exe"}, {wrapper + "recomplauncher.json", contents},
                              {"other/file.txt", "second root"}}));
  CHECK(!ExtractZip(archive, temp.path / "ambiguous-root", {}, error));
}

void TestRollback() {
  std::printf("install and rollback\n");
  TempDir temp;
  UpdateJob job;
  const std::filesystem::path install = MakeJob(job, temp.path, "");
  const std::filesystem::path staging = job.staging_dir;
  const std::filesystem::path manifest = job.manifest_file;
  WriteFile(install / "sons_of_sparta.exe", "old launcher");
  WriteFile(install / "rexruntime.dll", "old runtime");
  WriteFile(install / "recomplauncher.json", "old manifest");
  WriteFile(install / "user" / "sons_of_sparta.ini", "player settings");
  WriteFile(install / "user" / "savedata" / "1" / "CUSA57767" / "SAVE0.DAT", "save data");
  WriteFile(install / "game" / "eboot.bin", "game files");
  WriteFile(install / "logs" / "session.log", "log");
  WriteFile(install / "cache" / "CUSA57767" / "pipeline.bin", "shader cache");
  WriteFile(install / "custom-notes.txt", "keep me");

  auto stage = [&] {
    WriteFile(staging / "sons_of_sparta.exe", "new launcher");
    WriteFile(staging / "trg-updater.exe", "new helper");
    WriteFile(staging / "rexruntime.dll", "new runtime");
    WriteFile(staging / "recomplauncher.json", "new manifest");
    WriteFile(staging / "assets" / "new" / "data.png", "new nested file");
    WriteFile(manifest, "sons_of_sparta.exe\nrecomplauncher.json\ntrg-updater.exe\nrexruntime.dll\nassets/new/data.png\n");
  };
  stage();

  int replacements = 0;
  InstallOptions fail;
  fail.replace = [&replacements](const std::filesystem::path& from, const std::filesystem::path& to) {
    ++replacements;
    if (replacements == 3) {
      return false;
    }
    std::error_code ec;
    std::filesystem::rename(from, to, ec);
    return !ec;
  };
  InstallOutcome failed = InstallFiles(job, fail, false);
  CHECK(failed.status == InstallStatus::kInstallFailedRolledBack);
  CHECK(ReadFile(install / "sons_of_sparta.exe") == "old launcher");
  CHECK(!std::filesystem::exists(install / "trg-updater.exe"));
  CHECK(ReadFile(install / "rexruntime.dll") == "old runtime");
  CHECK(ReadFile(install / "recomplauncher.json") == "old manifest");
  CHECK(ReadFile(install / "user" / "sons_of_sparta.ini") == "player settings");
  CHECK(ReadFile(install / "user" / "savedata" / "1" / "CUSA57767" / "SAVE0.DAT") == "save data");
  CHECK(ReadFile(install / "game" / "eboot.bin") == "game files");
  CHECK(ReadFile(install / "logs" / "session.log") == "log");
  CHECK(ReadFile(install / "cache" / "CUSA57767" / "pipeline.bin") == "shader cache");
  CHECK(ReadFile(install / "custom-notes.txt") == "keep me");

  stage();
  replacements = 0;
  const InstallOutcome success = InstallFiles(job, {}, false);
  CHECK(success.status == InstallStatus::kSuccess);
  CHECK(ReadFile(install / "sons_of_sparta.exe") == "new launcher");
  CHECK(ReadFile(install / "trg-updater.exe") == "new helper");
  CHECK(ReadFile(install / "rexruntime.dll") == "new runtime");
  CHECK(ReadFile(install / "recomplauncher.json") == "new manifest");
  CHECK(ReadFile(install / "assets" / "new" / "data.png") == "new nested file");
  CHECK(ReadFile(install / "user" / "sons_of_sparta.ini") == "player settings");
  CHECK(ReadFile(install / "user" / "savedata" / "1" / "CUSA57767" / "SAVE0.DAT") == "save data");
  CHECK(ReadFile(install / "game" / "eboot.bin") == "game files");
  CHECK(ReadFile(install / "logs" / "session.log") == "log");
  CHECK(ReadFile(install / "cache" / "CUSA57767" / "pipeline.bin") == "shader cache");
  CHECK(ReadFile(install / "custom-notes.txt") == "keep me");
}

void TestPackagingNames() {
  std::printf("packaging names\n");
  const std::string config = ReadFile(std::string(SOS_UPDATER_SRC_DIR) + "/update_config.cpp");
  const std::string project = ReadFile(std::string(SOS_SOURCE_DIR) + "/CMakeLists.txt");
  CHECK(config.find("https://api.github.com/repos/saulob/god-of-war-sons-of-sparta-pc/releases/latest") !=
        std::string::npos);
  CHECK(config.find("PackageName(version.CoreString(), kWindowsPackageSuffix)") != std::string::npos);
  CHECK(config.find("ChecksumName(version.CoreString(), kWindowsPackageSuffix)") != std::string::npos);
  CHECK(config.find("PackageName(version.CoreString(), kLinuxPackageSuffix)") != std::string::npos);
  CHECK(config.find("ChecksumName(version.CoreString(), kLinuxPackageSuffix)") != std::string::npos);
  CHECK(config.find("-windows-x64") == std::string::npos && config.find("-x86_64.AppImage") == std::string::npos);
  CHECK(config.find("trg-updater.exe") != std::string::npos);
  CHECK(config.find("sons_of_sparta.exe") != std::string::npos);
  CHECK(project.find("project(sons_of_sparta_pc VERSION") != std::string::npos);
}

std::string Lowercase(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return text;
}

void TestReleaseContract() {
  std::printf("release asset names and version source\n");
  CHECK(sos::PackageName("1.2.3", sos::kWindowsPackageSuffix) == "SonsOfSpartaPC-v1.2.3-windows-x64.zip");
  CHECK(sos::ChecksumName("1.2.3", sos::kWindowsPackageSuffix) == "SonsOfSpartaPC-v1.2.3-windows-x64.zip.sha256");
  CHECK(sos::PackageName("1.2.3", sos::kLinuxPackageSuffix) == "SonsOfSpartaPC-v1.2.3-x86_64.AppImage");
  CHECK(sos::ChecksumName("1.2.3", sos::kLinuxPackageSuffix) == "SonsOfSpartaPC-v1.2.3-x86_64.AppImage.sha256");

  const std::filesystem::path root(SOS_SOURCE_DIR);
  const std::string paths = ReadFile(root / "launcher" / "updater" / "update_paths.cpp");
  CHECK(paths.find("SonsOfSpartaPC") == std::string::npos && paths.find("x86_64.AppImage") == std::string::npos);
  CHECK(paths.find("sos::kReleaseAssetPrefix") != std::string::npos && paths.find("sos::kLinuxPackageSuffix") != std::string::npos);

  TempDir temp;
  const std::filesystem::path mount = temp.path / "mount";
  const std::filesystem::path program = mount / "usr" / "bin" / "sons_of_sparta";
  WriteFile(program, "program");
  const std::filesystem::path published = temp.path / sos::PackageName("0.1.0", sos::kLinuxPackageSuffix);
  WriteFile(published, "appimage");
  CHECK(IsRunningAppImage(published, mount, program));
  const std::filesystem::path other = temp.path / sos::PackageName("0.1.0", "-windows-x64.zip");
  WriteFile(other, "zip");
  CHECK(!IsRunningAppImage(other, mount, program));

  const std::string cmake = ReadFile(root / "CMakeLists.txt");
  const std::string launcher_cmake = ReadFile(root / "launcher" / "CMakeLists.txt");
  const size_t project = cmake.find("project(sons_of_sparta_pc VERSION ");
  CHECK(project != std::string::npos);
  const std::string declared = project == std::string::npos ? std::string() : cmake.substr(project + 34, cmake.find(' ', project + 34) - project - 34);
  CHECK(!declared.empty() && declared == SOS_PORT_VERSION);
  CHECK(ParseVersion(SOS_PORT_VERSION).has_value() && ParseVersion(SOS_PORT_VERSION)->stable());
  CHECK(launcher_cmake.find("SOS_PORT_VERSION=\"${PROJECT_VERSION}\"") != std::string::npos);
  int definitions = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(root / "launcher")) {
    if (entry.is_regular_file() && entry.path().extension() != ".png") {
      const std::string text = ReadFile(entry.path());
      const std::string define = "#define SOS_PORT_VERSION ";
      for (size_t at = text.find(define); at != std::string::npos; at = text.find(define, at + 1)) {
        definitions += text.compare(at + define.size(), 9, "\"unknown\"") != 0;
      }
    }
  }
  CHECK(definitions == 0);

  // A release script, once there is one, has to publish the names the updater asks for; the Android APK has no updater package.
  int packagers = 0;
  for (const char* folder : {"tools", "scripts", "packaging"}) {
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root / folder)) {
      const std::string name = Lowercase(Utf8Path(entry.path().filename()));
      const std::string extension = Lowercase(Utf8Path(entry.path().extension()));
      const bool script = extension == ".ps1" || extension == ".sh" || extension == ".py" || extension == ".cmake";
      const bool test_script = name.rfind("test_", 0) == 0;
      const bool apk_script = name.find("android") != std::string::npos;
      if (!entry.is_regular_file() || !script || test_script || apk_script || (name.find("package") == std::string::npos && name.find("release") == std::string::npos)) {
        continue;
      }
      ++packagers;
      const std::string text = ReadFile(entry.path());
      CHECK(text.find(std::string(sos::kReleaseAssetPrefix)) != std::string::npos);
      CHECK(text.find(std::string(sos::kWindowsPackageSuffix)) != std::string::npos);
      CHECK(text.find(std::string(sos::kLinuxPackageSuffix)) != std::string::npos);
      CHECK(text.find(std::string(sos::kChecksumSuffix)) != std::string::npos);
    }
  }
  std::printf("  release scripts checked: %d\n", packagers);
}

void TestUrlPolicy() {
  std::printf("Update address policy\n");
  const std::vector<std::string> hosts = GitHubReleaseHosts();
  CHECK(UrlHostAllowed("https://api.github.com/repos/saulob/god-of-war-sons-of-sparta-pc/releases/latest", hosts));
  CHECK(UrlHostAllowed("https://release-assets.githubusercontent.com/github-production-release-asset/1?sig=a", hosts));
  CHECK(UrlHostAllowed("https://objects.githubusercontent.com/x", hosts));
  CHECK(UrlHostAllowed("HTTPS://GitHub.com:443/saulob", hosts));
  CHECK(!UrlHostAllowed("http://github.com/saulob", hosts));
  CHECK(!UrlHostAllowed("https://example.com/github.com", hosts));
  CHECK(!UrlHostAllowed("https://github.com.example.com/x", hosts));
  CHECK(!UrlHostAllowed("https://github.com@example.com/x", hosts));
  CHECK(!UrlHostAllowed("https://github.com:8443/x", hosts));
  CHECK(!UrlHostAllowed("https://github.com\\@example.com/x", hosts));
  CHECK(!UrlHostAllowed("https://", hosts));
  CHECK(!UrlHostAllowed("https://github.com/x", {}));

  const std::string prefix = "https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/";
  CHECK(UrlAllowed(prefix + "v1.1.0/SonsOfSpartaPC-v1.1.0-windows-x64.zip", hosts, prefix));
  CHECK(UrlAllowed(prefix + "v1.1.0/SonsOfSpartaPC-v1.1.0-x86_64.AppImage.sha256", hosts, prefix));
  CHECK(!UrlAllowed("https://github.com/someone/else/releases/download/v1/SonsOfSpartaPC-v1-windows-x64.zip", hosts,
                    prefix));
  CHECK(!UrlAllowed("https://objects.githubusercontent.com/SonsOfSpartaPC-v1.1.0-windows-x64.zip", hosts, prefix));
  CHECK(!UrlAllowed("http://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/v1.1.0/a.zip", hosts,
                    prefix));
  CHECK(UrlAllowed("https://github.com/anything", hosts, ""));
}

void TestPaths() {
  std::printf("path safety\n");
  CHECK(IsSafeRelativePath("sons_of_sparta.exe"));
  CHECK(IsSafeRelativePath("trg-updater.exe"));
  CHECK(IsSafeRelativePath("assets/launcher/header-art.png"));
  CHECK(IsSafeRelativePath("./sons_of_sparta.exe"));
  CHECK(IsSafeRelativePath("SonsOfSpartaPC-v0.7.0-windows-x64/sons_of_sparta.exe"));
  CHECK(!IsSafeRelativePath("../sons_of_sparta.exe"));
  CHECK(!IsSafeRelativePath("/absolute"));
  CHECK(!IsSafeRelativePath("C:/sons_of_sparta.exe"));
  CHECK(!IsSafeRelativePath("\\\\server\\share"));
  CHECK(!IsSafeRelativePath("a//b"));
  CHECK(!IsSafeRelativePath("a/./../b"));
  CHECK(IsProtectedRelativePath("game/eboot.bin"));
  CHECK(IsProtectedRelativePath("game/prepared/CUSA57767/eboot.bin"));
  CHECK(IsProtectedRelativePath("user/sons_of_sparta.ini"));
  CHECK(IsProtectedRelativePath("user/savedata/1/CUSA57767/SAVE0.DAT"));
  CHECK(IsProtectedRelativePath("logs/a.log"));
  CHECK(IsProtectedRelativePath("logs/sons_of_sparta_005.dmp"));
  CHECK(IsProtectedRelativePath("logs/sons_of_sparta_005_2.dmp"));
  CHECK(IsProtectedRelativePath("sons_of_sparta_005.dmp"));
  CHECK(IsProtectedRelativePath("Crash.DMP"));
  CHECK(IsProtectedRelativePath("cache/CUSA57767/a.spv"));
  CHECK(IsProtectedRelativePath("user/cache/CUSA57767/pipeline.bin"));
  CHECK(IsProtectedRelativePath("content/foo"));
  CHECK(IsProtectedRelativePath("screenshots/a.png"));
  CHECK(IsProtectedRelativePath("mods/example/mod.json"));
  CHECK(IsProtectedRelativePath("sons_of_sparta.ini"));
  CHECK(IsProtectedRelativePath("keys.json"));
  CHECK(IsProtectedRelativePath("CUSA57767/eboot.bin"));
  CHECK(IsProtectedRelativePath("sce_sys/param.sfo"));
  CHECK(IsProtectedRelativePath("DLC/a.bin"));
  CHECK(IsProtectedRelativePath("game.pkg"));
  CHECK(IsProtectedRelativePath("saves/a.txt"));
  CHECK(IsProtectedRelativePath("settings/a.txt"));
  CHECK(IsProtectedRelativePath("profiles/a.txt"));
  CHECK(IsProtectedRelativePath("achievements/a.txt"));
  CHECK(IsProtectedRelativePath("game/prepared/CUSA57767/eboot.bin"));
  CHECK(IsProtectedRelativePath("USER/Sons_Of_Sparta.INI"));
  CHECK(!IsProtectedRelativePath("sons_of_sparta.exe"));
  CHECK(!IsProtectedRelativePath("trg-updater.exe"));
  CHECK(!IsProtectedRelativePath("rexruntime.dll"));
  CHECK(!IsProtectedRelativePath("SDL3.dll"));
  CHECK(!IsProtectedRelativePath("libGLESv2.dll"));
  CHECK(!IsProtectedRelativePath("avcodec-62.dll"));
  CHECK(!IsProtectedRelativePath("assets/launcher/header-art.png"));
  CHECK(!IsProtectedRelativePath("assets/launcher/sponsor-heart.png"));
  CHECK(!IsProtectedRelativePath("licenses/THIRD-PARTY-LICENSES.txt"));
  CHECK(!IsProtectedRelativePath("licenses/angleproject/LICENSE"));
  CHECK(!IsProtectedRelativePath("README.txt"));
  CHECK(!IsProtectedRelativePath("LICENSE.txt"));
}

void TestRestartArguments() {
  std::printf("restart arguments\n");
  const std::vector<std::string> cleaned = sos::UpdateRestartArguments(
      {"--user", "C:/with space", "--sos-skip-launcher", "--launcher", "--launcher=0", "--log", "a.log"});
  const std::vector<std::string> expected = {"--user", "C:/with space", "--log", "a.log", "--launcher"};
  CHECK(cleaned == expected);
  CHECK(sos::UpdateRestartArguments({}) == std::vector<std::string>{"--launcher"});
  CHECK(!sos::IsLauncherVisibilityArgument("--launcher-width"));
  CHECK(!sos::IsLauncherVisibilityArgument("--sos-skip-launcher-x"));
  CHECK(sos::IsLauncherVisibilityArgument("--sos-skip-launcher"));
}

void TestAppImageTarget() {
  std::printf("the updater replaces only the AppImage the running program was started from\n");
  TempDir dir;
  const std::filesystem::path root = dir.path;
  const std::filesystem::path appimage = root / "SonsOfSpartaPC-v0.7.0-x86_64.AppImage";
  WriteFile(appimage, "appimage");
  const std::filesystem::path mount = root / "mount";
  const std::filesystem::path program = mount / "usr" / "bin" / "sons_of_sparta";
  WriteFile(program, "program");
  CHECK(IsRunningAppImage(appimage, mount, program));

  const std::filesystem::path extracted = root / ".extract" / "squashfs-root";
  const std::filesystem::path extracted_program = extracted / "usr" / "bin" / "sons_of_sparta";
  WriteFile(extracted_program, "program");
  CHECK(IsRunningAppImage(appimage, extracted, extracted_program));

  const std::filesystem::path build = root / "build" / "sons_of_sparta";
  WriteFile(build, "program");
  CHECK(!IsRunningAppImage(appimage, mount, build));

  for (const char* name : {"Other-v1.0.0-x86_64.AppImage", "SonsOfSpartaPC-v-x86_64.AppImage",
                           "SonsOfSpartaPC-vx-x86_64.AppImage", "SonsOfSpartaPC-v0.7.0-aarch64.AppImage"}) {
    const std::filesystem::path other = root / name;
    WriteFile(other, "other");
    CHECK(!IsRunningAppImage(other, mount, program));
  }

  const std::filesystem::path inside = mount / "SonsOfSpartaPC-v0.7.0-x86_64.AppImage";
  WriteFile(inside, "appimage");
  CHECK(!IsRunningAppImage(inside, mount, program));

  CHECK(!IsRunningAppImage({}, mount, program));
  CHECK(!IsRunningAppImage(appimage, {}, program));
  CHECK(!IsRunningAppImage(appimage, mount, {}));
  CHECK(!IsRunningAppImage(appimage, root / "not-a-mount", program));
}

// Windows refuses to delete a file that another program has open without sharing its deletion.
void TestHeldWorkspace() {
#if defined(_WIN32)
  std::printf("a workspace another program holds for a moment\n");
  TempDir temp;
  const ScopedTemporaryFolder scope(temp.path);
  const std::filesystem::path brief = MakeWorkspace();
  std::ifstream reader(brief / PathFromUtf8(kWorkspaceOwnerName), std::ios::binary);
  CHECK(reader.is_open());
  std::thread release([&reader] {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    reader.close();
  });
  CHECK(RemoveUpdateFolder(brief));
  release.join();
  CHECK(!std::filesystem::exists(brief));

  const std::filesystem::path held = MakeWorkspace();
  WriteFile(held / "staging" / "file.bin", "staged");
  std::ifstream keeper(held / PathFromUtf8(kWorkspaceOwnerName), std::ios::binary);
  CHECK(keeper.is_open());
  const auto begin = std::chrono::steady_clock::now();
  CHECK(!RemoveUpdateFolder(held));
  CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(5));
  CHECK(IsUpdateWorkspace(held) && !std::filesystem::exists(held / "staging"));
  keeper.close();
  CHECK(RemoveUpdateFolder(held) && !std::filesystem::exists(held));
#endif
}

void TestWorkspaceCreation() {
  std::printf("a workspace is created marked or not at all\n");
  TempDir temp;
  const ScopedTemporaryFolder scope(temp.path);
  const std::filesystem::path created = temp.path / (std::string(kWorkspacePrefix) + "created");
  CHECK(CreateUpdateWorkspace(created) && IsUpdateWorkspace(created));
  CHECK(!CreateUpdateWorkspace(created) && IsUpdateWorkspace(created));
  CHECK(!CreateUpdateWorkspace(temp.path / "missing" / "workspace") && !std::filesystem::exists(temp.path / "missing"));
  CHECK(RemoveUpdateFolder(created));
}

#if defined(_WIN32)
bool SetReparsePoint(const std::filesystem::path& path, const void* buffer, size_t size) {
  const HANDLE handle = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return false;
  }
  DWORD returned = 0;
  const BOOL ok = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, const_cast<void*>(buffer), static_cast<DWORD>(size),
                                  nullptr, 0, &returned, nullptr);
  CloseHandle(handle);
  return ok != 0;
}

// A tag without the name surrogate bit, as the cloud providers' own.
bool TagAsCloud(const std::filesystem::path& path) {
  REPARSE_GUID_DATA_BUFFER cloud{};
  cloud.ReparseTag = 0x00000142;
  cloud.ReparseGuid = {0x5f1c2a70, 0x93d4, 0x4c1e, {0x8a, 0x6b, 0x21, 0x0d, 0x7e, 0x55, 0x90, 0x3c}};
  return SetReparsePoint(path, &cloud, REPARSE_GUID_DATA_BUFFER_HEADER_SIZE) &&
         (GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}
#endif

// A folder link: a junction on Windows, which needs no privilege, and a symbolic link on Linux.
bool LinkFolder(const std::filesystem::path& target, const std::filesystem::path& link) {
  std::error_code ec;
  std::filesystem::create_directories(link.parent_path(), ec);
#if defined(_WIN32)
  if (!std::filesystem::create_directory(link, ec)) {
    return false;
  }
  const std::wstring name = L"\\??\\" + target.wstring();
  const USHORT bytes = static_cast<USHORT>(name.size() * sizeof(wchar_t));
  std::vector<unsigned char> junction(8 + 8 + bytes + 4, 0);
  const DWORD mount_point = IO_REPARSE_TAG_MOUNT_POINT;
  const USHORT fields[] = {static_cast<USHORT>(junction.size() - 8), 0, 0, bytes, static_cast<USHORT>(bytes + 2), 0};
  std::memcpy(junction.data(), &mount_point, sizeof(mount_point));
  std::memcpy(junction.data() + 4, fields, sizeof(fields));
  std::memcpy(junction.data() + 16, name.data(), bytes);
  return SetReparsePoint(link, junction.data(), junction.size());
#else
  std::filesystem::create_directory_symlink(target, link, ec);
  return !ec;
#endif
}

// Removes the link alone, never what it points to.
bool RemoveFolderLink(const std::filesystem::path& link) {
#if defined(_WIN32)
  return RemoveDirectoryW(link.c_str()) != 0;
#else
  return std::filesystem::remove(link);
#endif
}

// A cloud folder's reparse points are ordinary files and folders; a link is never followed.
void TestLinksAndCloudFolders() {
  std::printf("links and cloud folders\n");
  TempDir dir;
  const std::filesystem::path install = dir.path / "install";
  const std::filesystem::path outside = dir.path / "outside";
  std::filesystem::create_directories(install / "assets");
  std::filesystem::create_directories(outside);
  WriteFile(install / "plain.txt", "plain");
  CHECK(IsRegularFile(install / "plain.txt") && !HasReparseAncestor(install / "assets/a.png", install));
#if defined(_WIN32)
  const std::filesystem::path folder = install / "cloud";
  const std::filesystem::path file = install / "cloud.txt";
  std::filesystem::create_directories(folder);
  WriteFile(file, "cloud");
  CHECK(TagAsCloud(folder) && TagAsCloud(file));
  CHECK(IsRegularFile(file));
  CHECK(!HasReparseAncestor(folder / "a.png", install) && !HasReparseAncestor(folder / "a.png", folder));
  CHECK(RemoveDirectoryW(folder.c_str()) != 0 && DeleteFileW(file.c_str()) != 0);
#endif
  const std::filesystem::path link = install / "link";
  CHECK(LinkFolder(outside, link));
  CHECK(HasReparseAncestor(link / "a.png", install));
#if defined(_WIN32)
  CHECK(HasReparseAncestor(link / "a.png", link));
#endif
  CHECK(RemoveFolderLink(link));
  CHECK(std::filesystem::is_directory(outside));
}

// Whole installs over links: nothing is written through one, wherever it is, and a refused update changes nothing.
void TestInstallNeverFollowsLinks() {
  std::printf("installs over links\n");
  const std::pair<const char*, const char*> player_files[] = {
      {"CUSA57767/eboot.bin", "game"}, {"user/sons_of_sparta.ini", "settings"}, {"user/savedata/GOWSOSSAVE000/save.dat", "save"},
      {"user/drivers/turnip.zip", "driver"}, {"game/prepared/image.json", "image"}};
  const auto stage = [](UpdateJob& job, const std::string& nested) {
    WriteFile(job.staging_dir / "sons_of_sparta.exe", "new launcher");
    WriteFile(job.staging_dir / nested, "new nested");
    WriteFile(job.manifest_file, "sons_of_sparta.exe\n" + nested + "\n");
  };
  const auto unchanged = [&](const std::filesystem::path& install) {
    for (const auto& [name, content] : player_files) {
      CHECK(ReadFile(install / name) == content);
    }
  };
  struct Case {
    const char* link;
    const char* file;
  };
  for (const Case& each : {Case{"assets", "assets/a.png"}, Case{"assets/one/two", "assets/one/two/three/a.png"}}) {
    TempDir temp;
    UpdateJob job;
    const std::filesystem::path install = MakeJob(job, temp.path, "");
    const std::filesystem::path outside = temp.path / "outside";
    WriteFile(outside / "a.png", "somebody else's");
    WriteFile(install / "sons_of_sparta.exe", "old launcher");
    for (const auto& [name, content] : player_files) WriteFile(install / name, content);
    CHECK(LinkFolder(outside, install / each.link));
    stage(job, each.file);
    CHECK(InstallFiles(job, {}, false).status == InstallStatus::kInvalidJob);
    CHECK(ReadFile(install / "sons_of_sparta.exe") == "old launcher");
    CHECK(ReadFile(outside / "a.png") == "somebody else's" && !std::filesystem::exists(outside / "three"));
    unchanged(install);
    CHECK(RemoveFolderLink(install / each.link));
  }
#if !defined(_WIN32)
  // A linked file is refused before anything is backed up, whether it points outside the installation or stays inside it.
  for (const bool inside : {false, true}) {
    TempDir temp;
    UpdateJob job;
    const std::filesystem::path install = MakeJob(job, temp.path, "");
    const std::filesystem::path linked = inside ? install / "real notes.txt" : temp.path / "outside.txt";
    WriteFile(linked, "somebody else's");
    WriteFile(install / "sons_of_sparta.exe", "old launcher");
    for (const auto& [name, content] : player_files) WriteFile(install / name, content);
    std::filesystem::create_symlink(linked, install / "notes.txt");
    stage(job, "notes.txt");
    if (inside) {
      CHECK_OUTCOME(job, InstallStatus::kInvalidJob, "unexpected file at notes.txt");
    } else {
      CHECK_OUTCOME(job, InstallStatus::kInvalidJob, "points outside the installation");
    }
    CHECK(ReadFile(install / "sons_of_sparta.exe") == "old launcher" && ReadFile(linked) == "somebody else's");
    unchanged(install);
    CHECK(RemoveFolderLink(install / "notes.txt"));
  }
#endif
  // A backup that cannot be written stops the update before any installed file is touched.
  {
    TempDir temp;
    UpdateJob job;
    const std::filesystem::path install = MakeJob(job, temp.path, "");
    WriteFile(install / "sons_of_sparta.exe", "old launcher");
    WriteFile(install / "assets/a.png", "old art");
    for (const auto& [name, content] : player_files) WriteFile(install / name, content);
    WriteFile(job.backup_dir / "assets", "a file where the backup needs a folder");
    stage(job, "assets/a.png");
    CHECK_OUTCOME(job, InstallStatus::kBackupFailed, "Cannot create the update backup folder");
    CHECK(ReadFile(install / "sons_of_sparta.exe") == "old launcher" && ReadFile(install / "assets/a.png") == "old art");
    unchanged(install);
  }
  // The player's own redirected parent folder is not the update's business, and folders the release adds are created.
  {
    TempDir temp;
    UpdateJob job;
    const std::filesystem::path real = MakeJob(job, temp.path / "real", "");
    for (const auto& [name, content] : player_files) WriteFile(real / name, content);
    WriteFile(real / "sons_of_sparta.exe", "old launcher");
    const std::filesystem::path alias = temp.path / "alias";
    CHECK(LinkFolder(real.parent_path(), alias));
    job.install_dir = alias / real.filename();
    job.restart_executable = job.install_dir / "sons_of_sparta.exe";
    stage(job, "assets/new/deep/a.png");
    CHECK(InstallFiles(job, {}, false).status == InstallStatus::kSuccess);
    CHECK(ReadFile(real / "sons_of_sparta.exe") == "new launcher" && ReadFile(real / "assets/new/deep/a.png") == "new nested");
    unchanged(real);
    CHECK(RemoveFolderLink(alias));
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--recomplauncher") {
    TestZipAndStaging();
    TestRecompManifestArchive();
    TestRollback();
    g_failures += update_test::FolderFailures();
    std::printf("RecompLauncher updater: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
  }
  TestRecompManifestArchive();
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  TestVersions();
  TestReleases();
  TestSha256();
  TestZipAndStaging();
  TestJobs();
  TestManifest();
  TestSameVersionReplacement();
  TestRollback();
  TestPackagingNames();
  TestReleaseContract();
  TestUrlPolicy();
  TestPaths();
  TestRestartArguments();
  TestAppImageTarget();
  TestInterruptedInstalls();
  TestUnsafeJournals();
  TestInsufficientSpace();
  TestUpdateWorkspaces();
  TestWorkspaceCreation();
  TestHeldWorkspace();
  TestLinksAndCloudFolders();
  TestInstallNeverFollowsLinks();
  g_failures += update_test::FolderFailures();
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
