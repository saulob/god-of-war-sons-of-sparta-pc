#include "save_integrity.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <exception>
#include <fstream>
#include <thread>
#include <tuple>

#include "net/json.h"
#include "online/sha256.h"
#include "save_lineage.h"
#include "utf8.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace sos {
namespace {

constexpr uint32_t kMagic = 0x49534F53; // "SOSI"
constexpr uint32_t kVersion = 1;
constexpr uint32_t kScopedVersion = 2;
constexpr size_t kTitleChars = 15;
constexpr size_t kDirChars = 31;
constexpr int kMarkAttempts = 3;
constexpr auto kLockWait = std::chrono::milliseconds(1500);

void Put32(std::vector<uint8_t>& out, uint32_t value) {
    for (int i = 0; i < 4; ++i) out.push_back(uint8_t(value >> (8 * i)));
}

void PutText(std::vector<uint8_t>& out, std::string_view text) {
    out.push_back(uint8_t(text.size()));
    out.insert(out.end(), text.begin(), text.end());
}

class Cursor {
public:
    explicit Cursor(std::span<const uint8_t> bytes) : bytes_(bytes) {}
    bool U32(uint32_t& v) {
        if (at_ + 4 > bytes_.size()) return false;
        v = 0;
        for (int i = 0; i < 4; ++i) v |= uint32_t(bytes_[at_++]) << (8 * i);
        return true;
    }
    bool Text(std::string& v) {
        if (at_ + 1 > bytes_.size()) return false;
        const size_t n = bytes_[at_++];
        if (at_ + n > bytes_.size()) return false;
        v.assign(reinterpret_cast<const char*>(bytes_.data() + at_), n);
        at_ += n;
        return true;
    }
    bool done() const { return at_ == bytes_.size(); }

private:
    std::span<const uint8_t> bytes_;
    size_t at_ = 0;
};

bool ValidName(std::string_view text, size_t max) {
    return !text.empty() && text.size() <= max && text.front() != '.' &&
           std::ranges::all_of(text, [](char c) { return c > 0x20 && c < 0x7F && c != '/' && c != '\\' && c != '|'; });
}

std::optional<std::vector<uint8_t>> ReadAll(const std::filesystem::path& path, bool& readable) {
    std::error_code ec;
    readable = true;
    if (!std::filesystem::exists(path, ec)) {
        readable = !ec;
        return std::nullopt;
    }
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    const std::streamoff size = in ? static_cast<std::streamoff>(in.tellg()) : -1;
    if (size < 0) {
        readable = false;
        return std::nullopt;
    }
    // One allocation of the file's size: growing byte by byte doubled the peak of every container fingerprint.
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(bytes.data()), size);
    bytes.resize(static_cast<size_t>(in.gcount()));
    if (in.bad()) readable = false;
    return bytes;
}

// The launcher and every game process can write the file: each writer has its own temporary name.
std::filesystem::path TemporaryFor(const std::filesystem::path& path) {
    static std::atomic<uint64_t> counter{0};
    const uint64_t stamp = uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());
    std::filesystem::path temporary = path;
    temporary += ".tmp" + std::to_string(stamp ^ (counter.fetch_add(1) << 48));
    return temporary;
}

// Held around every read-modify-write of the file by the launcher and each game process, so a rename never replaces marks
// the writer did not read. The OS releases it with a process that dies; the lock file itself is never removed.
class WriteLock {
public:
    explicit WriteLock(const std::filesystem::path& store) {
        std::error_code ec;
        std::filesystem::create_directories(store.parent_path(), ec);
        std::filesystem::path path = store;
        path += ".lock";
        const auto give_up = std::chrono::steady_clock::now() + kLockWait;
#ifdef _WIN32
        handle_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) return;
        for (;;) {
            OVERLAPPED at{};
            if (LockFileEx(handle_, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &at)) {
                held_ = true;
                return;
            }
            if (std::chrono::steady_clock::now() >= give_up) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
#else
        fd_ = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd_ < 0) return;
        for (;;) {
            if (flock(fd_, LOCK_EX | LOCK_NB) == 0) {
                held_ = true;
                return;
            }
            if (std::chrono::steady_clock::now() >= give_up) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
#endif
    }
    ~WriteLock() {
#ifdef _WIN32
        if (handle_ == INVALID_HANDLE_VALUE) return;
        if (held_) {
            OVERLAPPED at{};
            UnlockFileEx(handle_, 0, 1, 0, &at);
        }
        CloseHandle(handle_);
#else
        if (fd_ < 0) return;
        if (held_) flock(fd_, LOCK_UN);
        close(fd_);
#endif
    }
    WriteLock(const WriteLock&) = delete;
    WriteLock& operator=(const WriteLock&) = delete;
    bool held() const { return held_; }

private:
#ifdef _WIN32
    HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
    int fd_ = -1;
#endif
    bool held_ = false;
};

} // namespace

bool WriteFileAtomic(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    const std::filesystem::path temporary = TemporaryFor(path);
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
        if (!out.flush()) {
            out.close();
            std::filesystem::remove(temporary, ec);
            return false;
        }
    }
    std::filesystem::rename(temporary, path, ec);
    if (ec) std::filesystem::remove(temporary, ec);
    return !ec;
}

bool WithIntegrityFileLock(const std::filesystem::path& file, const std::function<bool()>& work) {
    const WriteLock lock(file);
    return lock.held() && work();
}

bool ValidSaveKey(const SaveKey& key) {
    return ValidName(key.title_id, kTitleChars) && ValidName(key.save_dir, kDirChars);
}

std::filesystem::path SaveIntegrityStorePath(const std::filesystem::path& user_dir) {
    return user_dir / "online_integrity.dat";
}

bool ValidScope(std::string_view scope) {
    return scope == kSharedScope || scope == kPitScope || scope == kCampaignScope;
}

uint32_t SaveIntegrityStore::SaveWideFlags(const SaveKey& key) const {
    for (const auto& [stored, flags] : entries_) {
        if (stored == key) return flags;
    }
    return 0;
}

uint32_t SaveIntegrityStore::Flags(const SaveKey& key) const {
    uint32_t flags = SaveWideFlags(key);
    for (const ScopedMark& mark : scoped_) {
        if (mark.save == key) flags |= mark.flags & kIntegrityKnownBits;
    }
    return flags;
}

uint32_t SaveIntegrityStore::TitleFlags(std::string_view title_id) const {
    uint32_t flags = 0;
    for (const auto& [stored, bits] : entries_) {
        if (stored.title_id == title_id) flags |= bits;
    }
    for (const ScopedMark& mark : scoped_) {
        if (mark.save.title_id == title_id) flags |= mark.flags & kIntegrityKnownBits;
    }
    return flags;
}

uint32_t SaveIntegrityStore::ScopeFlags(const SaveKey& key, std::string_view scope) const {
    for (const ScopedMark& mark : scoped_) {
        if (mark.save == key && mark.scope == scope) return mark.flags;
    }
    return 0;
}

bool SaveIntegrityStore::Known(const SaveKey& key) const {
    return SaveWideFlags(key) != 0 || std::ranges::any_of(scoped_, [&](const ScopedMark& m) { return m.save == key; });
}

void SaveIntegrityStore::MarkScope(const SaveKey& key, std::string_view scope, uint32_t bits) {
    bits &= kIntegrityScopedBits;
    if (bits == 0 || !ValidSaveKey(key) || !ValidScope(scope)) return;
    const std::string name(scope);
    const auto at = std::ranges::find_if(scoped_, [&](const ScopedMark& m) { return !(std::tie(m.save, m.scope) < std::tie(key, name)); });
    if (at != scoped_.end() && at->save == key && at->scope == name) {
        at->flags |= bits;
    } else {
        scoped_.insert(at, {key, name, bits});
    }
}

int SaveIntegrityStore::ScopeIntegrity(const SaveKey& key, std::string_view scope) const {
    const uint32_t own = ScopeFlags(key, scope);
    if (own & kIntegrityKnownBits) return int(own & kIntegrityKnownBits);
    if (SaveWideFlags(key)) return -1;
    return ScopeFlags(key, kSharedScope) & kIntegrityUnresolved ? -1 : 0;
}

void SaveIntegrityStore::Mark(const SaveKey& key, uint32_t bits) {
    bits &= kIntegrityKnownBits;
    if (bits == 0 || !ValidSaveKey(key)) return;
    const auto at = std::ranges::lower_bound(entries_, key, {}, &std::pair<SaveKey, uint32_t>::first);
    if (at != entries_.end() && at->first == key) {
        at->second |= bits;
    } else {
        entries_.insert(at, {key, bits});
    }
}

std::vector<uint8_t> SaveIntegrityStore::Serialize() const {
    std::vector<uint8_t> out;
    Put32(out, kMagic);
    Put32(out, scoped_.empty() ? kVersion : kScopedVersion);
    Put32(out, uint32_t(entries_.size()));
    for (const auto& [key, flags] : entries_) {
        PutText(out, key.title_id);
        PutText(out, key.save_dir);
        Put32(out, flags);
    }
    if (scoped_.empty()) return out;
    Put32(out, uint32_t(scoped_.size()));
    for (const ScopedMark& mark : scoped_) {
        PutText(out, mark.save.title_id);
        PutText(out, mark.save.save_dir);
        PutText(out, mark.scope);
        Put32(out, mark.flags);
    }
    return out;
}

bool SaveIntegrityStore::Parse(std::span<const uint8_t> bytes) {
    Cursor in(bytes);
    uint32_t magic = 0, version = 0, count = 0;
    if (!in.U32(magic) || magic != kMagic || !in.U32(version)) {
        error_ = "unrecognized online integrity data";
        return false;
    }
    if (version != kVersion && version != kScopedVersion) {
        error_ = "online integrity file version " + std::to_string(version) + " is not supported";
        return false;
    }
    if (!in.U32(count)) {
        error_ = "online integrity file is truncated";
        return false;
    }
    std::vector<std::pair<SaveKey, uint32_t>> entries;
    for (uint32_t i = 0; i < count; ++i) {
        SaveKey key;
        uint32_t flags = 0;
        if (!in.Text(key.title_id) || !in.Text(key.save_dir) || !in.U32(flags)) {
            error_ = "online integrity file is truncated";
            return false;
        }
        const bool ordered = entries.empty() || entries.back().first < key;
        if (!ValidSaveKey(key) || flags == 0 || (flags & ~kIntegrityKnownBits) != 0 || !ordered) {
            error_ = "online integrity file has a malformed entry";
            return false;
        }
        entries.emplace_back(std::move(key), flags);
    }
    std::vector<ScopedMark> scoped;
    if (version == kScopedVersion) {
        if (!in.U32(count)) {
            error_ = "online integrity file is truncated";
            return false;
        }
        for (uint32_t i = 0; i < count; ++i) {
            ScopedMark mark;
            if (!in.Text(mark.save.title_id) || !in.Text(mark.save.save_dir) || !in.Text(mark.scope) || !in.U32(mark.flags)) {
                error_ = "online integrity file is truncated";
                return false;
            }
            const bool ordered =
                scoped.empty() || std::tie(scoped.back().save, scoped.back().scope) < std::tie(mark.save, mark.scope);
            if (!ValidSaveKey(mark.save) || !ValidScope(mark.scope) || mark.flags == 0 ||
                (mark.flags & ~kIntegrityScopedBits) != 0 || !ordered) {
                error_ = "online integrity file has a malformed entry";
                return false;
            }
            scoped.push_back(std::move(mark));
        }
        if (scoped.empty()) {
            error_ = "online integrity file has a malformed entry";
            return false;
        }
    }
    if (!in.done()) {
        error_ = "online integrity file has trailing data";
        return false;
    }
    entries_ = std::move(entries);
    scoped_ = std::move(scoped);
    error_.clear();
    return true;
}

bool SaveIntegrityStore::Load() {
    entries_.clear();
    scoped_.clear();
    error_.clear();
    bool readable = true;
    const std::optional<std::vector<uint8_t>> bytes = ReadAll(path_, readable);
    if (!readable) {
        error_ = "the online integrity file cannot be read";
        return false;
    }
    return !bytes || Parse(*bytes);
}

bool SaveIntegrityStore::Save() const {
    return error_.empty() && WriteFileAtomic(path_, Serialize());
}

MarkResult MarkIntegrityScopes(const std::filesystem::path& user_dir, const SaveKey& key, std::span<const std::string> scopes,
                               uint32_t bits, std::string* error) {
    bits &= kIntegrityScopedBits;
    const bool valid = bits != 0 && ValidSaveKey(key) && !scopes.empty() &&
                       std::ranges::all_of(scopes, [](const std::string& scope) { return ValidScope(scope); });
    if (!valid) {
        if (error) *error = "invalid save key or scope";
        return MarkResult::kFailed;
    }
    SaveIntegrityStore store(SaveIntegrityStorePath(user_dir));
    const WriteLock lock(store.path());
    if (!lock.held()) {
        if (error) *error = "the online integrity file is busy";
        return MarkResult::kFailed;
    }
    bool wrote = false;
    for (int attempt = 0; attempt < kMarkAttempts; ++attempt) {
        if (!store.Load()) break;
        const bool marked = std::ranges::all_of(scopes, [&](const std::string& scope) {
            return (store.ScopeFlags(key, scope) & bits) == bits;
        });
        if (marked) return wrote ? MarkResult::kMarked : MarkResult::kAlreadySet;
        for (const std::string& scope : scopes) store.MarkScope(key, scope, bits);
        if (!store.Save()) break;
        wrote = true;
    }
    if (error) *error = store.error().empty() ? "the online integrity file could not be written" : store.error();
    return MarkResult::kFailed;
}

namespace {

constexpr size_t kFileBytesMax = 64u << 20;
constexpr size_t kSiblingsMax = 32;

std::filesystem::path LineagePath(const std::filesystem::path& user_dir) { return user_dir / "save_lineage.json"; }

std::string HexOf(std::span<const uint8_t> bytes) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    for (const uint8_t byte : bytes) {
        out.push_back(kHex[byte >> 4]);
        out.push_back(kHex[byte & 15]);
    }
    return out;
}

// The game stores a save as JSON with every character in four bytes behind a twelve byte header that replaces the first
// three characters ({"v of {"version").
std::optional<std::string> DecodeSaveText(const std::vector<uint8_t>& bytes) {
    constexpr size_t kHeader = 12;
    if (bytes.size() < kHeader + 4 || (bytes.size() - kHeader) % 4 != 0) return std::nullopt;
    for (size_t i = 0; i < 10; ++i)
        if (bytes[i] != i) return std::nullopt;
    std::string text = "{\"v";
    for (size_t at = kHeader; at < bytes.size(); at += 4) {
        const uint32_t code = uint32_t(bytes[at]) | uint32_t(bytes[at + 1]) << 8 | uint32_t(bytes[at + 2]) << 16 | uint32_t(bytes[at + 3]) << 24;
        if (code == 0 && at + 4 == bytes.size()) break;
        if (code >= 0x80 || code == 0) return std::nullopt;
        text.push_back(char(code));
    }
    return text;
}

// The fields of the global save that are progression; volume, language and the other settings are not.
std::optional<std::string> GlobalProgression(const net::Json& root) {
    const net::Json& global = root["globalSaveDataV1ref"];
    if (!global.is_object() || !global["pitData"].is_string()) return std::nullopt;
    std::string out = global["pitData"].as_string();
    for (const auto& [name, value] : global.members()) {
        if (name == "isPitUnlocked" || name == "hasBeatenGame" || name == "isHermesModeUnlocked" ||
            name.starts_with("personalRecordSpeedrun") || name.starts_with("chapterBestSpeedrun")) {
            out += "\n" + name + "=" + value.dump();
        }
    }
    return out;
}

std::string FileDigest(const std::vector<uint8_t>& bytes) {
    if (const std::optional<std::string> text = DecodeSaveText(bytes)) {
        if (const std::optional<net::Json> root = net::Json::parse(*text)) {
            if (const std::optional<std::string> progression = GlobalProgression(*root)) return Sha256Hex("progression\n" + *progression);
        }
    }
    Sha256 hash;
    hash.Update(bytes.data(), bytes.size());
    const auto digest = hash.Final();
    return HexOf(digest);
}

} // namespace

std::string ContainerFingerprint(const std::filesystem::path& container) {
    std::error_code ec;
    if (!std::filesystem::is_directory(container, ec)) return ec ? "?" : "";
    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(container, ec)) {
        if (entry.is_regular_file(ec) && Utf8(entry.path().filename()).front() != '.') files.push_back(entry.path());
    }
    if (ec) return "?";
    if (files.empty()) return "";
    std::ranges::sort(files);
    Sha256 total;
    for (const auto& file : files) {
        std::error_code size_error;
        const auto size = std::filesystem::file_size(file, size_error);
        if (size_error || size > kFileBytesMax) return "?";
        bool readable = true;
        const std::optional<std::vector<uint8_t>> bytes = ReadAll(file, readable);
        if (!readable || !bytes) return "?";
        const std::string line = Utf8(file.filename()) + '\0' + FileDigest(*bytes) + '\n';
        total.Update(line.data(), line.size());
    }
    const auto digest = total.Final();
    return HexOf(std::span<const uint8_t>(digest.data(), 16));
}

namespace {

std::vector<LineageSibling> SiblingsOf(const std::filesystem::path& container) {
    std::vector<LineageSibling> siblings;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(container.parent_path(), ec)) {
        const std::string name = Utf8(entry.path().filename());
        if (siblings.size() >= kSiblingsMax || !entry.is_directory(ec) || name.find('.') != std::string::npos) continue;
        if (!ValidName(name, kDirChars)) continue;
        siblings.push_back({name, ContainerFingerprint(entry.path())});
    }
    return siblings;
}

} // namespace

std::optional<ObserveResult> ObserveContainer(const std::filesystem::path& user_dir, const SaveKey& key, const std::filesystem::path& path,
                                              bool existed_before, bool cheats_configured) {
    if (!ValidSaveKey(key)) return std::nullopt;
    SaveIntegrityStore store(SaveIntegrityStorePath(user_dir));
    const WriteLock lock(store.path());
    SaveLineage lineage(LineagePath(user_dir));
    if (!lock.held() || !store.Load() || !lineage.Load()) return std::nullopt;
    const std::vector<LineageSibling> siblings = lineage.Started(key.title_id) ? std::vector<LineageSibling>{} : SiblingsOf(path);
    const LineageVerdict verdict =
        lineage.Observe(key.title_id, key.save_dir, ContainerFingerprint(path), existed_before, cheats_configured, siblings);
    if (!lineage.Save()) return std::nullopt;
    return ObserveResult{Observation(int(verdict.origin)), verdict.unknown};
}

bool RecordContainerState(const std::filesystem::path& user_dir, const SaveKey& key, const std::filesystem::path& path) {
    if (!ValidSaveKey(key)) return false;
    SaveIntegrityStore store(SaveIntegrityStorePath(user_dir));
    const WriteLock lock(store.path());
    SaveLineage lineage(LineagePath(user_dir));
    if (!lock.held() || !lineage.Load() || !lineage.Has(key.title_id, key.save_dir)) return false;
    const std::string fingerprint = ContainerFingerprint(path);
    return fingerprint != "?" && lineage.Record(key.title_id, key.save_dir, fingerprint) && lineage.Save();
}

ScopeState ReadScopeState(const std::filesystem::path& user_dir, const SaveKey& key, std::string_view scope) {
    ScopeState state;
    if (!ValidSaveKey(key) || !ValidScope(scope)) return state;
    SaveIntegrityStore store(SaveIntegrityStorePath(user_dir));
    SaveLineage lineage(LineagePath(user_dir));
    if (!store.Load() || !lineage.Load()) return state;
    uint32_t bits = 0;
    bool unresolved = lineage.Unknown(key.title_id, key.save_dir);
    for (const std::string& member : lineage.Members(key.title_id, key.save_dir)) {
        const size_t slash = member.find('/');
        const SaveKey other{member.substr(0, slash), member.substr(slash + 1)};
        bits |= store.ScopeFlags(other, scope) & kIntegrityKnownBits;
        unresolved = unresolved || (store.ScopeFlags(other, kSharedScope) & kIntegrityUnresolved) != 0;
    }
    state.integrity = bits ? int(bits) : unresolved ? -1 : 0;
    state.preexisting = lineage.Preexisting(key.title_id, key.save_dir);
    state.tracked = lineage.Has(key.title_id, key.save_dir);
    return state;
}

namespace {

// The game's C runtime calls these during its saves: an exception (std::bad_alloc under memory exhaustion) must not
// cross into it. The failure value it returns instead makes the progression read unknown.
template <typename Result, typename Body>
Result Guarded(const char* what, Result failure, Body&& body) noexcept {
    try {
        return body();
    } catch (const std::exception& error) {
        std::printf("Save integrity: %s failed: %s\n", what, error.what());
    } catch (...) {
        std::printf("Save integrity: %s failed\n", what);
    }
    return failure;
}

} // namespace

} // namespace sos

extern "C" int sos_save_integrity_scope(const char* user_dir, const char* title_id, const char* save_dir, const char* scope) {
    if (!user_dir || !title_id || !save_dir || !scope) return -1;
    return sos::Guarded("reading a scope", -1, [&] {
        return sos::ReadScopeState(sos::PathFromUtf8(user_dir), {title_id, save_dir}, scope).integrity;
    });
}

extern "C" int sos_save_integrity_mark(const char* user_dir, const char* title_id, const char* save_dir,
                                       const char* const* names, int count, unsigned bits) {
    if (!user_dir || !title_id || !save_dir || count <= 0 || !names) return 0;
    return sos::Guarded("marking a scope", 0, [&] {
        std::vector<std::string> scopes;
        for (int i = 0; i < count; ++i) {
            if (!names[i] || !sos::ValidScope(names[i])) return 0;
            scopes.emplace_back(names[i]);
        }
        return int(sos::MarkIntegrityScopes(sos::PathFromUtf8(user_dir), {title_id, save_dir}, scopes, bits) != sos::MarkResult::kFailed);
    });
}

extern "C" unsigned sos_save_integrity_history(const char* user_dir, const char* title_id, const char* save_dir) {
    if (!user_dir || !title_id || !save_dir) return 0;
    return sos::Guarded("reading the history", 0u, [&] {
        return sos::ReadScopeState(sos::PathFromUtf8(user_dir), {title_id, save_dir}, sos::kSharedScope).preexisting ? sos::kIntegrityPreexisting : 0u;
    });
}

extern "C" int sos_save_integrity_observe(const char* user_dir, const char* title_id, const char* save_dir, const char* path,
                                          int existed_before, int cheats_configured) {
    if (!user_dir || !title_id || !save_dir || !path) return -1;
    return sos::Guarded("observing a save", -1, [&] {
        const auto result = sos::ObserveContainer(sos::PathFromUtf8(user_dir), {title_id, save_dir}, sos::PathFromUtf8(path),
                                                  existed_before != 0, cheats_configured != 0);
        return result ? int(result->observation) + (result->unknown ? 16 : 0) : -1;
    });
}

extern "C" int sos_save_integrity_record(const char* user_dir, const char* title_id, const char* save_dir, const char* path) {
    if (!user_dir || !title_id || !save_dir || !path) return 0;
    return sos::Guarded("recording a save", 0, [&] {
        return sos::RecordContainerState(sos::PathFromUtf8(user_dir), {title_id, save_dir}, sos::PathFromUtf8(path)) ? 1 : 0;
    });
}
