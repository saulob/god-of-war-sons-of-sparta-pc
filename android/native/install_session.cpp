// SPDX-License-Identifier: GPL-2.0-or-later
#include "install_session.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

#include "game_profile.h"
#include "game_storage.h"
#include "install_lock.h"
#include "pkg_extract.h"

namespace sos::android {
namespace {

namespace fs = std::filesystem;

std::string Mib(uint64_t bytes) {
    return std::to_string((bytes + (1u << 20) - 1) >> 20) + " MiB";
}

std::string Fixed(double value, int decimals) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.*f", decimals, value);
    return text;
}

// Logs from its own thread, so a stalled installer thread cannot stop it.
class Heartbeat {
public:
    Heartbeat(double seconds, std::function<void()> beat) : beat_(std::move(beat)) {
        if (seconds <= 0) return;
        period_ = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(seconds));
        thread_ = std::thread([this] { Run(); });
    }
    ~Heartbeat() { Stop(); }
    Heartbeat(const Heartbeat&) = delete;
    Heartbeat& operator=(const Heartbeat&) = delete;

    void Stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable()) thread_.join();
    }

private:
    void Run() {
        std::unique_lock<std::mutex> lock(mutex_);
        while (!wake_.wait_for(lock, period_, [this] { return stopping_; })) {
            lock.unlock();
            try {
                beat_();
            } catch (...) {
            }
            lock.lock();
        }
    }

    std::function<void()> beat_;
    std::chrono::steady_clock::duration period_ {};
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    std::thread thread_;
};

InstallStatus FromPackageCode(PackageResult::Code code) {
    switch (code) {
    case PackageResult::kNotPackage: return InstallStatus::kNotPackage;
    case PackageResult::kUnsupported: return InstallStatus::kUnsupportedPackage;
    case PackageResult::kIncomplete: return InstallStatus::kIncomplete;
    case PackageResult::kWriteFailed: return InstallStatus::kWriteFailed;
    case PackageResult::kCancelled: return InstallStatus::kCancelled;
    case PackageResult::kOk:
    case PackageResult::kReadFailed: break;
    }
    return InstallStatus::kReadFailed;
}

std::string BuildText(const GameBuild& build) {
    return std::string(build.label) + ", region " + build.region + ", version " + BuildMetadataText(build);
}

bool ReadSmallFile(const fs::path& path, std::string& out) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return out.size() <= (1u << 20);
}

void Line(std::string& report, const std::string& text) {
    report += text;
    report += '\n';
}


} // namespace

const char* StageName(Stage stage) {
    switch (stage) {
    case Stage::kMetadata: return "Reading game metadata";
    case Stage::kValidate: return "Validating source";
    case Stage::kExtract: return "Extracting or importing files";
    case Stage::kExecutable: return "Checking game files";
    case Stage::kRuntimeData: return "Building the boot image";
    case Stage::kVerify: return "Validating installation";
    case Stage::kActivate: return "Activating installation";
    }
    return "Installing";
}

Stage StageOfPhase(std::string_view phase) {
    if (phase.starts_with("Unpacking") || phase.starts_with("Copying")) return Stage::kExtract;
    if (phase.starts_with("Checking the game files")) return Stage::kExecutable;
    if (phase.starts_with("Preparing")) return Stage::kRuntimeData;
    if (phase.starts_with("Verifying")) return Stage::kVerify;
    if (phase.starts_with("Finishing")) return Stage::kActivate;
    return Stage::kValidate;
}

GameRoots RootsOf(const fs::path& game_dir) {
    return storage::RootsFor(storage::Resolve(game_dir));
}

SourceInfo DescribeSfo(const std::string& sfo, std::span<const GameBuild> builds) {
    SourceInfo info;
    info.title = SfoString(sfo, "TITLE");
    info.title_id = SfoString(sfo, "TITLE_ID");
    info.content_id = SfoString(sfo, "CONTENT_ID");
    info.app_ver = SfoString(sfo, "APP_VER");
    info.version = SfoString(sfo, "VERSION");
    info.category = SfoString(sfo, "CATEGORY");
    const GameCheck identity = CheckPackageIdentity(sfo, builds);
    if (identity.state == GameFileState::kValid && identity.build) {
        info.build = identity.build;
        info.update = identity.layer > 0;
    } else {
        info.identity = identity.detail.empty() ? std::string("param.sfo names no supported build") : identity.detail;
    }
    return info;
}

std::string SourceText(const SourceInfo& info) {
    std::string text;
    Line(text, "title: " + (info.title.empty() ? std::string("(none)") : info.title) + " (" + info.title_id + ")");
    Line(text, "content ID: " + info.content_id);
    Line(text, "version: APP_VER " + info.app_ver + ", VERSION " + info.version);
    const std::string kind = info.category == "gd"   ? "base game (gd)"
                             : info.category == "gp" ? "update (gp)"
                                                     : "category " + info.category;
    Line(text, "package kind: " + kind);
    if (info.build) {
        Line(text, "identified as: " + BuildText(*info.build) + (info.update ? ", installed over its base game" : ""));
    } else {
        Line(text, std::string("identified as: not a supported ") + kGameTitle + " build (" + info.identity + ")");
    }
    return text;
}

std::string SourceSummary(const SourceInfo& info) {
    std::string text = info.title.empty() ? std::string("unnamed title") : info.title;
    text += ", " + (info.title_id.empty() ? std::string("no title ID") : info.title_id);
    if (info.build) {
        text += std::string(", ") + info.build->region + ", version " + BuildMetadataText(*info.build);
        if (info.update) text += " (update)";
    } else {
        text += ", APP_VER " + info.app_ver + " (not a supported build)";
    }
    return text;
}

StoragePlan PlanStorage(uint64_t payload_bytes, uint64_t available_bytes) {
    return {payload_bytes ? payload_bytes + kStorageMargin : 0, available_bytes};
}

std::string StorageText(const StoragePlan& plan) {
    if (!plan.required) return "storage: no new game data is written (" + Mib(plan.available) + " free)";
    return "storage: " + Mib(plan.required) + " needed including a " + Mib(kStorageMargin) + " margin, " +
           Mib(plan.available) + " free";
}

std::string RuntimeStatus(const GameBuild* build) {
    if (!build) return "Android runtime: no supported build is installed";
    return std::string("Android runtime: ") + build->label + " is a supported build (experimental on Android)";
}

InstallOutcome RunInstall(const InstallRequest& request, const InstallObserver& observer, std::span<const GameBuild> builds) {
    const auto started = std::chrono::steady_clock::now();
    InstallOutcome out;
    const auto log = [&](const std::string& line) {
        if (observer.log) observer.log(line);
    };
    std::atomic<int> current_stage {0};
    std::atomic<uint64_t> progress_done {0}, progress_total {0};
    Heartbeat heartbeat(request.heartbeat_seconds, [&] {
        log("heartbeat: stage " + std::to_string(current_stage.load()) + "/7, " + Mib(progress_done.load()) + " of " +
            Mib(progress_total.load()));
    });
    const auto stage = [&](Stage s, const std::string& phase) {
        current_stage = int(s);
        if (observer.stage) observer.stage(s, phase);
        log("stage " + std::to_string(int(s)) + "/7: " + StageName(s) + (phase.empty() ? "" : " (" + phase + ")"));
    };
    const auto finish = [&](InstallStatus status, const std::string& reason) {
        out.status = status;
        const InstallMessage message = DescribeInstall(status);
        Line(out.report, "install failed: " + message.title + ". " + message.text);
        if (!reason.empty()) Line(out.report, "reason: " + reason);
        return out;
    };

    stage(Stage::kMetadata, "");
    std::error_code ec;
    const fs::path& source = request.source;
    const bool folder = request.fd < 0 && fs::is_directory(source, ec);
    uint64_t payload = 0;
    std::string sfo;
    if (folder) {
        Line(out.report, std::string("source: ") + (request.prepared ? "prepared game folder " : "game folder ") +
                             request.name);
        if (!ReadSmallFile(source / "sce_sys" / "param.sfo", sfo)) {
            return finish(InstallStatus::kNotGameFolder, "the folder has no readable sce_sys/param.sfo");
        }
    } else {
        Line(out.report, "source: package " + request.name);
        Package package;
#ifndef _WIN32
        const PackageResult opened =
            request.fd >= 0 ? package.OpenDescriptor(request.fd, request.name) : package.Open(source);
#else
        const PackageResult opened = package.Open(source);
#endif
        if (!opened.ok()) return finish(FromPackageCode(opened.code), opened.detail);
        sfo = package.sfo();
        Line(out.report, "package content ID: " + package.content_id());
        out.source = DescribeSfo(sfo, builds);
        if (out.source.build) {
            if (const PackageResult loaded = package.LoadFiles(); loaded.ok()) {
                payload = package.total_bytes();
                Line(out.report, "package files: " + std::to_string(package.file_count()) + ", " + Mib(payload) +
                                     " unpacked");
            } else {
                Line(out.report, "package files: not readable (" + loaded.detail + ")");
            }
        }
    }
    if (folder) out.source = DescribeSfo(sfo, builds);
    out.report += SourceText(out.source);
    if (observer.source) observer.source(out.source);

    const storage::Location location = storage::Resolve(request.game_dir);
    if (!location.available()) {
        return finish(InstallStatus::kWriteFailed, "game storage unavailable: " + location.reason);
    }
    const GameRoots roots = storage::RootsFor(location);
    fs::create_directories(roots.prepared, ec);
    fs::create_directories(roots.image, ec);
    const FileLock lock(location.record.root / kInstallLockFile);
    if (!lock.held()) return finish(InstallStatus::kWriteFailed, "another installation change is running");
    const fs::space_info space = fs::space(location.record.root, ec);
    const StoragePlan plan = PlanStorage(payload, ec ? 0 : space.available);
    Line(out.report, StorageText(plan));
    log(out.report);
    if (!ec && !plan.enough()) return finish(InstallStatus::kNoSpace, StorageText(plan));

    InstallHooks hooks;
    hooks.phase = [&](const char* phase) { stage(StageOfPhase(phase), phase); };
    hooks.replace_active = request.reinstall;
    log("install environment: " + request.environment + "; " + (request.reinstall ? "reinstall" : "install") +
        "; heartbeat " + (request.heartbeat_seconds > 0 ? "every " + Fixed(request.heartbeat_seconds, 0) + " s" : "off"));
    int logged_tenth = -1;
    hooks.progress = [&](uint64_t done, uint64_t total) {
        progress_done = done;
        progress_total = total;
        if (total) {
            const int tenth = int(done * 10 / total);
            if (tenth > logged_tenth) {
                logged_tenth = tenth;
                log("progress: " + std::to_string(tenth * 10) + "% (" + Mib(done) + " of " + Mib(total) + ")");
            }
        }
        return !observer.progress || observer.progress(done, total);
    };
#ifndef _WIN32
    const InstallResult result = request.fd >= 0
                                     ? InstallPackageDescriptor(request.fd, request.name, roots, hooks, builds)
                                     : InstallGame(source, roots, hooks, builds);
#else
    const InstallResult result = InstallGame(source, roots, hooks, builds);
#endif
    heartbeat.Stop();
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();

    out.status = result.status;
    if (!result.recognition.empty()) Line(out.report, result.recognition);
    if (result.ok()) {
        const char* note = result.status == InstallStatus::kUpToDate ? " (already installed)" : "";
        Line(out.report, std::string("installed: ") + (result.build ? BuildText(*result.build) : result.detail) + note);
        if (result.status == InstallStatus::kInstalled) {
            Line(out.report, "files: " + std::to_string(result.files) + " (" + std::to_string(result.linked) +
                                 " linked), " + Mib(result.bytes));
        }
        Line(out.report, RuntimeStatus(result.build ? result.build : out.source.build));
    } else if (result.status == InstallStatus::kCancelled) {
        Line(out.report, "install cancelled; the previous installation is unchanged and the staging folders were removed");
    } else {
        const InstallMessage message = DescribeInstall(result);
        Line(out.report, "install failed: " + message.title + ". " + message.text);
        if (!result.detail.empty()) Line(out.report, "reason: " + result.detail);
        if (!result.stage.empty()) {
            Line(out.report, "failed during: " + result.stage + " (" + Mib(result.stage_done) + " of " +
                                 Mib(result.stage_total) + ")");
        }
        for (const std::string& line : result.diagnostics) Line(out.report, line);
        for (const std::string& line : result.leftovers) Line(out.report, "left behind: " + line);
        Line(out.report, "the previous installation is unchanged");
    }
    Line(out.report, "duration: " + Fixed(seconds, 1) + " s");
    return out;
}

namespace {

uint64_t FolderBytes(const fs::path& dir) {
    uint64_t bytes = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec)) bytes += it->file_size(ec);
    }
    return bytes;
}

std::string PackageFailure(const PackageResult& result) {
    return result.detail.empty() ? std::string(DescribeInstall(FromPackageCode(result.code)).title) : result.detail;
}

} // namespace

SourceAnalysis AnalyzeSfo(const std::string& sfo, const GameRoots& roots, std::span<const GameBuild> builds) {
    SourceAnalysis analysis;
    analysis.info = DescribeSfo(sfo, builds);
    if (!analysis.info.build) {
        analysis.error = analysis.info.identity;
        return analysis;
    }
    analysis.ok = true;
    for (const GameBuild* build : PreparedBuilds(roots, builds)) {
        if (std::string_view(build->title_id) != analysis.info.build->title_id) continue;
        analysis.title_installed = true;
        if (!IsUpdateBuild(*build)) {
            analysis.base_installed = true;
            analysis.base_bytes = FolderBytes(BuildPaths(roots, *build).app0);
        }
        if (build == analysis.info.build) analysis.installed = true;
    }
    return analysis;
}

SourceAnalysis AnalyzePackage(int fd, const fs::path& path, const GameRoots& roots, std::span<const GameBuild> builds) {
    Package package;
#ifndef _WIN32
    const PackageResult opened = fd >= 0 ? package.OpenDescriptor(fd, "selected package") : package.Open(path);
#else
    (void)fd;
    const PackageResult opened = package.Open(path);
#endif
    SourceAnalysis analysis;
    if (!opened.ok()) {
        analysis.error = PackageFailure(opened);
        return analysis;
    }
    analysis = AnalyzeSfo(package.sfo(), roots, builds);
    if (!analysis.ok) return analysis;
    if (const PackageResult loaded = package.LoadFiles(); !loaded.ok()) {
        analysis.ok = false;
        analysis.error = PackageFailure(loaded);
        return analysis;
    }
    analysis.payload = package.total_bytes();
    analysis.files = package.file_count();
    for (const PackageFile& file : package.Files()) analysis.largest_file = std::max(analysis.largest_file, file.size);
    return analysis;
}

std::string InstalledGameInfo(const fs::path& game_dir, std::span<const GameBuild> builds) {
    const GameRoots roots = RootsOf(game_dir);
    const std::vector<const GameBuild*> installed = PreparedBuilds(roots, builds);
    std::string text;
    if (installed.empty()) {
        Line(text, "No game is installed. Use Import PKG or Import Game Folder.");
        return text;
    }
    const GameBuild* active_build = LastPreparedBuild(roots, builds);
    Line(text, "installed builds:");
    for (const GameBuild* build : installed) {
        Line(text, std::string(build == active_build ? "* " : "  ") + BuildText(*build) +
                       (IsUpdateBuild(*build) ? ", update laid over the base game" : ", base game"));
    }
    const GamePaths active = ActiveBuildPaths(roots, builds);
    const GameCheck check = CheckGameFiles(active, builds);
    Line(text, std::string("active build: ") + (check.build ? BuildText(*check.build) : std::string("none")) +
                   ", files " + StateName(check.state));
    if (check.build) Line(text, std::string("title ID ") + check.build->title_id + ", content ID " + check.build->content_id);
    if (!check.detail.empty()) Line(text, "detail: " + check.detail);
    if (!check.eboot_sha256.empty()) Line(text, "executable: eboot.bin SHA-256 " + check.eboot_sha256);
    std::error_code ec;
    const uint64_t boot = fs::file_size(active.image_dir / "boot.bin", ec);
    Line(text, ec ? std::string("boot image: missing") : "boot image: boot.bin " + Mib(boot));
    Line(text, RuntimeStatus(check.state == GameFileState::kValid ? check.build : nullptr));
    return text;
}

} // namespace sos::android
