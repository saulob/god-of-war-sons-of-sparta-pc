// The Online settings shared by the launcher and the game: environment overrides, the Connection test result and the
// cheat lockout, without a window or network.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "online/connection_test.h"
#include "online_settings.h"
#include "settings.h"
#include "sos_cheats.h"

namespace fs = std::filesystem;
using namespace sos;

namespace {

int g_failures = 0;

#define CHECK(cond)                                             \
    do {                                                        \
        if (!(cond)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
            ++g_failures;                                       \
        }                                                       \
    } while (0)

void SetEnv(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

std::string Ini(const fs::path& file, const std::string& key) {
    std::ifstream in(file, std::ios::binary);
    std::string line;
    std::string found;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line[first] == '#') continue;
        const size_t equals = line.find('=', first);
        if (equals == std::string::npos) continue;
        std::string name = line.substr(first, equals - first);
        while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.pop_back();
        if (name != key) continue;
        size_t value = equals + 1;
        while (value < line.size() && (line[value] == ' ' || line[value] == '\t')) ++value;
        found = line.substr(value);
    }
    return found;
}

int CountIni(const fs::path& file, const std::string& key) {
    std::ifstream in(file, std::ios::binary);
    std::string line;
    int count = 0;
    while (std::getline(in, line)) {
        const size_t first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line[first] == '#') continue;
        const size_t equals = line.find('=', first);
        if (equals == std::string::npos) continue;
        std::string name = line.substr(first, equals - first);
        while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.pop_back();
        if (name == key) ++count;
    }
    return count;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    SetEnv("SOS_ONLINE", nullptr);
    SetEnv("SOS_ONLINE_NAME", nullptr);
    SetEnv("SOS_LOBBY", nullptr);
    SetEnv("SOS_ONLINE_PORT", nullptr);
    SetEnv("SOS_UPNP", nullptr);
    SetEnv("SOS_STUN", nullptr);
    const fs::path file = argv[1];
    const std::string result = "1:110010000:7203:-1:1762900000:";
    if (argc == 3) {
        LauncherSettings restarted(file);
        CHECK(Ini(file, kConnectionTestResultKey) == result);
        CHECK(restarted.Get(kConnectionTestResultKey, "") == result);
        CHECK(!OnlinePlayRequested(restarted));
        restarted.Set(kOnlineEnabledKey, "1");
        CHECK(!ConnectionTestNeeded(restarted, EffectiveOnlineConfig(restarted), false));
        std::printf("online settings process restart: %d failures\n", g_failures);
        return g_failures ? 1 : 0;
    }

    {
        std::ofstream out(file);
        out << "online_enabled = 0\nonline_name = Player\nonline_enabled = 1\ncheat_god_mode = 0\n"
               "cheat_damage_multiplier = 1\n";
    }
    LauncherSettings settings(file);
    CHECK(!OnlinePlayRequested(settings));
    CHECK(!OnlinePlayRequested(LauncherSettings(file.string() + ".missing")));
    settings.Set(kOnlineEnabledKey, "1");
    settings.Set(kOnlineNameKey, "Saulo");
    settings.Set(kOnlineLobbyVisibleKey, "1");
    settings.Set(kOnlineUdpPortKey, "7203");
    CHECK(OnlinePlayRequested(settings));
    const OnlineConfig config = EffectiveOnlineConfig(settings);
    CHECK(config.enabled && config.name == "Saulo" && config.udp_port == 7203 && config.lobby_visible);
    CHECK(ConnectionTestNeeded(settings, config, false));
    const online::ConnectionFacts facts = [] {
        online::ConnectionFacts f;
        f.lobby_ok = true;
        f.udp_ok = true;
        f.udp_port = 7203;
        return f;
    }();
    CHECK(result == online::EncodeConnectionFacts(facts, 1762900000));
    CHECK(RecordConnectionTest(settings, config, 7203, result));
    CHECK(!ConnectionTestNeeded(settings, config, false));
    CHECK(ConnectionTestNeeded(settings, config, true));
    CHECK(Ini(file, kConnectionTestResultKey) == result);
    CHECK(Ini(file, kConnectionTestPortKey) == "7203");
    CHECK(Ini(file, kOnlineNameKey) == "Player");
    LauncherSettings reopened(file);
    CHECK(!OnlinePlayRequested(reopened));
    CHECK(reopened.Get(kConnectionTestResultKey, "") == result);
    settings.Set(kOnlineEnabledKey, "0");
    CHECK(!ConnectionTestNeeded(settings, EffectiveOnlineConfig(settings), false));
    CHECK(settings.Get(kConnectionTestResultKey, "") == result);
    settings.Set(kOnlineEnabledKey, "1");
    CHECK(!ConnectionTestNeeded(settings, EffectiveOnlineConfig(settings), false));
    auto changed = config;
    changed.udp_port = 7204;
    CHECK(ConnectionTestNeeded(settings, changed, false));
    changed = config;
    changed.lobby = "wss://example.invalid/lobby";
    CHECK(std::string(ConnectionTestInvalidation(settings, changed)) == "lobby endpoint changed");
    changed = config;
    changed.stun += ",stun.example.invalid";
    CHECK(std::string(ConnectionTestInvalidation(settings, changed)) == "STUN servers changed");
    changed = config;
    changed.upnp = !config.upnp;
    CHECK(std::string(ConnectionTestInvalidation(settings, changed)) == "UPnP preference changed");
    changed = config;
    changed.name = "Different";
    changed.lobby_visible = !config.lobby_visible;
    CHECK(!ConnectionTestNeeded(settings, changed, false));
    CHECK(settings.Save());
    CHECK(CountIni(file, kOnlineEnabledKey) == 1);
    CHECK(Ini(file, kOnlineEnabledKey) == "1");
    CHECK(Ini(file, kOnlineNameKey) == "Saulo");
    CHECK(Ini(file, kOnlineUdpPortKey) == "7203");

    settings.Set(cheats::kToggles[0].key, "1");
    settings.Set(cheats::kMultipliers[0].key, "10");
    CHECK(TurnCheatsOff(settings));
    CHECK(settings.Get(cheats::kToggles[0].key, "1") == "0");
    CHECK(settings.Get(cheats::kMultipliers[0].key, "1") == "1");
    CHECK(settings.Save());
    CHECK(Ini(file, cheats::kToggles[0].key) == "0");
    CHECK(Ini(file, cheats::kMultipliers[0].key) == "1");

    SetEnv("SOS_ONLINE", "0");
    CHECK(!OnlinePlayRequested(settings));
    CHECK(!EffectiveOnlineConfig(settings).enabled);
    SetEnv("SOS_ONLINE", "1");
    SetEnv("SOS_ONLINE_NAME", "EnvName");
    SetEnv("SOS_ONLINE_PORT", "7210");
    CHECK(OnlinePlayRequested(settings));
    CHECK(EffectiveOnlineConfig(settings).name == "EnvName" && EffectiveOnlineConfig(settings).udp_port == 7210);
    ApplyOnlineEnvironment(EffectiveOnlineConfig(settings));
    CHECK(std::string(std::getenv("SOS_ONLINE")) == "1");
    CHECK(std::string(std::getenv("SOS_ONLINE_NAME")) == "EnvName");
    CHECK(std::string(std::getenv("SOS_ONLINE_PORT")) == "7210");

    CHECK(ConnectionTestNeeded(settings, EffectiveOnlineConfig(settings), false));
    ClearOnlineEnvironment();
    CHECK(!OnlinePlayRequested(LauncherSettings(file)));
    std::printf("%s (%d failures)\n", g_failures ? "FAILED" : "online settings tests OK", g_failures);
    return g_failures ? 1 : 0;
}
