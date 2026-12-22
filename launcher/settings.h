// The launcher's view of user\sons_of_sparta.ini, the file the video core reads at start.
// The video core reads it the same way (gpu/shim/dcp_settings.cpp); booleans are written as 1/0.
#pragma once

#include <filesystem>
#include <initializer_list>
#include <map>
#include <span>
#include <string>
#include <string_view>

#include "controller_prompts.h"
#include "game_profile.h"
#include "sos_hermes_unlock.h"
#include "sos_pit_unlock.h"
#include "trg/settings.h"

namespace sos {

inline constexpr char kShowLauncherKey[] = "show_launcher";
inline constexpr char kControllerPromptsKey[] = SOS_PROMPTS_KEY;
inline constexpr char kPromptsAutomatic[] = SOS_PROMPTS_AUTOMATIC_KEY;
inline constexpr char kPromptsPlayStation[] = SOS_PROMPTS_PLAYSTATION_KEY;
inline constexpr char kPromptsXbox[] = SOS_PROMPTS_XBOX_KEY;
inline constexpr char kDefaultControllerPrompts[] = SOS_PROMPTS_DEFAULT_KEY;
inline constexpr char kDisplayModeKey[] = "display_mode";
inline constexpr char kWindowWidthKey[] = "window_width";
inline constexpr char kWindowHeightKey[] = "window_height";
inline constexpr char kMonitorKey[] = "monitor";
inline constexpr char kVSyncKey[] = "vsync";
// Quad Rendering (Android): the Vulkan route for quad lists; default and tessellation are the same route.
inline constexpr char kQuadListRouteKey[] = "quad_list_route";
inline constexpr char kPresentationKey[] = "presentation";
inline constexpr char kUpscaleKey[] = "fsr1";
inline constexpr char kSharpenKey[] = "rcas";
inline constexpr char kSharpenStrengthKey[] = "rcas_strength";
inline constexpr char kRenderResolutionKey[] = "render_resolution";
inline constexpr char kNativeResolution[] = "native";
inline constexpr char kAspectRatioKey[] = "aspect_ratio";
inline constexpr char kDefaultAspectRatio[] = "16:9";
inline constexpr char kGraphicsCardKey[] = "graphics_card";
inline constexpr char kAntiAliasingKey[] = "smaa";
inline constexpr char kAnisotropyKey[] = "anisotropy";
// New frames a second (30, 60, 90, 120, 144, 165, 240; 0 is Unlimited): 30 shows every second flip, above 60 the guest
// vblank is raised (gpu/shim/dcp_frame_pacing.h).
inline constexpr char kFrameRateKey[] = "frame_rate";
inline constexpr char kShowFpsTitleKey[] = "show_fps_title";
inline constexpr char kShowResolutionTitleKey[] = "show_resolution_title";
inline constexpr char kShowFrameCounterKey[] = "show_fps";
// Cuts the startup video; the title screen follows. Read when the game starts.
inline constexpr char kSkipIntroKey[] = "skip_intro";
// Offers the game's original Hermes Mode without its campaign or cheat-code unlock. Read when the game starts.
inline constexpr char kUnlockHermesModeKey[] = SOS_HERMES_UNLOCK_KEY;
// Shows the game's own The Pit entry in the title menu. Read when the game starts.
inline constexpr char kUnlockThePitKey[] = SOS_PIT_UNLOCK_KEY;
inline constexpr char kRevealFullMapKey[] = "reveal_full_map";
inline constexpr char kSkipDialogueKey[] = "skip_dialogue";
// Keeps the run log of normal sessions; crash logs are kept whatever it says.
inline constexpr char kDetailedLoggingKey[] = "detailed_logging";
// The port's own language: system, english or brazilian_portuguese (localization/ui_text.h).
inline constexpr char kLauncherLanguageKey[] = "launcher_language";
// Windows, on: Play starts the game as a separate process that overlay programs can attach to (game_process.h).
inline constexpr char kAllowOverlayProgramsKey[] = "allow_overlay_programs";
// Online play: Off by default. The game reads the same keys (src/runtime_online.cpp).
inline constexpr char kOnlineEnabledKey[] = "online_enabled";
inline constexpr char kOnlineNameKey[] = "online_name";
inline constexpr char kOnlineLobbyVisibleKey[] = "online_lobby_visible";
inline constexpr char kOnlineLobbyKey[] = "online_lobby";
inline constexpr char kOnlineStunKey[] = "online_stun";
inline constexpr char kOnlineUpnpKey[] = "online_upnp";
inline constexpr char kOnlineUdpPortKey[] = "online_udp_port";
// Leaderboards (docs/ONLINE.md): Participation is On by default; the notice version confirmed, 0 when never confirmed.
inline constexpr char kLeaderboardParticipationKey[] = "leaderboard_participation";
inline constexpr char kLeaderboardsNoticeKey[] = "leaderboards_notice";
// Online Play, Leaderboard Participation and the accepted Leaderboards notice: saved the moment they change, never reset
// by Reset to defaults.
inline constexpr std::string_view kOnlineChoiceKeys[] = {kOnlineEnabledKey, kLeaderboardParticipationKey, kLeaderboardsNoticeKey};
inline bool IsOnlineChoice(std::string_view key) {
    for (const std::string_view choice : kOnlineChoiceKeys) {
        if (key == choice) return true;
    }
    return false;
}
inline constexpr int kLeaderboardsNoticeVersion = 1;
// Trophy notifications in the game (src/trophies/trophy_notice.h).
inline constexpr char kTrophyNotificationsKey[] = "trophy_notifications";
inline constexpr char kTrophyNotificationPositionKey[] = "trophy_notification_position";
inline constexpr char kTrophyNotificationDurationKey[] = "trophy_notification_duration";
inline constexpr char kTrophyNotificationSizeKey[] = "trophy_notification_size";
inline constexpr char kTrophyNotificationSoundKey[] = "trophy_notification_sound";
inline constexpr char kTrophyNotificationVolumeKey[] = "trophy_notification_volume";
inline constexpr char kLauncherXKey[] = "launcher_x";
inline constexpr char kLauncherYKey[] = "launcher_y";
inline constexpr char kLauncherWidthKey[] = "launcher_width";
inline constexpr char kLauncherHeightKey[] = "launcher_height";
inline constexpr char kLauncherMaximizedKey[] = "launcher_maximized";
inline constexpr char kLauncherFullscreenKey[] = "launcher_fullscreen";

inline constexpr int kDefaultWindowWidth = 1920;
inline constexpr int kDefaultWindowHeight = 1080;

struct PresentationChoice {
    std::string_view key;
    std::string_view name;
};

// How the rendered frame fits the window or display, in launcher order; the first is the default.
inline constexpr PresentationChoice kPresentationChoices[] = {
    {"letterbox", "Letterbox"},
    {"stretch", "Stretch"},
};
inline constexpr char kDefaultPresentation[] = "letterbox";

using Values = std::map<std::string, std::string, std::less<>>;

struct ManagedSetting {
    std::string_view key;
    std::string_view default_value;
};

// Every setting the launcher stores, with the value the game uses when the file does not set it.
std::span<const ManagedSetting> ManagedSettings();

// The launcher window's own placement, kept apart from the game's window settings and from Reset.
bool IsLauncherPlacementSetting(std::string_view key);

// False for a value the game would not accept for the key (it uses the default then, and so does the launcher).
bool IsValidSetting(std::string_view key, std::string_view value);

std::string FrameRateLabel(int fps);

// Pending launcher edits over the saved values. Nothing is written until Save() or SaveNow(); lines of the file
// the launcher does not manage (other keys, comments) are kept as they are.
class LauncherSettings final : public trg::SettingsStore {
public:
    explicit LauncherSettings(std::filesystem::path file);

    std::string Get(std::string_view key, std::string_view def = {}) const override;
    void Set(std::string_view key, std::string value) override;
    bool Has(std::string_view key) const { return pending_.find(key) != pending_.end(); }
    bool Save() override;
    void ResetToDefaults() override;

    // Writes some settings now and leaves the other pending edits pending.
    bool SaveNow(const Values& values);
    // The pending values of `keys` that differ from the file.
    Values Unsaved(std::initializer_list<std::string_view> keys) const;

    const std::filesystem::path& file() const { return file_; }

private:
    bool WriteFile(const Values& changes);

    std::filesystem::path file_;
    Values saved_;
    Values pending_;
};

// The launcher opens when the game files are not ready, or when the setting is On or Shift is held, unless it was
// skipped once. A game that is not ready always shows it: it is where the files are installed.
bool LauncherWanted(bool game_ready, bool show_setting, bool shift_held, bool skip_once);

// The "Settings:" lines of the run log (sos_log_settings_summary).
std::string SettingsSummary(const LauncherSettings& settings, const GameBuild* build);

// The settings file of a user folder: the one the video core reads.
std::filesystem::path SettingsPath(const std::filesystem::path& user_dir);

} // namespace sos
