// The Online page's settings in sons_of_sparta.ini, read the same way by the launcher and the game.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "settings.h"

namespace trg {
class SettingsStore;
}

namespace sos {

inline constexpr char kConnectionTestPortKey[] = "online_connection_test_port";
inline constexpr char kConnectionTestResultKey[] = "online_connection_test_result";
inline constexpr char kConnectionTestConfigKey[] = "online_connection_test_config";

struct OnlineConfig {
    bool enabled = false;
    std::string lobby;
    std::string name = "Player";
    bool upnp = true;
    uint16_t udp_port = 0;
    std::string stun;
    bool lobby_visible = false;
    bool leaderboard_participation = true;
    // Online Play on, the Leaderboards notice confirmed and Participation on: new results may be published.
    bool leaderboard_publish = false;
};

bool LeaderboardsConfirmed(const trg::SettingsStore& settings);

bool IsOnlineSetting(std::string_view key);
bool IsValidOnlineSetting(std::string_view key, std::string_view value);

// The saved values with the SOS_* environment overrides applied.
OnlineConfig EffectiveOnlineConfig(const trg::SettingsStore& settings);

bool OnlinePlayRequested(const LauncherSettings& settings);
// Writes Online Play, Leaderboard Participation and the accepted notice when they differ from the file; false when the
// write failed (the values then stay pending and apply to this session only).
bool PersistOnlineChoices(LauncherSettings& settings);
// The player confirmed the Leaderboards notice: its version is written at once.
bool ConfirmLeaderboards(LauncherSettings& settings);
// Puts every persisted cheat back to its disabled value.
bool TurnCheatsOff(trg::SettingsStore& settings);

const char* ConnectionTestInvalidation(const trg::SettingsStore& settings, const OnlineConfig& config);
bool ConnectionTestNeeded(const trg::SettingsStore& settings, const OnlineConfig& config, bool testing);
bool RecordConnectionTest(LauncherSettings& settings, const OnlineConfig& config, uint16_t port,
                          const std::string& result);
bool ClearConnectionTest(LauncherSettings& settings);

// The same effective values, in the process environment the game inherits.
void ApplyOnlineEnvironment(const OnlineConfig& config);
// Android's launcher process outlives the game and is not its parent: the game reads the saved settings, and a value set
// here would only lock the next Online page.
#ifdef __ANDROID__
inline constexpr bool kGameInheritsEnvironment = false;
#else
inline constexpr bool kGameInheritsEnvironment = true;
#endif
void HandOnlineToGame(const OnlineConfig& config, bool inherits = kGameInheritsEnvironment);
void ClearOnlineEnvironment();

}  // namespace sos
