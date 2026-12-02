// Updater tests: semantic versions, release parsing, SHA-256, ZIP path safety, staging validation and rollback.
// Run: sos-update-tests

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "update_restart_arguments.h"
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

class TempDir {
  const std::filesystem::path base_ = std::filesystem::canonical(std::filesystem::temp_directory_path());

 public:
  TempDir() : path(base_ / ("sos-update-tests-" +
                           std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    const auto repo = std::filesystem::canonical(SOS_SOURCE_DIR);
    if (!base_.is_absolute() || base_ == base_.root_path()) throw std::runtime_error("invalid updater test root");
    for (auto dir = base_; dir != dir.root_path(); dir = dir.parent_path()) {
      if (dir == repo || dir.filename() == ".git" || dir.filename() == ".claude") {
        throw std::runtime_error("invalid updater test root");
      }
    }
    if (!std::filesystem::create_directory(path)) throw std::runtime_error("could not create updater test directory");
  }
  ~TempDir() {
    std::error_code ec;
    const auto resolved = std::filesystem::canonical(path, ec);
    if (ec || resolved != path || resolved.parent_path() != base_) {
      std::printf("  FAIL unsafe updater test directory: %s\n", path.string().c_str());
      ++g_failures;
      return;
    }
    for (const auto& entry : std::filesystem::recursive_directory_iterator(resolved)) {
      if (entry.is_symlink() || entry.path().filename() == ".git" || entry.path().filename() == ".claude") {
        std::printf("  FAIL unexpected updater test entry: %s\n", entry.path().string().c_str());
        ++g_failures;
        return;
      }
    }
    std::filesystem::remove_all(resolved, ec);
    if (ec) {
      std::printf("  FAIL could not remove updater test directory: %s\n", resolved.string().c_str());
      ++g_failures;
    }
  }
  const std::filesystem::path path;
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

  // A release script, once there is one, has to publish the names the updater asks for.
  int packagers = 0;
  for (const char* folder : {"tools", "scripts", "packaging"}) {
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root / folder)) {
      const std::string name = Lowercase(Utf8Path(entry.path().filename()));
      const std::string extension = Lowercase(Utf8Path(entry.path().extension()));
      const bool script = extension == ".ps1" || extension == ".sh" || extension == ".py" || extension == ".cmake";
      const bool test_script = name.rfind("test_", 0) == 0;
      if (!entry.is_regular_file() || !script || test_script || (name.find("package") == std::string::npos && name.find("release") == std::string::npos)) {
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

}  // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--recomplauncher") {
    TestZipAndStaging();
    TestRecompManifestArchive();
    TestRollback();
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
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
