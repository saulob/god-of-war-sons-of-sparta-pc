// What the Display page offers and how it labels it.
#pragma once

#include <string>
#include <vector>

#include "sos_displays.h"
#include "sos_keys.h"
#include "sos_resolution.h"
#include "trg/settings.h"

namespace sos {

struct WindowSize {
    int width = 0;
    int height = 0;
    bool operator==(const WindowSize&) const = default;
};

// In pixels; the game's video output is 1920 x 1080.
inline constexpr int kWindowHeights[] = {720, 900, 1080, 1440, 2160};
inline constexpr WindowSize kGamePictureSize{1920, 1080};

WindowSize WindowSizeOf(int height, const SosAspectRatio& aspect);

std::vector<WindowSize> WindowSizesFor(const SosAspectRatio& aspect);

enum class PageId { kPlay, kDisplay, kGraphics, kGameplay, kOnline, kCheats, kControls, kTrophies, kBugReport, kAbout, kLeaderboards, kMods };

inline constexpr PageId kPageOrder[] = {PageId::kPlay,         PageId::kDisplay,  PageId::kGraphics, PageId::kGameplay,
                                        PageId::kOnline,       PageId::kLeaderboards, PageId::kCheats, PageId::kMods,
                                        PageId::kControls,     PageId::kTrophies, PageId::kBugReport, PageId::kAbout};

const char* PageName(PageId page);

// The window a requested size becomes on this display: unchanged when it fits, else shrunk to fit, keeping its shape.
WindowSize FitGameWindow(WindowSize requested, const Display& display);

// Whether the size fits the display, so the game window is not larger than the screen.
bool WindowSizeFits(WindowSize size, const Display& display);

// "Native — 1920 × 1080".
std::string ResolutionLabel(const SosResolution& resolution);

// "1920 × 1080", with a note on the game's own picture size.
std::string WindowSizeLabel(WindowSize size);

// "Display 2 (primary)   2560 × 1440   Name". Monitor settings are 1-based.
std::string MonitorLabel(int monitor, const std::vector<Display>& displays);

// The Controls page's bindings, stored one key name per action in the settings (sos_keys.h).
// "Space", "Left Shift", "Enter", "F11".
std::string KeyDisplayName(int scancode);
// The saved key of an action; the default when the setting is missing or names no usable key.
int SavedKey(const trg::SettingsStore& settings, SosKeyAction action);
void SetKey(trg::SettingsStore& settings, SosKeyAction action, int scancode);
// Skip Dialogue's controller button, saved as a gamepad button name ("north" = Y / Triangle / Nintendo X);
// the default when the setting is missing or names no button.
int SavedSkipDialogueButton(const trg::SettingsStore& settings);
void SetSkipDialogueButton(trg::SettingsStore& settings, int button);
// The button as the selected prompt style shows it: "Y", "Triangle", "Y / Triangle".
std::string ControllerButtonDisplayName(int button, int prompt_style);
// The online menu's controller combination as an index into sos_online_chords; the default when unset or unknown.
int SavedOnlineChord(const trg::SettingsStore& settings);
// Whether the combination holds `button`, so that pressing it would also trigger the button's own shortcut.
bool OnlineChordUses(int chord, int button);
// The binding already using `scancode`, or nullptr. Port hotkeys refuse each other; the online menu key also refuses
// the game controls, which would receive it too.
const char* PortHotkeyConflict(const trg::SettingsStore& settings, SosKeyAction action, int scancode);
// The help text with the saved Cheats menu hotkey in place of the F10 default.
std::string CheatsMenuHelp(std::string help, const std::string& key);
// "Press G or Y / Triangle to skip ..." from the saved keyboard key and controller button.
std::string SkipDialogueHelp(const trg::SettingsStore& settings, int prompt_style);
// Puts every keyboard control, port hotkey and controller shortcut back to its default and nothing else.
void ResetKeys(trg::SettingsStore& settings);

} // namespace sos
