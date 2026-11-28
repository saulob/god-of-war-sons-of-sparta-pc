#include "build_diagnostics.h"

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <string_view>
#include <system_error>

#include "crypto.h"
#include "game_files.h"
#include "utf8.h"

namespace sos {
namespace {

namespace fs = std::filesystem;

using Bytes = std::vector<uint8_t>;

constexpr uint64_t kMaxExecutable = 128ull << 20;
constexpr uint64_t kMaxModule = 256ull << 20;
constexpr size_t kMaxSourceFiles = 5000;
constexpr size_t kMaxListedFiles = 60;

// The other releases of the game, so that a package of one is told apart from an unrelated game.
class FolderSource final : public GameSource {
public:
    explicit FolderSource(fs::path root) : root_(std::move(root)) {}

    std::string Kind() const override { return "game folder"; }

    bool HasPath(const std::string& path) const override {
        std::error_code ec;
        return fs::status(LocalPath(path), ec).type() != fs::file_type::not_found;
    }

    std::vector<SourceEntry> Files() const override {
        std::vector<SourceEntry> files;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(root_, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end && files.size() < kMaxSourceFiles; it.increment(ec)) {
            std::error_code item_ec;
            if (!it->is_regular_file(item_ec) || item_ec) {
                continue;
            }
            std::string relative = Utf8(it->path().lexically_relative(root_));
            std::replace(relative.begin(), relative.end(), '\\', '/');
            files.push_back({std::move(relative), it->file_size(item_ec)});
        }
        return files;
    }

    bool Read(const std::string& path, uint64_t max_bytes, Bytes& out) const override {
        out.clear();
        std::error_code ec;
        const fs::path file = LocalPath(path);
        const uint64_t size = fs::file_size(file, ec);
        if (ec || size > max_bytes) {
            return false;
        }
        std::ifstream in(file, std::ios::binary);
        out.resize(static_cast<size_t>(size));
        if (!in || !in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size))) {
            out.clear();
            return false;
        }
        return true;
    }

    bool ReadRange(const std::string& path, uint64_t offset, size_t length, Bytes& out) const override {
        out.clear();
        std::ifstream in(LocalPath(path), std::ios::binary);
        out.resize(length);
        if (!in || !in.seekg(static_cast<std::streamoff>(offset)) ||
            !in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(length))) {
            out.clear();
            return false;
        }
        return true;
    }

    fs::path LocalPath(const std::string& path) const { return root_ / PathFromUtf8(path); }

private:
    fs::path root_;
};

class PackageSource final : public GameSource {
public:
    explicit PackageSource(Package& package) : package_(package), files_(package.Files()) {}

    std::string Kind() const override { return "package"; }

    bool HasPath(const std::string& path) const override {
        return std::any_of(files_.begin(), files_.end(), [&](const PackageFile& file) { return file.path == path; });
    }

    std::vector<SourceEntry> Files() const override {
        std::vector<SourceEntry> files;
        for (const PackageFile& file : files_) {
            if (files.size() >= kMaxSourceFiles) {
                break;
            }
            files.push_back({file.path, file.size});
        }
        return files;
    }

    bool Read(const std::string& path, uint64_t max_bytes, Bytes& out) const override {
        return package_.ReadFile(path, max_bytes, out).ok();
    }

    bool ReadRange(const std::string& path, uint64_t offset, size_t length, Bytes& out) const override {
        return package_.ReadFileRange(path, offset, length, out).ok();
    }


private:
    Package& package_;
    std::vector<PackageFile> files_;
};

class Lines {
public:
    __attribute__((format(printf, 2, 3))) void Add(const char* format, ...) {
        va_list args;
        va_start(args, format);
        va_list copy;
        va_copy(copy, args);
        const int length = std::vsnprintf(nullptr, 0, format, copy);
        va_end(copy);
        std::string text(length > 0 ? static_cast<size_t>(length) : 0, '\0');
        if (length > 0) {
            std::vsnprintf(text.data(), text.size() + 1, format, args);
        }
        va_end(args);
        lines_.push_back(std::move(text));
    }
    void Add(const std::string& text) { lines_.push_back(text); }
    std::vector<std::string>& Take() { return lines_; }

private:
    std::vector<std::string> lines_;
};

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string Sha256Of(const Bytes& data) {
    uint8_t digest[32];
    if (!crypto::Sha256(data.data(), data.size(), digest)) {
        return {};
    }
    static const char digits[] = "0123456789abcdef";
    std::string hex;
    for (const uint8_t byte : digest) {
        hex += digits[byte >> 4];
        hex += digits[byte & 15];
    }
    return hex;
}

std::string Shown(const std::string& value) {
    return value.empty() ? "(missing)" : value;
}

bool KnownTitleId(const std::string& title_id) {
    const auto supported = SupportedBuilds();
    return std::any_of(supported.begin(), supported.end(), [&](const GameBuild& build) { return title_id == build.title_id; });
}

bool NamesGame(const std::string& sfo) {
    const std::string title = Lower(SfoString(sfo, "TITLE")), content = Lower(SfoString(sfo, "CONTENT_ID"));
    return title.find("god of war") != std::string::npos || content.find("sonsofsparta") != std::string::npos;
}

void DescribeIdentity(Lines& out, const std::string& sfo, const GameSource& source) {
    out.Add("Game identification:");
    out.Add("  source: %s", source.Kind().c_str());
    for (const char* key : {"TITLE", "TITLE_ID", "CONTENT_ID", "APP_VER", "VERSION", "CATEGORY"}) {
        out.Add("  %s: %s", key, Shown(SfoString(sfo, key)).c_str());
    }
    const std::string category = SfoString(sfo, "CATEGORY");
    out.Add("  this is %s", category == "gp" ? "an update package or folder (CATEGORY gp)"
                           : category == "gd" ? "a base game package or folder (CATEGORY gd)"
                                              : "of unknown kind (CATEGORY is not gd or gp)");
    for (const GameBuild& build : SupportedBuilds()) {
        if (SfoString(sfo, "TITLE_ID") == build.title_id) {
            const PackageLayer& layer = FinishedLayer(build);
            out.Add("  supported build of this TITLE_ID: %s (%s, APP_VER %s, VERSION %s, eboot SHA-256 %s)", build.label,
                    IsUpdateBuild(build) ? "base game with update" : "base game", layer.app_ver, layer.sfo_version,
                    build.eboot_sha256);
        }
    }
    const GameCheck identity = CheckPackageIdentity(sfo);
    if (identity.metadata_variant) {
        out.Add("  identity check: known consolidated metadata for %s (content fingerprints required)", identity.build->label);
    } else {
        out.Add("  identity check: %s", identity.detail.empty() ? "matches a supported build" : identity.detail.c_str());
    }
}

// Several titles can share an executable (EUR runs the American code), so the one param.sfo names comes first.
const GameBuild* BuildOfExecutable(const std::string& sha, const std::string& title) {
    const GameBuild* found = nullptr;
    for (const GameBuild& build : SupportedBuilds()) {
        if (IsBuildExecutable(build, sha) && (!found || title == build.title_id)) {
            found = &build;
            if (title == build.title_id) {
                break;
            }
        }
    }
    return found;
}

std::string ReadProblem(const GameSource& source, const std::vector<SourceEntry>& files, const std::string& path,
                        uint64_t limit) {
    if (source.HasPath(path)) {
        for (const auto& file : files) {
            if (file.path == path && file.size > limit) {
                return "too large to fingerprint";
            }
        }
        return "unreadable";
    }
    const std::string suffix = "/" + path;
    for (const auto& file : files) {
        if (file.path.ends_with(suffix)) {
            return "missing at the expected path (found at " + file.path + ")";
        }
    }
    return "missing";
}

void DescribeExecutables(Lines& out, const GameSource& source, const std::string& sfo,
                         const std::vector<SourceEntry>& files) {
    Bytes bytes;
    const GameCheck identity = CheckSfoIdentity(sfo);
    if (source.Read("eboot.bin", kMaxExecutable, bytes)) {
        const std::string sha = Sha256Of(bytes);
        out.Add("eboot.bin: %zu bytes, SHA-256 %s", bytes.size(), Shown(sha).c_str());
        const GameBuild* executable = BuildOfExecutable(sha, SfoString(sfo, "TITLE_ID"));
        const GameBuild* named = identity.build;
        if (!executable) {
            out.Add("  eboot.bin matches no supported executable (%s)", SupportedBuildsText().c_str());
        } else if (named != executable) {
            out.Add("  eboot.bin is the executable of %s, but param.sfo %s: the executable or the update is stale or "
                    "mismatched",
                    executable->label, named ? (std::string("names ") + named->label).c_str() : "names no supported build");
        } else {
            out.Add("  eboot.bin is the executable of %s", executable->label);
        }
    } else {
        out.Add("eboot.bin: %s", ReadProblem(source, files, "eboot.bin", kMaxExecutable).c_str());
    }
    const auto describe = [&](const char* path, const char* expected) {
        if (source.Read(path, kMaxModule, bytes)) {
            const std::string sha = Sha256Of(bytes);
            out.Add("%s: %zu bytes, SHA-256 %s", path, bytes.size(), Shown(sha).c_str());
            if (expected && !sha.empty() && sha != expected) {
                out.Add("  incompatible fingerprint (expected SHA-256 %s)", expected);
            }
        } else {
            out.Add("%s: %s", path, ReadProblem(source, files, path, kMaxModule).c_str());
        }
    };
    if (identity.metadata_variant) {
        for (const auto& file : identity.build->consolidated->fingerprints) {
            describe(file.path, file.sha256);
        }
    } else {
        for (const char* path : kBundledModules) {
            describe(path, nullptr);
        }
        describe(kIl2cppMetadata, nullptr);
    }
}

void DescribeFiles(Lines& out, const std::vector<SourceEntry>& files) {
    out.Add("Files: %zu", files.size());
    for (size_t i = 0; i < files.size() && i < kMaxListedFiles; ++i) {
        out.Add("  %s (%llu bytes)", files[i].path.c_str(), static_cast<unsigned long long>(files[i].size));
    }
}

} // namespace

std::unique_ptr<GameSource> OpenFolderSource(const fs::path& folder) {
    return std::make_unique<FolderSource>(folder);
}

std::unique_ptr<GameSource> OpenPackageSource(Package& package) {
    return std::make_unique<PackageSource>(package);
}

bool ExecutableDiffers(const GameSource& source, const GameBuild& build) {
    Bytes eboot;
    return source.Read("eboot.bin", kMaxExecutable, eboot) && !IsBuildExecutable(build, Sha256Of(eboot));
}

UnsupportedReport DiagnoseUnsupportedBuild(const GameSource& source, const std::string& sfo) {
    UnsupportedReport report;
    if (!KnownTitleId(SfoString(sfo, "TITLE_ID")) && !NamesGame(sfo)) {
        return report;
    }
    Lines out;
    out.Add(kDiagnosticsBegin);
    out.Add("The game was recognized as God of War: Sons of Sparta, but this exact build is not supported; nothing was installed.");
    DescribeIdentity(out, sfo, source);
    const auto files = source.Files();
    DescribeExecutables(out, source, sfo, files);
    DescribeFiles(out, files);
    out.Add(kDiagnosticsEnd);
    report.recognized = true;
    report.lines = std::move(out.Take());
    return report;
}

} // namespace sos
