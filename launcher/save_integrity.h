// Save integrity (docs/ONLINE.md, Save integrity): which progression of a save container had gameplay cheats. Kept in
// user/online_integrity.dat beside the saves, never inside them; a mark is never cleared.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sos {

bool WithIntegrityFileLock(const std::filesystem::path& file, const std::function<bool()>& work);

inline constexpr uint32_t kIntegrityCheatUsed = 1u << 0;
// Kept for the file format and the lobby's flags; this port has no save editor that sets it.
inline constexpr uint32_t kIntegrityEditorUsed = 1u << 1;
inline constexpr uint32_t kIntegrityKnownBits = kIntegrityCheatUsed | kIntegrityEditorUsed;
// History only: a mark whose progression could not be told apart.
inline constexpr uint32_t kIntegrityUnattributed = 1u << 2;
// Only on the shared scope: the benefited progression could not be resolved; every scope of the container without marks
// of its own reads unknown.
inline constexpr uint32_t kIntegrityUnresolved = 1u << 3;
// History only: the container held progress before this port tracked integrity; it is not evidence of cheats and never
// certifies that earlier progress. The ledger (save_lineage.h) is its source.
inline constexpr uint32_t kIntegrityPreexisting = 1u << 4;
// History only, on the shared scope: the port saw the container created, so all of its progress was observed.
inline constexpr uint32_t kIntegrityTracked = 1u << 5;
inline constexpr uint32_t kIntegrityScopedBits =
    kIntegrityKnownBits | kIntegrityUnattributed | kIntegrityUnresolved | kIntegrityPreexisting | kIntegrityTracked;

// The progression scopes of one save container (scripts/pit_stats_sites.py documents what each holds).
inline constexpr std::string_view kSharedScope = "shared";
inline constexpr std::string_view kPitScope = "pit";
inline constexpr std::string_view kCampaignScope = "campaign";

// One save container: the title id and the savedata directory.
struct SaveKey {
    std::string title_id;
    std::string save_dir;
    bool operator==(const SaveKey&) const = default;
    auto operator<=>(const SaveKey&) const = default;
};

bool ValidSaveKey(const SaveKey& key);
bool ValidScope(std::string_view scope);

struct ScopedMark {
    SaveKey save;
    std::string scope;
    uint32_t flags = 0;
    bool operator==(const ScopedMark&) const = default;
};

// user/online_integrity.dat. Written atomically; an unreadable or newer file is never overwritten.
class SaveIntegrityStore {
public:
    explicit SaveIntegrityStore(std::filesystem::path path) : path_(std::move(path)) {}
    bool Load();
    bool Save() const;
    const std::filesystem::path& path() const { return path_; }
    const std::string& error() const { return error_; }

    // Every cheat bit of the container, whatever its scope.
    uint32_t Flags(const SaveKey& key) const;
    uint32_t TitleFlags(std::string_view title_id) const;
    void Mark(const SaveKey& key, uint32_t bits);
    void MarkScope(const SaveKey& key, std::string_view scope, uint32_t bits);
    uint32_t ScopeFlags(const SaveKey& key, std::string_view scope) const;
    // A scope's integrity as the Leaderboards read it: 0 clean, its cheat bits, or -1 when it cannot be told.
    int ScopeIntegrity(const SaveKey& key, std::string_view scope) const;
    bool Known(const SaveKey& key) const;
    const std::vector<std::pair<SaveKey, uint32_t>>& entries() const { return entries_; }
    const std::vector<ScopedMark>& scoped() const { return scoped_; }

    std::vector<uint8_t> Serialize() const;
    bool Parse(std::span<const uint8_t> bytes);

private:
    uint32_t SaveWideFlags(const SaveKey& key) const;

    std::filesystem::path path_;
    std::vector<std::pair<SaveKey, uint32_t>> entries_;
    std::vector<ScopedMark> scoped_;
    mutable std::string error_;
};

std::filesystem::path SaveIntegrityStorePath(const std::filesystem::path& user_dir);

enum class MarkResult { kAlreadySet, kMarked, kFailed };

// Marks every scope after reading the file again under the lock, so marks another process wrote are kept.
MarkResult MarkIntegrityScopes(const std::filesystem::path& user_dir, const SaveKey& key, std::span<const std::string> scopes,
                               uint32_t bits, std::string* error = nullptr);

bool WriteFileAtomic(const std::filesystem::path& path, const std::vector<uint8_t>& bytes);

// The progression a container holds, as a digest: "" for an empty container, "?" when it cannot be read. Settings in the
// global save are left out, so the digest changes only when progression does.
std::string ContainerFingerprint(const std::filesystem::path& container);

// What a mount found: the progression is the one this container had, a copy or restore of one the ledger knows, existing
// before tracking began, new, or content no recorded state explains (edited or imported), which reads unknown.
enum class Observation { kKnown, kCreated, kPreexisting, kCopy, kRestored, kForeign };
struct ObserveResult {
    Observation observation = Observation::kKnown;
    bool unknown = false;
};
// Called when a container mounts (`path` is its folder). The first container of a title also adopts its siblings.
std::optional<ObserveResult> ObserveContainer(const std::filesystem::path& user_dir, const SaveKey& key,
                                              const std::filesystem::path& path, bool existed_before, bool cheats_configured);
// Called before a container is written, with the folder holding what is about to be saved: the new state joins the ledger
// first, so a restore of it later is recognised. False when it could not be recorded.
bool RecordContainerState(const std::filesystem::path& user_dir, const SaveKey& key, const std::filesystem::path& path);

// The integrity of `scope` in a container (-1 unknown) and what the ledger says of it, for the launcher and the runtime.
struct ScopeState {
    int integrity = -1;
    bool preexisting = false;
    bool tracked = false;  // the container is in the ledger
};
ScopeState ReadScopeState(const std::filesystem::path& user_dir, const SaveKey& key, std::string_view scope);

} // namespace sos

// For the runtime (C). The flags of one scope (0 to 3), or -1 when unknown.
extern "C" int sos_save_integrity_scope(const char* user_dir, const char* title_id, const char* save_dir, const char* scope);
// Marks each scope. 1 when the bits are recorded.
extern "C" int sos_save_integrity_mark(const char* user_dir, const char* title_id, const char* save_dir,
                                       const char* const* scopes, int count, unsigned bits);
// The history bits of a container (kIntegrityPreexisting when it existed before tracking); 0 when unreadable.
extern "C" unsigned sos_save_integrity_history(const char* user_dir, const char* title_id, const char* save_dir);
// ObserveContainer: the Observation (0 known, 1 created, 2 preexisting, 3 copy, 4 restored, 5 foreign) plus 16 when the
// progression is unknown; -1 when the ledger could not be updated.
extern "C" int sos_save_integrity_observe(const char* user_dir, const char* title_id, const char* save_dir, const char* path,
                                          int existed_before, int cheats_configured);
// RecordContainerState: 1 when recorded.
extern "C" int sos_save_integrity_record(const char* user_dir, const char* title_id, const char* save_dir, const char* path);
