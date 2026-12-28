#include "mods.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iterator>
#include <optional>
#include <system_error>

#include "net/json.h"
#include "paths.h"
#include "sos_mod_api.h"
#include "utf8.h"

namespace sos {
namespace {

using net::Json;
namespace fs = std::filesystem;

constexpr uintmax_t kMostFileBytes = 256 * 1024;
constexpr size_t kMostTextBytes = 1024;
constexpr size_t kMostMods = 64;
constexpr size_t kMostOptions = 64;

constexpr char kNotReadable[] = "Its mod.json cannot be read.";
constexpr char kOtherApi[] = "It was made for another version of this port.";
constexpr char kWrongId[] = "The id in its mod.json is not the name of its folder.";
constexpr char kWrongLibrary[] = "Its library is missing or outside its own folder.";
constexpr char kWrongOption[] = "One of the options in its mod.json is wrong.";
constexpr char kWrongStubs[] = "It asks for too much room.";
constexpr char kNoBuilds[] = "Its mod.json names no game version.";

// Ids and option keys: lower-case letters, digits, - and _.
bool IsIdentifier(std::string_view text) {
    return !text.empty() && text.size() <= 48 &&
           text.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") == std::string_view::npos;
}

std::optional<Json> ReadJson(const fs::path& file) {
    std::error_code ec;
    const uintmax_t size = fs::file_size(file, ec);
    if (ec || size > kMostFileBytes) return std::nullopt;
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    if (text.starts_with("\xEF\xBB\xBF")) text.erase(0, 3);
    std::optional<Json> json = Json::parse(text);
    if (!json || !json->is_object()) return std::nullopt;
    return json;
}

// One line of text, for the page and the log.
std::string TextOf(const Json& object, std::string_view key) {
    std::string text = object[key].as_string().substr(0, kMostTextBytes);
    std::replace_if(text.begin(), text.end(), [](unsigned char c) { return c < 0x20 || c == 0x7F; }, ' ');
    return text;
}

std::string ValueText(const Json& value) {
    if (value.is_bool()) return value.as_bool() ? "1" : "0";
    if (value.is_number()) return std::to_string(value.as_int());
    return value.as_string().substr(0, kMostTextBytes);
}

std::optional<int> WholeNumber(std::string_view text) {
    int value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc() || end != text.data() + text.size()) return std::nullopt;
    return value;
}

std::optional<ModOption> ReadOption(const Json& json) {
    ModOption option;
    option.key = json["key"].as_string();
    option.label = TextOf(json, "label");
    option.help = TextOf(json, "help");
    option.default_value = ValueText(json["default"]);
    if (!IsIdentifier(option.key) || option.label.empty()) return std::nullopt;
    const std::string& type = json["type"].as_string();
    if (type == "toggle") {
        option.type = ModOption::Type::kToggle;
        if (option.default_value.empty()) option.default_value = "0";
    } else if (type == "number") {
        option.type = ModOption::Type::kNumber;
        constexpr int64_t kFarthest = 1'000'000'000;
        const int64_t min = json["min"].as_int(), max = json["max"].as_int();
        if (!json["min"].is_number() || !json["max"].is_number() || min >= max || min < -kFarthest || max > kFarthest) {
            return std::nullopt;
        }
        option.min = int(min);
        option.max = int(max);
    } else if (type == "choice") {
        option.type = ModOption::Type::kChoice;
        for (const Json& choice : json["choices"].items()) {
            option.choices.push_back({ValueText(choice["value"]), TextOf(choice, "label")});
            if (option.choices.back().label.empty()) return std::nullopt;
        }
    } else if (type == "text") {
        option.type = ModOption::Type::kText;
    } else if (type == "password") {
        option.type = ModOption::Type::kPassword;
    } else {
        return std::nullopt;
    }
    if (!IsValidModOption(option, option.default_value)) return std::nullopt;
    return option;
}

// The library named by mod.json, only when it is a file inside the mod's own folder, links followed.
fs::path LibraryIn(const fs::path& folder, const std::string& name) {
    const fs::path relative = PathFromUtf8(name);
    if (name.empty() || relative.is_absolute() || relative.has_root_name() || relative.has_root_directory()) return {};
    std::error_code ec;
    const fs::path home = fs::canonical(folder, ec);
    if (ec) return {};
    const fs::path library = fs::canonical(home / relative, ec);
    if (ec || !fs::is_regular_file(library, ec) || ec) return {};
    const auto [left, right] = std::mismatch(home.begin(), home.end(), library.begin(), library.end());
    return left == home.end() && right != library.end() ? library : fs::path{};
}

Mod ReadMod(const fs::path& folder) {
    Mod mod;
    mod.folder = folder;
    mod.id = mod.name = Utf8(folder.filename());
    const std::optional<Json> json = ReadJson(folder / "mod.json");
    if (!json) {
        mod.problem = kNotReadable;
        return mod;
    }
    if (const std::string name = TextOf(*json, "name"); !name.empty()) mod.name = name;
    mod.version = TextOf(*json, "version");
    mod.author = TextOf(*json, "author");
    mod.description = TextOf(*json, "description");
    mod.gameplay = (*json)["gameplay"].as_bool(true);
    mod.own_saves = (*json)["own_saves"].as_bool(mod.gameplay);
    if (!IsIdentifier(mod.id) || (*json)["id"].as_string() != mod.id) mod.problem = kWrongId;
    if (mod.problem.empty() && (*json)["api"].as_int() != SOS_MOD_API_VERSION) mod.problem = kOtherApi;
    if (!mod.problem.empty()) return mod;
    for (const Json& build : (*json)["builds"].items()) mod.builds.push_back(build.as_string());
    const int64_t stubs = (*json)["stub_bytes"].as_int();
    const std::vector<Json>& options = (*json)["options"].items();
    if (stubs < 0 || stubs > int64_t(kMostModStubBytes)) mod.problem = kWrongStubs;
    else mod.stub_bytes = size_t(stubs);
    for (const Json& entry : options) {
        std::optional<ModOption> option = ReadOption(entry);
        if (!option || mod.FindOption(option->key) || mod.options.size() == kMostOptions) {
            mod.problem = kWrongOption;
            break;
        }
        mod.options.push_back(std::move(*option));
    }
    mod.library = LibraryIn(folder, (*json)["library"].as_string());
    if (mod.library.empty()) mod.problem = kWrongLibrary;
    if (mod.builds.empty()) mod.problem = kNoBuilds;
    return mod;
}

} // namespace

const ModOption* Mod::FindOption(std::string_view key) const {
    const auto found = std::find_if(options.begin(), options.end(), [&](const ModOption& option) { return option.key == key; });
    return found == options.end() ? nullptr : &*found;
}

bool Mod::Supports(std::string_view build_key) const {
    return std::find(builds.begin(), builds.end(), build_key) != builds.end();
}

fs::path ModsDirectory() {
    fs::path directory;
    return ExecutableDirectory(directory) ? directory / "mods" : fs::path{};
}

std::vector<Mod> FindMods(const fs::path& directory) {
    std::vector<Mod> mods;
    std::error_code ec;
    if (directory.empty()) return mods;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end && mods.size() < kMostMods; it.increment(ec)) {
        std::error_code entry;
        if (it->is_directory(entry) && fs::is_regular_file(it->path() / "mod.json", entry)) mods.push_back(ReadMod(it->path()));
    }
    std::sort(mods.begin(), mods.end(), [](const Mod& a, const Mod& b) { return a.id < b.id; });
    return mods;
}

bool IsValidModOption(const ModOption& option, std::string_view value) {
    switch (option.type) {
    case ModOption::Type::kToggle: return value == "0" || value == "1";
    case ModOption::Type::kNumber: {
        const std::optional<int> number = WholeNumber(value);
        return number && *number >= option.min && *number <= option.max;
    }
    case ModOption::Type::kChoice:
        return std::any_of(option.choices.begin(), option.choices.end(),
                           [&](const ModOption::Choice& choice) { return choice.value == value; });
    case ModOption::Type::kText:
    case ModOption::Type::kPassword: return value.size() <= kMostTextBytes;
    }
    return false;
}

ModSettings::ModSettings(const fs::path& user_dir) : file_(user_dir / "mods.json") {
    const std::optional<Json> json = ReadJson(file_);
    if (!json) return;
    for (const auto& [id, saved] : json->members()) {
        State& state = mods_[id];
        state.on = saved["on"].as_bool();
        for (const auto& [key, value] : saved["options"].members()) state.options[key] = value.as_string();
    }
}

bool ModSettings::IsOn(const std::string& id) const {
    const auto found = mods_.find(id);
    return found != mods_.end() && found->second.on;
}

void ModSettings::SetOn(const Mod& mod, bool on) { mods_[mod.id].on = on; }

std::string ModSettings::Get(const Mod& mod, const ModOption& option) const {
    const auto found = mods_.find(mod.id);
    if (found == mods_.end()) return option.default_value;
    const auto value = found->second.options.find(option.key);
    return value != found->second.options.end() && IsValidModOption(option, value->second) ? value->second : option.default_value;
}

void ModSettings::Set(const Mod& mod, const ModOption& option, std::string value) {
    mods_[mod.id].options[option.key] = std::move(value);
}

bool ModSettings::Save() const {
    Json json = Json::Object();
    for (const auto& [id, state] : mods_) {
        Json options = Json::Object();
        for (const auto& [key, value] : state.options) options.set(key, value);
        Json entry = Json::Object();
        entry.set("on", state.on);
        entry.set("options", std::move(options));
        json.set(id, std::move(entry));
    }
    std::error_code ec;
    fs::create_directories(file_.parent_path(), ec);
    fs::path fresh = file_;
    fresh += ".tmp";
    {
        std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
        out << json.dump() << '\n';
        out.close();
        if (!out) {
            fs::remove(fresh, ec);
            return false;
        }
    }
    fs::rename(fresh, file_, ec);
    if (!ec) return true;
    std::error_code ignored;
    fs::remove(fresh, ignored);
    return false;
}

} // namespace sos
