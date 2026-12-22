#include "settings.h"
#include "online_settings.h"
#include "save_integrity.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <initializer_list>
#include <system_error>
#include <utility>
#include <vector>

#include "game_files.h"
#include "game_process.h"
#include "localization/ui_text.h"
#include "sos_cheats.h"
#include "sos_keys.h"
#include "sos_launcher.h"
#include "sos_resolution.h"
#include "trophies/trophy_notice.h"
#include "utf8.h"

#ifndef SOS_PORT_VERSION
#define SOS_PORT_VERSION "unknown"
#endif

namespace sos {
namespace {

constexpr ManagedSetting kBaseSettings[] = {
    {kShowLauncherKey, "1"},
    {kControllerPromptsKey, kDefaultControllerPrompts},
    {kDisplayModeKey, "windowed"},
    {kWindowWidthKey, "1920"},
    {kWindowHeightKey, "1080"},
    {kMonitorKey, "1"},
    {kVSyncKey, "1"},
    {kQuadListRouteKey, "default"},
    {kPresentationKey, kDefaultPresentation},
    {kUpscaleKey, "0"},
    {kSharpenKey, "1"},
    {kSharpenStrengthKey, "75"},
    {kRenderResolutionKey, kNativeResolution},
    {kAspectRatioKey, kDefaultAspectRatio},
    {kGraphicsCardKey, ""},
    {kAntiAliasingKey, "0"},
    {kAnisotropyKey, "0"},
    {kFrameRateKey, "60"},
    {kShowFpsTitleKey, "0"},
    {kShowResolutionTitleKey, "0"},
    {kShowFrameCounterKey, "0"},
    {kSkipIntroKey, "0"},
    {kUnlockHermesModeKey, "0"},
    {kUnlockThePitKey, "0"},
    {kRevealFullMapKey, "0"},
    {kSkipDialogueKey, "0"},
    {cheats::kToggles[0].key, "0"},
    {cheats::kToggles[1].key, "0"},
    {cheats::kToggles[2].key, "0"},
    {cheats::kToggles[3].key, "0"},
    {cheats::kToggles[4].key, "0"},
    {cheats::kMultipliers[0].key, "1"},
    {cheats::kMultipliers[1].key, "1"},
    {cheats::kMultipliers[2].key, "1"},
    {kDetailedLoggingKey, "1"},
    {kLauncherLanguageKey, kUiLanguageDefault},
    {kAllowOverlayProgramsKey, "0"},
    {kOnlineEnabledKey, "0"},
    {kOnlineNameKey, "Player"},
    {kOnlineLobbyVisibleKey, "0"},
    {kOnlineLobbyKey, "wss://sons-of-sparta-bug-report.saulobenigno.workers.dev/lobby"},
    {kOnlineStunKey, "stun.cloudflare.com:3478,stun.l.google.com:19302"},
    {kOnlineUpnpKey, "1"},
    {kOnlineUdpPortKey, "0"},
    {kConnectionTestPortKey, "0"},
    {kConnectionTestResultKey, ""},
    {kConnectionTestConfigKey, ""},
    {kLeaderboardParticipationKey, "1"},
    {kLeaderboardsNoticeKey, "0"},
    {kTrophyNotificationsKey, "1"},
    {kTrophyNotificationPositionKey, "top_right"},
    {kTrophyNotificationDurationKey, "5"},
    {kTrophyNotificationSizeKey, "100"},
    {kTrophyNotificationSoundKey, "1"},
    {kTrophyNotificationVolumeKey, "70"},
    {kLauncherXKey, ""},
    {kLauncherYKey, ""},
    {kLauncherWidthKey, ""},
    {kLauncherHeightKey, ""},
    {kLauncherMaximizedKey, "0"},
    {kLauncherFullscreenKey, "0"},
};

static_assert(std::string_view(kTrophyNotificationsKey) == trophies::notice::kEnabledKey &&
              std::string_view(kTrophyNotificationPositionKey) == trophies::notice::kPositionKey &&
              std::string_view(kTrophyNotificationDurationKey) == trophies::notice::kDurationKey &&
              std::string_view(kTrophyNotificationSizeKey) == trophies::notice::kSizeKey &&
              std::string_view(kTrophyNotificationSoundKey) == trophies::notice::kSoundKey &&
              std::string_view(kTrophyNotificationVolumeKey) == trophies::notice::kVolumeKey);

constexpr std::string_view kPlacementKeys[] = {kLauncherXKey,         kLauncherYKey,         kLauncherWidthKey,
                                                kLauncherHeightKey,    kLauncherMaximizedKey, kLauncherFullscreenKey};

constexpr char kFileHeader[] =
    "# God of War: Sons of Sparta user settings (written by the launcher; F11 saves the display mode).\n"
    "# Remove a line to use the default.\n";

} // namespace

std::span<const ManagedSetting> ManagedSettings() {
    static const std::vector<ManagedSetting> settings = [] {
        static std::deque<std::string> default_names;
        std::vector<ManagedSetting> all(std::begin(kBaseSettings), std::end(kBaseSettings));
        for (const SosKeyInfo& action : sos_key_actions) {
            char name[32];
            default_names.emplace_back(sos_key_name(action.default_scancode, name, sizeof(name)));
            all.push_back({action.ini_key, default_names.back()});
        }
        all.push_back({SOS_SKIP_DIALOGUE_BUTTON_KEY, SOS_SKIP_DIALOGUE_BUTTON_DEFAULT});
        all.push_back({SOS_ONLINE_CHORD_KEY, sos_online_chords[0].name});
        return all;
    }();
    return settings;
}

bool IsValidSetting(std::string_view key, std::string_view value) {
    if (key == kConnectionTestPortKey || key == kConnectionTestResultKey) return IsValidOnlineSetting(key, value);
    const auto one_of = [&](std::initializer_list<std::string_view> values) {
        return std::find(values.begin(), values.end(), value) != values.end();
    };
    if (key == SOS_SKIP_DIALOGUE_BUTTON_KEY) {
        return sos_pad_button_from_name(std::string(value).c_str()) >= 0;
    }
    if (key == SOS_ONLINE_CHORD_KEY) {
        return sos_online_chord_from_name(std::string(value).c_str()) >= 0;
    }
    if (std::any_of(std::begin(sos_key_actions), std::end(sos_key_actions),
                    [&](const SosKeyInfo& action) { return key == action.ini_key; })) {
        return sos_key_from_name(std::string(value).c_str()) != 0;
    }
    if (trophies::notice::IsSettingKey(key)) {
        return trophies::notice::IsValidSetting(key, value);
    }
    if (key == kOnlineNameKey) {
        if (value.size() > 16) return false;
        return std::all_of(value.begin(), value.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        });
    }
    if (key == kOnlineUdpPortKey) {
        char* end = nullptr;
        const long port = std::strtol(std::string(value).c_str(), &end, 10);
        return end && !*end && port >= 0 && port <= 65535;
    }
    if (key == kOnlineEnabledKey || key == kOnlineLobbyVisibleKey || key == kOnlineUpnpKey || key == kLeaderboardParticipationKey) {
        return one_of({"0", "1"});
    }
    if (key == kLeaderboardsNoticeKey) {
        return !value.empty() && value.size() <= 3 && value.find_first_not_of("0123456789") == std::string_view::npos;
    }
    if (key == kControllerPromptsKey) {
        return sos_prompt_style_parse(std::string(value).c_str(), nullptr) != 0;
    }
    if (key == kLauncherLanguageKey) {
        return one_of({kUiLanguageSystem, kUiLanguageEnglish, kUiLanguagePortugueseBrazil});
    }
    if (key == kDisplayModeKey) {
        return one_of({"windowed", "borderless"});
    }
    if (key == kQuadListRouteKey) {
        return one_of({"default", "tessellation", "geometry", "triangles"});
    }
    if (key == kRenderResolutionKey) {
        return std::any_of(std::begin(sos_resolutions), std::end(sos_resolutions),
                           [&](const SosResolution& resolution) { return value == resolution.key; });
    }
    if (key == kAspectRatioKey) {
        return value == SOS_ASPECT_AUTO_KEY || std::any_of(std::begin(sos_aspect_ratios), std::end(sos_aspect_ratios),
                           [&](const SosAspectRatio& aspect) { return value == aspect.key; });
    }
    if (key == kAnisotropyKey) {
        return one_of({"0", "2", "4", "8", "16"});
    }
    if (key == kFrameRateKey) {
        return one_of({"30", "60", "90", "120", "144", "165", "240", "0"});
    }
    for (const cheats::MultiplierInfo& info : cheats::kMultipliers) {
        if (key == info.key) {
            return std::any_of(info.choices.begin(), info.choices.end(),
                               [&](const cheats::Choice& choice) { return value == choice.saved; });
        }
    }
    for (const cheats::ToggleInfo& info : cheats::kToggles) {
        if (key == info.key) {
            return one_of({"0", "1"});
        }
    }
    if (key == kPresentationKey) {
        return std::any_of(std::begin(kPresentationChoices), std::end(kPresentationChoices),
                           [&](const PresentationChoice& choice) { return value == choice.key; });
    }
    return true;
}

bool IsLauncherPlacementSetting(std::string_view key) {
    for (const std::string_view placement_key : kPlacementKeys) {
        if (placement_key == key) {
            return true;
        }
    }
    return false;
}

LauncherSettings::LauncherSettings(std::filesystem::path file) : file_(std::move(file)) {
    true_value = "1";
    false_value = "0";
    const trg::TextFileSettings stored(Utf8(file_));
    for (const ManagedSetting& setting : ManagedSettings()) {
        if (stored.Has(setting.key)) {
            saved_[std::string(setting.key)] = stored.Get(setting.key);
        }
    }
    pending_ = saved_;
}

std::string LauncherSettings::Get(std::string_view key, std::string_view def) const {
    const auto it = pending_.find(key);
    if (it == pending_.end() || it->second.empty() || !IsValidSetting(key, it->second)) {
        return std::string(def);
    }
    return it->second;
}

void LauncherSettings::Set(std::string_view key, std::string value) {
    pending_[std::string(key)] = std::move(value);
}

bool LauncherSettings::Save() {
    Values changes;
    for (const auto& [key, value] : pending_) {
        const auto saved = saved_.find(key);
        if (saved == saved_.end() || saved->second != value) {
            changes.emplace(key, value);
        }
    }
    if (changes.empty()) {
        return true;
    }
    if (!WriteFile(changes)) {
        return false;
    }
    for (const auto& [key, value] : changes) {
        saved_[key] = value;
    }
    return true;
}

Values LauncherSettings::Unsaved(std::initializer_list<std::string_view> keys) const {
    Values changes;
    for (const std::string_view key : keys) {
        const auto pending = pending_.find(key);
        if (pending == pending_.end()) continue;
        const auto saved = saved_.find(key);
        if (saved == saved_.end() || saved->second != pending->second) changes.emplace(pending->first, pending->second);
    }
    return changes;
}

bool LauncherSettings::SaveNow(const Values& values) {
    if (!WriteFile(values)) {
        return false;
    }
    for (const auto& [key, value] : values) {
        saved_[key] = value;
        pending_[key] = value;
    }
    return true;
}

void LauncherSettings::ResetToDefaults() {
    for (const ManagedSetting& setting : ManagedSettings()) {
        if (!IsLauncherPlacementSetting(setting.key) && setting.key != kConnectionTestPortKey &&
            setting.key != kConnectionTestResultKey && setting.key != kConnectionTestConfigKey &&
            !IsOnlineChoice(setting.key)) {
            pending_[std::string(setting.key)] = std::string(setting.default_value);
        }
    }
}

bool LauncherSettings::WriteFile(const Values& changes) {
    std::error_code ec;
    std::filesystem::create_directories(file_.parent_path(), ec);
    std::vector<std::string> lines;
    if (std::filesystem::exists(file_, ec)) {
        std::ifstream in(file_, std::ios::binary);
        if (!in) return false;
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(std::move(line));
        }
    } else {
        std::string header(kFileHeader);
        while (!header.empty()) {
            const size_t end = header.find('\n');
            lines.push_back(header.substr(0, end));
            if (end == std::string::npos) break;
            header.erase(0, end + 1);
        }
    }
    const auto key_of = [](const std::string& line) -> std::string {
        const size_t first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line[first] == '#') return {};
        const size_t equals = line.find('=', first);
        if (equals == std::string::npos) return {};
        size_t end = equals;
        while (end > first && (line[end - 1] == ' ' || line[end - 1] == '\t')) --end;
        return line.substr(first, end - first);
    };
    std::map<std::string, size_t> last;
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string key = key_of(lines[i]);
        if (!key.empty()) last[key] = i;
    }
    std::vector<bool> drop(lines.size(), false);
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string key = key_of(lines[i]);
        if (!key.empty() && last[key] != i) drop[i] = true;
    }
    for (const auto& [key, value] : changes) {
        const auto it = last.find(key);
        if (it == last.end()) {
            lines.push_back(key + " = " + value);
            last[key] = lines.size() - 1;
            drop.push_back(false);
        } else {
            lines[it->second] = key + " = " + value;
        }
    }
    std::string text;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (drop[i]) continue;
        text += lines[i];
        text += '\n';
    }
    return WriteFileAtomic(file_, std::vector<uint8_t>(text.begin(), text.end()));
}

std::string FrameRateLabel(int fps) {
    if (fps == 0) {
        return "Unlimited";
    }
    if (fps == 60) {
        return "60 FPS (Original)";
    }
    return std::to_string(fps) + " FPS";
}

bool LauncherWanted(bool game_ready, bool show_setting, bool shift_held, bool skip_once) {
    if (!game_ready) {
        return true;
    }
    return !skip_once && (shift_held || show_setting);
}

std::filesystem::path SettingsPath(const std::filesystem::path& user_dir) {
    return user_dir / "sons_of_sparta.ini";
}

namespace {

const char* OnOff(bool on) { return on ? "on" : "off"; }

#ifdef _WIN32
constexpr char kPlatform[] = "Windows x64";
#elif defined(__ANDROID__) && defined(__aarch64__)
constexpr char kPlatform[] = "Android ARM64";
#elif defined(__ANDROID__)
constexpr char kPlatform[] = "Android x86-64";
#else
constexpr char kPlatform[] = "Linux x86-64";
#endif

} // namespace

std::string SettingsSummary(const LauncherSettings& settings, const GameBuild* build) {
    std::string out;
    const auto line = [&out](const std::string& text) { out += "Settings: " + text + "\n"; };
    line(std::string("God of War: Sons of Sparta PC v" SOS_PORT_VERSION ", ") + kPlatform + ", game build " +
         (build ? build->label : "not a supported build"));

    const std::string mode = settings.Get(kDisplayModeKey, "windowed");
    line(std::string("Window ") + (mode == "borderless" ? "Borderless Fullscreen" : "Windowed") + ", frame rate " +
         FrameRateLabel(std::atoi(settings.Get(kFrameRateKey, "60").c_str())) + ", frame counter " +
         OnOff(settings.GetBool(kShowFrameCounterKey, false)) + ", frame rate in title " +
         OnOff(settings.GetBool(kShowFpsTitleKey, false)) + ", render resolution in title " +
         OnOff(settings.GetBool(kShowResolutionTitleKey, false)));

    int prompts = SOS_PROMPTS_AUTOMATIC;
    sos_prompt_style_parse(settings.Get(kControllerPromptsKey, kDefaultControllerPrompts).c_str(), &prompts);
    line(std::string("Controller prompts ") + sos_prompt_style_label(prompts));
    line(std::string("Skip Intro ") + OnOff(settings.GetBool(kSkipIntroKey, false)));
    line(std::string("Skip Dialogue ") + OnOff(settings.GetBool(kSkipDialogueKey, false)));
    line(std::string("Reveal Full Map ") + OnOff(settings.GetBool(kRevealFullMapKey, false)));
    line(std::string("Unlock Hermes Mode ") + OnOff(settings.GetBool(kUnlockHermesModeKey, false)));
    line(std::string("Unlock The Pit Early ") + OnOff(settings.GetBool(kUnlockThePitKey, false)));
    line(std::string("Overlay programs ") +
         (kSeparateGameProcessAvailable ? OnOff(settings.GetBool(kAllowOverlayProgramsKey, false)) : "unsupported"));
    line(std::string("Online play ") + OnOff(settings.GetBool(kOnlineEnabledKey, false)) + ", online name " +
         settings.Get(kOnlineNameKey, "Player") + ", lobby listing " + OnOff(settings.GetBool(kOnlineLobbyVisibleKey, false)));
    return out;
}

} // namespace sos

extern "C" int sos_detailed_logging(const char* settings_file) {
    using namespace sos;
    if (!settings_file || !*settings_file) {
        return 1;
    }
    const LauncherSettings settings(PathFromUtf8(settings_file));
    return settings.GetBool(kDetailedLoggingKey, true) ? 1 : 0;
}

extern "C" int sos_reveal_full_map_from_file(const char* settings_file) {
    using namespace sos;
    if (!settings_file || !*settings_file) {
        return 0;
    }
    const LauncherSettings settings(PathFromUtf8(settings_file));
    return settings.GetBool(kRevealFullMapKey, false) ? 1 : 0;
}

extern "C" int sos_skip_dialogue_from_file(const char* settings_file) {
    using namespace sos;
    if (!settings_file || !*settings_file) return 0;
    return LauncherSettings(PathFromUtf8(settings_file)).GetBool(kSkipDialogueKey, false);
}

extern "C" void sos_log_settings_summary(const char* settings_file, const char* image_dir) {
    using namespace sos;
    const LauncherSettings settings(PathFromUtf8(settings_file ? settings_file : ""));
    std::fputs(SettingsSummary(settings, BuildOfImageDir(image_dir)).c_str(), stdout);
}
