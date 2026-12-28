// The mods installed next to the game, mods\<id>\mod.json, and which of them the player turned on (user\mods.json). Shared by
// the launcher's Mods page and the game (src/runtime_mods.cpp). The file format is in docs/MODS.md.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace sos {

struct ModOption {
    enum class Type { kToggle, kNumber, kChoice, kText, kPassword };
    struct Choice {
        std::string value, label;
    };
    std::string key, label, help, default_value;
    Type type = Type::kText;
    int min = 0, max = 0;         // kNumber
    std::vector<Choice> choices;  // kChoice
};

struct Mod {
    std::string id, name, version, author, description;
    std::filesystem::path folder, library;
    std::vector<std::string> builds;
    size_t stub_bytes = 0;
    bool gameplay = true;   // it changes how the game plays: no Online Play, and the saves count as played with cheats
    bool own_saves = true;  // it does not use the normal saves; as `gameplay` when mod.json does not say
    std::vector<ModOption> options;
    std::string problem;  // why it cannot be used, in English; empty when it can

    const ModOption* FindOption(std::string_view key) const;
    bool Supports(std::string_view build_key) const;
};

inline constexpr size_t kMostModStubBytes = 1024 * 1024;

// mods next to the executable.
std::filesystem::path ModsDirectory();

// Every folder of `directory` that has a mod.json, by name. A mod with a wrong mod.json is listed with its problem.
std::vector<Mod> FindMods(const std::filesystem::path& directory);

// False for a value the option does not take; the default is used then.
bool IsValidModOption(const ModOption& option, std::string_view value);

class ModSettings {
public:
    explicit ModSettings(const std::filesystem::path& user_dir);

    bool IsOn(const std::string& id) const;
    void SetOn(const Mod& mod, bool on);
    std::string Get(const Mod& mod, const ModOption& option) const;
    void Set(const Mod& mod, const ModOption& option, std::string value);
    bool Save() const;

private:
    struct State {
        bool on = false;
        std::map<std::string, std::string> options;
    };
    std::filesystem::path file_;
    std::map<std::string, State> mods_;
};

} // namespace sos
