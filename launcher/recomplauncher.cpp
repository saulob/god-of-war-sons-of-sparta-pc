#include "recomplauncher.h"

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdlib>
#include <memory>
#include <string_view>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "paths.h"
#include "sos_launcher.h"
#include "utf8.h"

namespace fs = std::filesystem;

namespace sos {
namespace {

fs::path Environment(const char* name) {
#ifdef _WIN32
    const fs::path key(name);
    const DWORD size = GetEnvironmentVariableW(key.c_str(), nullptr, 0);
    if (!size) return {};
    std::wstring value(size, L'\0');
    const DWORD length = GetEnvironmentVariableW(key.c_str(), value.data(), size);
    if (!length || length >= size) return {};
    value.resize(length);
    return fs::path(value);
#else
    const char* value = std::getenv(name);
    return value ? fs::path(value) : fs::path();
#endif
}

bool SameComponent(const fs::path& left, const fs::path& right) {
#ifdef _WIN32
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
#else
    return left == right;
#endif
}

bool Within(const fs::path& inner, const fs::path& outer) {
    auto part = inner.begin();
    for (const fs::path& parent : outer) {
        if (part == inner.end() || !SameComponent(*part++, parent)) return false;
    }
    return true;
}

bool IsLink(const fs::path& path, fs::file_status status) {
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(installfs::Extended(path).c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
#else
    (void)path;
#endif
    return fs::is_symlink(status);
}

bool PlainTree(const fs::path& root, bool allow_hardlinks) {
    std::error_code ec;
    const auto status = fs::symlink_status(root, ec);
    if (status.type() == fs::file_type::not_found) return ec == std::errc::no_such_file_or_directory || !ec;
    if (ec || !fs::is_directory(status) || IsLink(root, status)) return false;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        const auto entry = it->symlink_status(ec);
        if (ec || IsLink(it->path(), entry) || (!fs::is_directory(entry) && !fs::is_regular_file(entry))) return false;
        if (!allow_hardlinks && fs::is_regular_file(entry) && (fs::hard_link_count(it->path(), ec) != 1 || ec))
            return false;
    }
    return !ec;
}

std::atomic<bool> cancelled{};
static_assert(std::atomic<bool>::is_always_lock_free);

class PrepareLock {
public:
    explicit PrepareLock(const fs::path& root) {
        const auto path = root / ".sos-prepare.lock";
#ifdef _WIN32
        file_ = CreateFileW(installfs::Extended(path).c_str(), GENERIC_READ, 0, nullptr, OPEN_ALWAYS,
                            FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        BY_HANDLE_FILE_INFORMATION info{};
        ready_ = file_ != INVALID_HANDLE_VALUE && GetFileInformationByHandle(file_, &info) &&
                 !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
                 info.nNumberOfLinks == 1;
#else
        file_ = open(path.c_str(), O_RDONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
        struct stat info{};
        ready_ = file_ >= 0 && fstat(file_, &info) == 0 && S_ISREG(info.st_mode) &&
                 info.st_nlink == 1 && flock(file_, LOCK_EX | LOCK_NB) == 0;
#endif
    }

    ~PrepareLock() {
#ifdef _WIN32
        if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
#else
        if (file_ >= 0) close(file_);
#endif
    }

    PrepareLock(const PrepareLock&) = delete;
    PrepareLock& operator=(const PrepareLock&) = delete;
    bool ready() const { return ready_; }

private:
#ifdef _WIN32
    HANDLE file_ = INVALID_HANDLE_VALUE;
#else
    int file_ = -1;
#endif
    bool ready_ = false;
};

#ifdef _WIN32
BOOL WINAPI Cancel(DWORD event) {
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT) return FALSE;
    cancelled = true;
    return TRUE;
}
#else
void Cancel(int) { cancelled = true; }
#endif

void Progress(std::FILE* out, int percent, const char* phase) {
    std::fprintf(out, "progress %d.%02d %s\n", percent / 100, percent % 100, phase);
    std::fflush(out);
}

int ExitFor(InstallStatus status) {
    switch (status) {
    case InstallStatus::kCancelled: return kPrepareCancelled;
    case InstallStatus::kReadFailed:
    case InstallStatus::kForeignFolder:
    case InstallStatus::kNoSpace:
    case InstallStatus::kWriteFailed:
    case InstallStatus::kPrepareFailed:
    case InstallStatus::kPathTooLong: return kPrepareFailed;
    default: return kPrepareRejected;
    }
}

} // namespace

bool RecompLauncherManaged() {
#ifdef __ANDROID__
    return false; // the APK runs the game itself, never under RecompLauncher
#else
    return Environment("RECOMPLAUNCHER") == "1";
#endif
}

RecompData ValidateRecompData(const fs::path& data, const fs::path& executable_dir) {
    const auto invalid = [](const char* reason) {
        return RecompData{{}, std::string("Invalid RECOMPLAUNCHER_DATA: ") + reason};
    };
    if (!data.is_absolute() || data == data.root_path()) return invalid("expected an absolute data directory");
    fs::path current;
    std::error_code ec;
    for (const auto& part : data) {
        if (part == "." || part == ".." || SameComponent(part, ".git") || SameComponent(part, ".claude"))
            return invalid("unsafe path component");
        if (part.empty() || part == data.root_name()) continue;
        current = current.empty() ? data.root_path() : current / part;
        const auto status = fs::symlink_status(current, ec);
        if (ec || !fs::is_directory(status) || IsLink(current, status))
            return invalid("expected an existing directory without links");
    }
    const fs::path root = fs::canonical(current, ec);
    if (ec || root.empty() || !Within(root, current) || !Within(current, root))
        return invalid("data directory must resolve to itself");
    const fs::path exe = fs::canonical(executable_dir, ec);
    if (ec || exe.empty() || Within(exe, root)) return invalid("contains the executable");
    if (Within(root, exe / "assets") || Within(root, exe / "licenses"))
        return invalid("inside the bundled assets");
    const fs::path appdir = Environment("APPDIR");
    if (!appdir.empty()) {
        const fs::path bundle = fs::canonical(appdir, ec);
        if (ec || Within(bundle, root) || Within(root, bundle / "usr") ||
            (!Environment("APPIMAGE").empty() && Within(root, bundle))) return invalid("overlaps the AppImage");
    }
    for (fs::path parent = exe; parent != parent.root_path(); parent = parent.parent_path()) {
        if (fs::exists(parent / ".git", ec) && Within(root, parent)) return invalid("inside the source checkout");
    }
    for (const auto* folder : {"game", "user", "logs"}) {
        const auto child = root / folder;
        if (Within(exe, child) || !PlainTree(child, std::string_view(folder) == "game"))
            return invalid("unsafe game, user or logs tree");
    }
    if (Utf8(root).size() > 400) return invalid("path is too long for the game");
    return {root, {}};
}

RecompData RecompDataFromEnvironment(const fs::path& executable_dir) {
    return ValidateRecompData(Environment("RECOMPLAUNCHER_DATA"), executable_dir);
}

std::string ParsePrepareArguments(std::span<const std::string> args, PrepareRequest& request) {
    request = {};
    for (std::string_view arg : args) {
        fs::path* target;
        if (arg.starts_with("--game=")) target = &request.game;
        else if (arg.starts_with("--update=")) target = &request.update;
        else return "unknown argument: " + std::string(arg);
        if (!target->empty()) return "duplicate argument: " + std::string(arg.substr(0, arg.find('=')));
        const auto value = arg.substr(arg.find('=') + 1);
        if (value.find('\0') != std::string_view::npos) return "invalid package path";
        *target = PathFromUtf8(std::string(value));
        if (!target->is_absolute()) return "package paths must be absolute";
        auto extension = Utf8(target->extension());
        for (auto& c : extension) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (extension != ".pkg") return "only .pkg inputs are supported";
    }
    return request.game.empty() ? "--game=PATH is required" : "";
}

int RunPrepare(const PrepareRequest& request, const GameRoots& roots, const std::function<bool()>& stop,
               std::FILE* out, InstallHooks hooks, std::span<const GameBuild> builds) {
    const bool with_update = !request.update.empty();
    bool installed = false;
    const auto step = [&](const fs::path& source, PackageKind kind, int first, int last) {
        if (stop()) return int(kPrepareCancelled);
        const char* phase = "Checking package";
        int percent = first;
        hooks.expected = kind;
        hooks.phase = [&](const char* name) {
            phase = name;
            Progress(out, percent, phase);
        };
        hooks.progress = [&](uint64_t done, uint64_t total) {
            if (total) {
                const int next = first + int((last - first) * (double(std::min(done, total)) / double(total)));
                if (next > percent) {
                    percent = next;
                    Progress(out, percent, phase);
                }
            }
            return !stop();
        };
        const InstallResult result = InstallFromPackage(source, roots, hooks, builds);
        installed |= result.status == InstallStatus::kInstalled;
        if (result.ok()) return int(kPrepareOk);
        std::fprintf(out, "%s: %s (%s)\n", kind == PackageKind::kBase ? "Game" : "Update",
                     InstallStatusKey(result.status), result.detail.c_str());
        for (const auto& line : result.diagnostics) std::fprintf(out, "%s\n", line.c_str());
        std::fflush(out);
        return ExitFor(result.status);
    };
    int result = step(request.game, PackageKind::kBase, 0, with_update ? 49 : 99);
    if (result == kPrepareOk && with_update) result = step(request.update, PackageKind::kUpdate, 50, 99);
    if (result == kPrepareOk) Progress(out, 100, installed ? "Installed" : "Already installed");
    return result;
}

} // namespace sos

extern "C" int sos_recomplauncher_prepare(int argc, char** argv) {
    using namespace sos;
    try {
        std::vector<std::string> args;
#ifdef _WIN32
        wchar_t** wide = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (!wide) return kPrepareUsage;
        const std::unique_ptr<wchar_t*, decltype(&LocalFree)> owner(wide, LocalFree);
        (void)argv;
        for (int i = 2; i < argc; ++i) args.push_back(Utf8(fs::path(wide[i])));
#else
        args.assign(argv + 2, argv + argc);
#endif
        PrepareRequest request;
        if (const auto error = ParsePrepareArguments(args, request); !error.empty()) {
            std::fprintf(stderr, "Usage: --sos-prepare --game=PATH [--update=PATH]: %s\n", error.c_str());
            return kPrepareUsage;
        }
        fs::path exe;
        if (!RecompLauncherManaged() || !ExecutableDirectory(exe)) {
            std::fprintf(stderr, "Preparation requires RECOMPLAUNCHER=1 and RECOMPLAUNCHER_DATA\n");
            return kPrepareNoData;
        }
        const RecompData data = RecompDataFromEnvironment(exe);
        if (!data.error.empty()) {
            std::fprintf(stderr, "%s\n", data.error.c_str());
            return kPrepareNoData;
        }
        const PrepareLock lock(data.root);
        if (!lock.ready()) {
            std::fprintf(stderr, "Cannot lock the data directory for preparation. Check access and other setup processes.\n");
            return kPrepareFailed;
        }
#ifdef _WIN32
        SetConsoleCtrlHandler(Cancel, TRUE);
#else
        std::signal(SIGINT, Cancel);
        std::signal(SIGTERM, Cancel);
#endif
        return RunPrepare(request, RecompGameRoots(data.root), [] { return cancelled.load(); }, stdout);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Preparation failed: %s\n", error.what());
        return kPrepareFailed;
    }
}

extern "C" int sos_recomplauncher_managed(void) {
    return sos::RecompLauncherManaged();
}
