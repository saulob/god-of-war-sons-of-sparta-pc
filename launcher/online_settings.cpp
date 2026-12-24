#include "online_settings.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <string>

#include "online/connection_test.h"
#include "online/constants.h"
#include "settings.h"
#include "sos_cheats.h"

#ifdef _WIN32
#include <cstdlib>
#endif

namespace sos {
namespace {

bool ParseBool(const std::string& value, bool fallback) {
    if (value == "1" || value == "true" || value == "on" || value == "yes") return true;
    if (value == "0" || value == "false" || value == "off" || value == "no") return false;
    return fallback;
}

const char* Env(const char* name) {
    const char* value = std::getenv(name);
    return value && *value ? value : nullptr;
}

void SetEnv(const char* name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    if (value.empty()) unsetenv(name);
    else setenv(name, value.c_str(), 1);
#endif
}

uint16_t PortOf(const std::string& text) {
    char* end = nullptr;
    const long port = std::strtol(text.c_str(), &end, 10);
    return end && !*end && port >= 1024 && port <= 65535 ? uint16_t(port) : 0;
}

std::string SettingHash(std::string_view value) {
    uint64_t hash = 0xcbf29ce484222325ull;
    for (const unsigned char c : value) hash = (hash ^ c) * 0x100000001b3ull;
    return std::to_string(hash);
}

std::array<std::string, 3> TestConfig(const OnlineConfig& config) {
    return {SettingHash(config.lobby), SettingHash(config.stun), config.upnp ? "1" : "0"};
}

}  // namespace

bool IsOnlineSetting(std::string_view key) {
    for (const std::string_view online : {kOnlineEnabledKey, kOnlineNameKey, kOnlineLobbyVisibleKey, kOnlineLobbyKey,
                                          kOnlineStunKey, kOnlineUpnpKey, kOnlineUdpPortKey, kConnectionTestPortKey,
                                          kConnectionTestResultKey, kConnectionTestConfigKey, kLeaderboardParticipationKey,
                                          kLeaderboardsNoticeKey}) {
        if (key == online) return true;
    }
    return false;
}

bool IsValidOnlineSetting(std::string_view key, std::string_view value) {
    if (key == kOnlineUdpPortKey || key == kConnectionTestPortKey) {
        if (value.empty() || value.size() > 5 || value.find_first_not_of("0123456789") != std::string_view::npos) {
            return false;
        }
        return std::atoi(std::string(value).c_str()) <= 65535;
    }
    if (key == kOnlineNameKey) {
        if (value.size() > 16) return false;
        return std::all_of(value.begin(), value.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        });
    }
    if (key == kConnectionTestResultKey) {
        online::ConnectionFacts facts;
        int64_t when = 0;
        return value.empty() || online::DecodeConnectionFacts(std::string(value), facts, when);
    }
    if (key == kOnlineEnabledKey || key == kOnlineLobbyVisibleKey || key == kOnlineUpnpKey) {
        return value == "0" || value == "1";
    }
    return true;
}

OnlineConfig EffectiveOnlineConfig(const trg::SettingsStore& settings) {
    OnlineConfig config;
    config.enabled = settings.GetBool(kOnlineEnabledKey, false);
    config.name = settings.Get(kOnlineNameKey, "Player");
    config.lobby = settings.Get(kOnlineLobbyKey, online::kDefaultServiceUrl);
    config.upnp = settings.GetBool(kOnlineUpnpKey, true);
    config.udp_port = PortOf(settings.Get(kOnlineUdpPortKey, "0"));
    config.stun = settings.Get(kOnlineStunKey, online::kDefaultStunServers);
    config.lobby_visible = settings.GetBool(kOnlineLobbyVisibleKey, false);
    if (const char* value = Env("SOS_ONLINE")) config.enabled = ParseBool(value, config.enabled);
    if (const char* value = Env("SOS_ONLINE_NAME")) config.name = value;
    if (const char* value = Env("SOS_LOBBY")) config.lobby = value;
    if (const char* value = Env("SOS_UPNP")) config.upnp = ParseBool(value, config.upnp);
    if (const char* value = Env("SOS_ONLINE_PORT")) config.udp_port = PortOf(value);
    if (const char* value = Env("SOS_STUN")) config.stun = value;
    if (config.name.size() > 16) config.name.resize(16);
    config.leaderboard_participation = settings.GetBool(kLeaderboardParticipationKey, true);
    config.leaderboard_publish = config.enabled && config.leaderboard_participation && LeaderboardsConfirmed(settings);
    return config;
}

bool LeaderboardsConfirmed(const trg::SettingsStore& settings) {
    return std::atoi(settings.Get(kLeaderboardsNoticeKey, "0").c_str()) >= kLeaderboardsNoticeVersion;
}

bool OnlinePlayRequested(const LauncherSettings& settings) { return EffectiveOnlineConfig(settings).enabled; }

bool PersistOnlineChoices(LauncherSettings& settings) {
    const Values changes = settings.Unsaved({kOnlineEnabledKey, kLeaderboardParticipationKey, kLeaderboardsNoticeKey});
    return changes.empty() || settings.SaveNow(changes);
}

bool ConfirmLeaderboards(LauncherSettings& settings) {
    const std::string version = std::to_string(kLeaderboardsNoticeVersion);
    settings.Set(kLeaderboardsNoticeKey, version);
    return settings.SaveNow({{kLeaderboardsNoticeKey, version}});
}

bool TurnCheatsOff(trg::SettingsStore& settings) {
    bool changed = false;
    for (const cheats::ToggleInfo& info : cheats::kToggles) {
        if (settings.Get(info.key, "0") != "0") {
            settings.Set(info.key, "0");
            changed = true;
        }
    }
    for (const cheats::MultiplierInfo& info : cheats::kMultipliers) {
        if (settings.Get(info.key, "1") != "1") {
            settings.Set(info.key, "1");
            changed = true;
        }
    }
    return changed;
}

const char* ConnectionTestInvalidation(const trg::SettingsStore& settings, const OnlineConfig& config) {
    online::ConnectionFacts facts;
    int64_t when = 0;
    const uint16_t saved_port = PortOf(settings.Get(kConnectionTestPortKey, "0"));
    if (!online::DecodeConnectionFacts(settings.Get(kConnectionTestResultKey, ""), facts, when)) {
        return "no valid completed result";
    }
    if (saved_port != facts.udp_port || saved_port != online::ConnectionTestPort(config.udp_port)) {
        return "UDP port changed or the probe did not bind it";
    }
    const std::string saved_config = settings.Get(kConnectionTestConfigKey, "");
    if (saved_config.empty()) {
        if (config.lobby != online::kDefaultServiceUrl || config.stun != online::kDefaultStunServers || !config.upnp) {
            return "legacy result has no record of the custom network settings";
        }
        return nullptr;
    }
    std::string_view fields(saved_config);
    const auto current = TestConfig(config);
    constexpr const char* reasons[] = {"lobby endpoint changed", "STUN servers changed", "UPnP preference changed"};
    for (size_t i = 0; i < current.size(); ++i) {
        const size_t end = fields.find(':');
        if (fields.substr(0, end) != current[i]) return reasons[i];
        if (i + 1 == current.size()) return end == fields.npos ? nullptr : "invalid test configuration";
        if (end == fields.npos) return "invalid test configuration";
        fields.remove_prefix(end + 1);
    }
    return nullptr;
}

bool ConnectionTestNeeded(const trg::SettingsStore& settings, const OnlineConfig& config, bool testing) {
    return config.enabled && (testing || ConnectionTestInvalidation(settings, config));
}

bool RecordConnectionTest(LauncherSettings& settings, const OnlineConfig& config, uint16_t port,
                          const std::string& result) {
    const auto fields = TestConfig(config);
    return settings.SaveNow({{kConnectionTestPortKey, std::to_string(port)}, {kConnectionTestResultKey, result},
                             {kConnectionTestConfigKey, fields[0] + ':' + fields[1] + ':' + fields[2]}});
}

bool ClearConnectionTest(LauncherSettings& settings) {
    return settings.SaveNow({{kConnectionTestPortKey, "0"}, {kConnectionTestResultKey, ""},
                             {kConnectionTestConfigKey, ""}});
}

void ApplyOnlineEnvironment(const OnlineConfig& config) {
    SetEnv("SOS_ONLINE", config.enabled ? "1" : "0");
    SetEnv("SOS_ONLINE_NAME", config.name);
    SetEnv("SOS_LOBBY", config.lobby);
    SetEnv("SOS_UPNP", config.upnp ? "1" : "0");
    SetEnv("SOS_ONLINE_PORT", config.udp_port ? std::to_string(config.udp_port) : "");
    SetEnv("SOS_STUN", config.stun);
}

void HandOnlineToGame(const OnlineConfig& config, bool inherits) {
    if (inherits) ApplyOnlineEnvironment(config);
}

void ClearOnlineEnvironment() {
    for (const char* name : {"SOS_ONLINE", "SOS_ONLINE_NAME", "SOS_LOBBY", "SOS_UPNP", "SOS_ONLINE_PORT", "SOS_STUN"}) {
        SetEnv(name, "");
    }
}

}  // namespace sos
