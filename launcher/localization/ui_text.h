// The launcher's own text. Every call site goes through Tr so a translation table can be added without touching them.
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace sos {

inline constexpr char kSkipDialogueLabel[] = "Skip Dialogue";
inline constexpr char kSkipDialogueHelp[] =
    "Press %s or %s to skip spoken dialogue and fast-forward supported cutscenes. Customize shortcuts under Controls > "
    "Port hotkeys";
inline constexpr char kSkipDialogueButtonLabel[] = "Skip Dialogue (controller)";
inline constexpr char kPressButtonHelp[] = "Press a button...  (Back cancels)";
inline constexpr char kPortHotkeysHelp[] = "Click a shortcut, then press the new key or controller button. Esc or Back cancels.";
inline constexpr char kHotkeyTakenHelp[] = "%s is already the %s hotkey. Choose another key.";
inline constexpr char kControllerShortcutsLabel[] = "Controller shortcuts";
inline constexpr char kOnlineChordLabel[] = "Online menu (controller)";
inline constexpr char kOnlineChordHelp[] =
    "Hold both buttons to open or close the online menu while playing. The game does not receive the pair.";
inline constexpr char kChordTakenHelp[] = "%s holds the Skip Dialogue button. Choose another combination.";
inline constexpr char kButtonTakenHelp[] = "That button is part of the online menu combination (%s). Choose another one.";

inline constexpr char kRevealFullMapLabel[] = "Reveal Full Map";
inline constexpr char kRevealFullMapHelp[] =
    "Reveal unexplored areas and map markers, including save points and temples, without changing your exploration progress";

// The port's own language (launcher, game overlays, Android screens), saved as launcher_language; the game keeps its own.
// English without a saved choice; "system" follows the system locale only when chosen.
inline constexpr char kUiLanguageSystem[] = "system";
inline constexpr char kUiLanguageEnglish[] = "english";
inline constexpr char kUiLanguagePortugueseBrazil[] = "brazilian_portuguese";
inline constexpr const char* kUiLanguageDefault = kUiLanguageEnglish;
bool UiLanguageIsPortuguese(std::string_view saved, std::string_view language, std::string_view country);
void SetUiLanguage(std::string_view saved, std::string_view language, std::string_view country);
bool UiPortuguese();

void SetUiLocale(std::string_view language, std::string_view country);
// Brazilian Portuguese text of a feature that keeps its own table; consulted after this one.
using ExtraTranslation = const char* (*)(std::string_view english);
void SetExtraTranslation(ExtraTranslation translation);
const char* Tr(const char* english);
std::string Tr(const std::string& english);
// Tr for text built at runtime; never used as a format string.
std::string TrValue(const std::string& english);

struct UiTextRow {
    std::string english, text;
};
struct UiTextTable {
    std::vector<UiTextRow> rows;
    std::vector<std::string> errors;
};
// English<TAB>text rows (localization/pt_br_ui_text.cpp), consulted after the table in ui_text.cpp.
UiTextTable ParseUiTextTable(std::string_view tsv);
const UiTextTable& PortugueseBrazilUiText();

} // namespace sos
