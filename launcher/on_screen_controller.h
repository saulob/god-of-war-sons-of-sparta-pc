// Android's On-screen Controller and Show Settings Button on the launcher, stored where the game screen reads them:
// `mode` and `settings_button` in its touch/controls.properties (TouchSettings.java).
#ifndef SOS_ON_SCREEN_CONTROLLER_H
#define SOS_ON_SCREEN_CONTROLLER_H

#include <filesystem>
#include <optional>
#include <system_error>

#include <trg/launcher.h>
#include <trg/settings.h>

#include "utf8.h"

namespace sos {

inline constexpr char kOnScreenControllerName[] = "On-screen Controller";
inline constexpr char kOnScreenControllerHelp[] =
    "Show virtual controls during gameplay, even when a physical controller is connected.";
inline constexpr char kOnScreenControllerNotSaved[] = "The On-screen Controller setting could not be saved.";
inline constexpr char kSettingsButtonName[] = "Show Settings Button";
inline constexpr char kSettingsButtonHelp[] =
    "The button at the top of the game screen that opens the game menu. When Off, the Android Back gesture or button opens it.";
inline constexpr char kSettingsButtonNotSaved[] = "The Show Settings Button setting could not be saved.";

// user_dir is <files>/game/user; the game screen keeps <files>/touch/controls.properties.
inline std::filesystem::path OnScreenControllerFile(const std::filesystem::path& user_dir) {
    return user_dir.parent_path().parent_path() / "touch" / "controls.properties";
}

inline bool OnScreenControllerOn(const trg::SettingsStore& touch) { return touch.Get("mode") != "off"; }

inline bool SettingsButtonOn(const trg::SettingsStore& touch) { return touch.Get("settings_button") != "off"; }

inline void TouchSwitchRow(trg::Ui& ui, trg::TextFileSettings& touch, const char* id, const char* key, bool on,
                           const char* not_saved) {
    const int chosen = ui.Segmented(id, {"Off", "On"}, on ? 1 : 0);
    if (chosen < 0) return;
    std::error_code ignored; // Save reports a folder that could not be made
    std::filesystem::create_directories(PathFromUtf8(touch.path()).parent_path(), ignored);
    // The game screen rewrites the file while the launcher waits: save over what it holds now, never a cached copy.
    trg::TextFileSettings current(touch.path());
    current.Set(key, chosen == 1 ? "on" : "off");
    if (!current.Save()) ui.SetStatus(not_saved);
    touch.Set(key, chosen == 1 ? "on" : "off");
}

inline void OnScreenControllerRow(trg::Ui& ui, trg::TextFileSettings& touch) {
    ui.Row(kOnScreenControllerName, kOnScreenControllerHelp);
    TouchSwitchRow(ui, touch, "on_screen_controller", "mode", OnScreenControllerOn(touch), kOnScreenControllerNotSaved);
}

inline void SettingsButtonRow(trg::Ui& ui, trg::TextFileSettings& touch) {
    ui.Row(kSettingsButtonName, kSettingsButtonHelp);
    TouchSwitchRow(ui, touch, "settings_button", "settings_button", SettingsButtonOn(touch), kSettingsButtonNotSaved);
}

// The game screen's touch menu changes the same setting: reload when the file changed since it was read.
class OnScreenControllerSetting {
public:
    trg::TextFileSettings& Current(const std::filesystem::path& user_dir) {
        const std::filesystem::path file = OnScreenControllerFile(user_dir);
        std::error_code error;
        const auto written = std::filesystem::last_write_time(file, error);
        const auto stamp = error ? std::filesystem::file_time_type::min() : written;
        if (!touch_ || stamp != stamp_) {
            touch_.emplace(Utf8(file));
            stamp_ = stamp;
        }
        return *touch_;
    }

private:
    std::optional<trg::TextFileSettings> touch_;
    std::filesystem::file_time_type stamp_{};
};

} // namespace sos

#endif
