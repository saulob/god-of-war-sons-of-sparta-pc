// Which progression a save container holds (docs/ONLINE.md, Save integrity): a ledger of the progression fingerprints each
// container had, so integrity marks follow a copied, renamed or restored save instead of its folder name.
#pragma once

#include <filesystem>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sos {

enum class LineageOrigin { kKnown, kCreated, kPreexisting, kCopy, kRestored, kForeign };

struct LineageVerdict {
    LineageOrigin origin = LineageOrigin::kKnown;
    std::string lineage;
    // The progression cannot be attributed: its integrity reads unknown.
    bool unknown = false;
};

struct LineageSibling {
    std::string dir, fingerprint;
};

class SaveLineage {
public:
    static constexpr size_t kStatesMax = 128;
    static constexpr size_t kLineagesMax = 64;

    explicit SaveLineage(std::filesystem::path path) : path_(std::move(path)) {}
    bool Load();
    bool Save() const;
    const std::filesystem::path& path() const { return path_; }
    const std::string& error() const { return error_; }

    // The first sight of a title's containers adopts what already exists: `siblings` are its other containers then.
    bool Started(std::string_view title) const { return started_.contains(std::string(title)); }
    // A container was mounted holding `fingerprint` ("" when empty). `existed_before` is false when the game just created it.
    LineageVerdict Observe(std::string_view title, std::string_view dir, const std::string& fingerprint, bool existed_before,
                           bool cheats_configured, std::span<const LineageSibling> siblings);
    // The state a save is about to have, recorded before it is written.
    bool Record(std::string_view title, std::string_view dir, const std::string& fingerprint);
    // Every container of the progression this one holds, itself included; just itself when it has no lineage.
    std::vector<std::string> Members(std::string_view title, std::string_view dir) const;
    bool Has(std::string_view title, std::string_view dir) const { return Find(Container(title, dir)) != nullptr; }
    bool Unknown(std::string_view title, std::string_view dir) const;
    bool Preexisting(std::string_view title, std::string_view dir) const;

private:
    struct Lineage {
        std::string id, origin;
        std::vector<std::string> states, containers;
        bool unknown = false;
    };
    static std::string Container(std::string_view title, std::string_view dir) { return std::string(title) + "/" + std::string(dir); }
    Lineage* Find(const std::string& container);
    const Lineage* Find(const std::string& container) const;
    Lineage* ById(const std::string& id);
    std::string Create(const std::string& container, const char* origin, bool unknown);
    void Attach(Lineage& lineage, const std::string& container);
    void Detach(const std::string& container);
    void AddState(Lineage& lineage, const std::string& fingerprint);
    std::vector<Lineage*> Holders(const std::string& fingerprint);

    std::filesystem::path path_;
    std::string error_;
    std::vector<Lineage> lineages_;
    std::set<std::string> started_;
};

} // namespace sos
