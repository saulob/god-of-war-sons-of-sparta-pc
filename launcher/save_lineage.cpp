#include "save_lineage.h"

#include <algorithm>
#include <fstream>
#include <iterator>

#include "net/json.h"
#include "online/random.h"
#include "save_integrity.h"

namespace sos {
namespace {

using net::Json;

constexpr int kFormat = 1;

bool IsHex(std::string_view text, size_t size) {
    return text.size() == size && std::ranges::all_of(text, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

bool Contains(const std::vector<std::string>& list, const std::string& value) {
    return std::ranges::find(list, value) != list.end();
}

} // namespace

SaveLineage::Lineage* SaveLineage::Find(const std::string& container) {
    for (Lineage& lineage : lineages_)
        if (Contains(lineage.containers, container)) return &lineage;
    return nullptr;
}

const SaveLineage::Lineage* SaveLineage::Find(const std::string& container) const {
    return const_cast<SaveLineage*>(this)->Find(container);
}

std::string SaveLineage::Create(const std::string& container, const char* origin, bool unknown) {
    if (lineages_.size() >= kLineagesMax) {
        const auto empty = std::ranges::find_if(lineages_, [](const Lineage& l) { return l.containers.empty(); });
        if (empty != lineages_.end()) lineages_.erase(empty);
    }
    Lineage lineage;
    lineage.id = online::RandomHex(16);
    lineage.origin = origin;
    lineage.unknown = unknown;
    lineage.containers.push_back(container);
    lineages_.push_back(std::move(lineage));
    return lineages_.back().id;
}

void SaveLineage::Attach(Lineage& lineage, const std::string& container) {
    if (!Contains(lineage.containers, container)) lineage.containers.push_back(container);
}

void SaveLineage::Detach(const std::string& container) {
    for (Lineage& lineage : lineages_) std::erase(lineage.containers, container);
}

void SaveLineage::AddState(Lineage& lineage, const std::string& fingerprint) {
    if (fingerprint.empty() || fingerprint == "?" || Contains(lineage.states, fingerprint)) return;
    lineage.states.push_back(fingerprint);
    if (lineage.states.size() > kStatesMax) lineage.states.erase(lineage.states.begin());
}

std::vector<SaveLineage::Lineage*> SaveLineage::Holders(const std::string& fingerprint) {
    std::vector<Lineage*> found;
    for (Lineage& lineage : lineages_)
        if (Contains(lineage.states, fingerprint)) found.push_back(&lineage);
    return found;
}

LineageVerdict SaveLineage::Observe(std::string_view title, std::string_view dir, const std::string& fingerprint, bool existed_before,
                                    bool cheats_configured, std::span<const LineageSibling> siblings) {
    const std::string container = Container(title, dir);
    const bool first = !Started(title);
    if (first) {
        for (const LineageSibling& sibling : siblings) {
            const std::string other = Container(title, sibling.dir);
            if (other == container || Find(other) || sibling.fingerprint == "?") continue;
            const auto holders = sibling.fingerprint.empty() ? std::vector<Lineage*>{} : Holders(sibling.fingerprint);
            if (holders.size() == 1) {
                Attach(*holders[0], other);
                continue;
            }
            Create(other, "preexisting", cheats_configured);
            AddState(lineages_.back(), sibling.fingerprint);
        }
        started_.insert(std::string(title));
    }
    Lineage* own = Find(container);
    const auto verdict = [](LineageOrigin origin, const Lineage& lineage) {
        return LineageVerdict{origin, lineage.id, lineage.unknown};
    };
    const auto fresh = [&](LineageOrigin origin, const char* name, bool unknown) {
        Create(container, name, unknown);
        AddState(lineages_.back(), fingerprint);
        return verdict(origin, lineages_.back());
    };
    if (fingerprint == "?") return own ? verdict(LineageOrigin::kForeign, *own) : fresh(LineageOrigin::kForeign, "foreign", true);
    if (fingerprint.empty()) {
        if (own) return verdict(LineageOrigin::kKnown, *own);
        return fresh(existed_before ? LineageOrigin::kPreexisting : LineageOrigin::kCreated, existed_before ? "preexisting" : "created", false);
    }
    if (own && Contains(own->states, fingerprint)) return verdict(LineageOrigin::kKnown, *own);
    const std::vector<Lineage*> holders = Holders(fingerprint);
    if (holders.size() == 1) {
        Lineage& holder = *holders[0];
        const bool moved = own != nullptr;
        if (moved) Detach(container);
        Attach(holder, container);
        return verdict(moved ? LineageOrigin::kRestored : first && existed_before ? LineageOrigin::kPreexisting : LineageOrigin::kCopy,
                       holder);
    }
    // Content no state of the container explains: edited or imported outside the game, or two progressions match it.
    if (own) Detach(container);
    if (!own && first && existed_before && holders.empty()) return fresh(LineageOrigin::kPreexisting, "preexisting", cheats_configured);
    return fresh(LineageOrigin::kForeign, "foreign", true);
}

bool SaveLineage::Record(std::string_view title, std::string_view dir, const std::string& fingerprint) {
    Lineage* lineage = Find(Container(title, dir));
    if (!lineage) return false;
    AddState(*lineage, fingerprint);
    return true;
}

std::vector<std::string> SaveLineage::Members(std::string_view title, std::string_view dir) const {
    const std::string container = Container(title, dir);
    const Lineage* lineage = Find(container);
    return lineage ? lineage->containers : std::vector<std::string>{container};
}

bool SaveLineage::Unknown(std::string_view title, std::string_view dir) const {
    const Lineage* lineage = Find(Container(title, dir));
    return lineage && lineage->unknown;
}

bool SaveLineage::Preexisting(std::string_view title, std::string_view dir) const {
    const Lineage* lineage = Find(Container(title, dir));
    return lineage && lineage->origin == "preexisting";
}

bool SaveLineage::Load() {
    lineages_.clear();
    started_.clear();
    error_.clear();
    std::error_code ec;
    if (!std::filesystem::exists(path_, ec)) return !ec;
    std::ifstream in(path_, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::optional<Json> root = in.bad() ? std::nullopt : Json::parse(text);
    const auto fail = [&](const char* why) {
        lineages_.clear();
        started_.clear();
        error_ = why;
        return false;
    };
    if (!root || !root->is_object() || (*root)["format"].as_int() != kFormat) return fail("the save lineage file is not readable");
    for (const Json& title : (*root)["started"].items()) {
        if (!title.is_string() || title.as_string().empty() || title.as_string().size() > 16) return fail("the save lineage file is malformed");
        started_.insert(title.as_string());
    }
    for (const Json& item : (*root)["lineages"].items()) {
        Lineage lineage;
        lineage.id = item["id"].as_string();
        lineage.origin = item["origin"].as_string();
        lineage.unknown = item["unknown"].as_bool();
        if (!IsHex(lineage.id, 32) || lineage.origin.empty() || item["states"].size() > kStatesMax || item["containers"].size() > 16) {
            return fail("the save lineage file is malformed");
        }
        for (const Json& state : item["states"].items()) {
            if (!state.is_string() || !IsHex(state.as_string(), 32)) return fail("the save lineage file is malformed");
            lineage.states.push_back(state.as_string());
        }
        for (const Json& container : item["containers"].items()) {
            if (!container.is_string() || container.as_string().find('/') == std::string::npos || Find(container.as_string())) {
                return fail("the save lineage file is malformed");
            }
            lineage.containers.push_back(container.as_string());
        }
        lineages_.push_back(std::move(lineage));
    }
    if (lineages_.size() > kLineagesMax * 2) return fail("the save lineage file is malformed");
    return true;
}

bool SaveLineage::Save() const {
    if (!error_.empty()) return false;
    Json root = Json::Object();
    root.set("format", kFormat);
    Json started = Json::Array();
    for (const std::string& title : started_) started.push(title);
    root.set("started", std::move(started));
    Json list = Json::Array();
    for (const Lineage& lineage : lineages_) {
        Json item = Json::Object();
        item.set("id", lineage.id);
        item.set("origin", lineage.origin);
        item.set("unknown", lineage.unknown);
        Json containers = Json::Array(), states = Json::Array();
        for (const std::string& container : lineage.containers) containers.push(container);
        for (const std::string& state : lineage.states) states.push(state);
        item.set("containers", std::move(containers));
        item.set("states", std::move(states));
        list.push(std::move(item));
    }
    root.set("lineages", std::move(list));
    const std::string text = root.dump();
    return WriteFileAtomic(path_, std::vector<uint8_t>(text.begin(), text.end()));
}

} // namespace sos
