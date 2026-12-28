#include "options.h"

#include <SDL3/SDL_keyboard.h>

#include <cstdio>

#include "controller_prompts.h"
#include "localization/ui_text.h"

namespace sos {
namespace {

constexpr char kTimes[] = " \xC3\x97 ";

std::string Dimensions(int width, int height) {
    return std::to_string(width) + kTimes + std::to_string(height);
}

std::string DefaultKeyName(SosKeyAction action) {
    char name[32];
    return sos_key_name(sos_key_actions[action].default_scancode, name, sizeof(name));
}

std::string DefaultButtonName() {
    char name[32];
    return sos_pad_button_name(sos_pad_button_from_name(SOS_SKIP_DIALOGUE_BUTTON_DEFAULT), name, sizeof(name));
}

const char* ButtonPart(int button, bool xbox) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return xbox ? "A" : "Cross";
    case SDL_GAMEPAD_BUTTON_EAST: return xbox ? "B" : "Circle";
    case SDL_GAMEPAD_BUTTON_WEST: return xbox ? "X" : "Square";
    case SDL_GAMEPAD_BUTTON_NORTH: return xbox ? "Y" : "Triangle";
    case SDL_GAMEPAD_BUTTON_BACK: return xbox ? "View" : "Share";
    case SDL_GAMEPAD_BUTTON_GUIDE: return xbox ? "Guide" : "PS";
    case SDL_GAMEPAD_BUTTON_START: return xbox ? "Menu" : "Options";
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: return xbox ? "LS" : "L3";
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return xbox ? "RS" : "R3";
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return xbox ? "LB" : "L1";
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return xbox ? "RB" : "R1";
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return "D-pad up";
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return "D-pad down";
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return "D-pad left";
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return "D-pad right";
    case SDL_GAMEPAD_BUTTON_TOUCHPAD: return "Touchpad";
    case SDL_GAMEPAD_BUTTON_MISC1: return xbox ? "Share" : "Microphone";
    default: return nullptr;
    }
}

} // namespace

WindowSize WindowSizeOf(int height, const SosAspectRatio& aspect) {
    const long width = (static_cast<long>(height) * aspect.width * 2 + aspect.height) / (2 * aspect.height);
    return {static_cast<int>(width), height};
}

std::vector<WindowSize> WindowSizesFor(const SosAspectRatio& aspect) {
    std::vector<WindowSize> sizes;
    for (const int height : kWindowHeights) {
        sizes.push_back(WindowSizeOf(height, aspect));
    }
    return sizes;
}

std::string ResolutionLabel(const SosResolution& resolution) {
    return std::string(Tr(resolution.name)) + " \xE2\x80\x94 " + Dimensions(resolution.width, resolution.height);
}

const char* PageName(PageId page) {
    switch (page) {
    case PageId::kPlay: return "Play";
    case PageId::kDisplay: return "Display";
    case PageId::kGraphics: return "Graphics";
    case PageId::kGameplay: return "Gameplay";
    case PageId::kOnline: return "Online";
    case PageId::kCheats: return "Cheats";
    case PageId::kMods: return "Mods";
    case PageId::kControls: return "Controls";
    case PageId::kTrophies: return "Trophies";
    case PageId::kLeaderboards: return "Leaderboards";
    case PageId::kBugReport: return "Bug Report";
    case PageId::kAbout: return "About";
    }
    return "";
}

WindowSize FitGameWindow(WindowSize requested, const Display& display) {
    FitToDisplay(requested.width, requested.height, display);
    return requested;
}

bool WindowSizeFits(WindowSize size, const Display& display) {
    return FitGameWindow(size, display) == size;
}

std::string WindowSizeLabel(WindowSize size) {
    std::string label = Dimensions(size.width, size.height);
    if (size == kGamePictureSize) {
        label += "   ";
        label += Tr("(the game's own size)");
    }
    return label;
}

std::string MonitorLabel(int monitor, const std::vector<Display>& displays) {
    const std::string number = std::to_string(monitor);
    if (monitor < 1 || monitor > static_cast<int>(displays.size())) {
        return Tr("Display ") + number + Tr(" (not connected)");
    }
    const Display& display = displays[static_cast<size_t>(monitor - 1)];
    std::string label = Tr("Display ") + number + (display.primary ? Tr(" (primary)") : "") + "   " +
                        Dimensions(display.bounds.w, display.bounds.h);
    if (!display.name.empty() && display.name != "Generic PnP Monitor") {
        label += "   " + display.name;
    }
    return label;
}

std::string KeyDisplayName(int scancode) {
    if (scancode == SDL_SCANCODE_RETURN) {
        return "Enter";
    }
    return sos_key_bindable(scancode) ? SDL_GetScancodeName(static_cast<SDL_Scancode>(scancode)) : std::string();
}

int SavedKey(const trg::SettingsStore& settings, SosKeyAction action) {
    const int saved = sos_key_from_name(settings.Get(sos_key_actions[action].ini_key).c_str());
    return saved ? saved : sos_key_actions[action].default_scancode;
}

void SetKey(trg::SettingsStore& settings, SosKeyAction action, int scancode) {
    char name[32];
    if (sos_key_name(scancode, name, sizeof(name))[0]) {
        settings.Set(sos_key_actions[action].ini_key, name);
    }
}

int SavedSkipDialogueButton(const trg::SettingsStore& settings) {
    const int saved = sos_pad_button_from_name(settings.Get(SOS_SKIP_DIALOGUE_BUTTON_KEY).c_str());
    return saved >= 0 ? saved : sos_pad_button_from_name(SOS_SKIP_DIALOGUE_BUTTON_DEFAULT);
}

void SetSkipDialogueButton(trg::SettingsStore& settings, int button) {
    char name[32];
    if (sos_pad_button_name(button, name, sizeof(name))[0]) {
        settings.Set(SOS_SKIP_DIALOGUE_BUTTON_KEY, name);
    }
}

std::string ControllerButtonDisplayName(int button, int prompt_style) {
    const char* const playstation = ButtonPart(button, false);
    const char* const xbox = ButtonPart(button, true);
    if (prompt_style == SOS_PROMPTS_PLAYSTATION && playstation) {
        return Tr(playstation);
    }
    if (prompt_style == SOS_PROMPTS_XBOX && xbox) {
        return Tr(xbox);
    }
    if (playstation && xbox && prompt_style == SOS_PROMPTS_AUTOMATIC) {
        const std::string first = Tr(xbox);
        const std::string second = Tr(playstation);
        return first == second ? first : first + " / " + second;
    }
    char name[32];
    if (button < 0 || !sos_pad_button_name(button, name, sizeof(name))[0]) {
        return {};
    }
    return Tr(name);
}

int SavedOnlineChord(const trg::SettingsStore& settings) {
    const int saved = sos_online_chord_from_name(settings.Get(SOS_ONLINE_CHORD_KEY).c_str());
    return saved >= 0 ? saved : 0;
}

bool OnlineChordUses(int chord, int button) {
    const SosPadChord* const combo = sos_online_chord(chord);
    return button >= 0 && (combo->first == button || combo->second == button);
}

const char* PortHotkeyConflict(const trg::SettingsStore& settings, SosKeyAction action, int scancode) {
    if (action < SOS_KEY_FIRST_HOTKEY) {
        return SavedKey(settings, SOS_KEY_HOTKEY_ONLINE_MENU) == scancode
                   ? sos_key_actions[SOS_KEY_HOTKEY_ONLINE_MENU].label
                   : nullptr;
    }
    for (int other = action == SOS_KEY_HOTKEY_ONLINE_MENU ? 0 : SOS_KEY_FIRST_HOTKEY; other < SOS_KEY_COUNT; ++other) {
        if (other != action && SavedKey(settings, static_cast<SosKeyAction>(other)) == scancode) {
            return sos_key_actions[other].label;
        }
    }
    return nullptr;
}

std::string CheatsMenuHelp(std::string help, const std::string& key) {
    if (!key.empty()) {
        if (const size_t at = help.find("F10"); at != std::string::npos) {
            help.replace(at, 3, key);
        }
    }
    return help;
}

std::string SkipDialogueHelp(const trg::SettingsStore& settings, int prompt_style) {
    const std::string key = KeyDisplayName(SavedKey(settings, SOS_KEY_HOTKEY_SKIP_DIALOGUE));
    const std::string button = ControllerButtonDisplayName(SavedSkipDialogueButton(settings), prompt_style);
    char text[320];
    std::snprintf(text, sizeof(text), Tr(kSkipDialogueHelp), key.c_str(), button.c_str());
    return text;
}

void ResetKeys(trg::SettingsStore& settings) {
    for (int action = 0; action < SOS_KEY_COUNT; ++action) {
        settings.Set(sos_key_actions[action].ini_key, DefaultKeyName(static_cast<SosKeyAction>(action)));
    }
    settings.Set(SOS_SKIP_DIALOGUE_BUTTON_KEY, DefaultButtonName());
    settings.Set(SOS_ONLINE_CHORD_KEY, sos_online_chords[0].name);
}

} // namespace sos
