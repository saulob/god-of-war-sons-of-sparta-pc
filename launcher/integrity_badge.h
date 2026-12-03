// The Pit progression's integrity as one badge: a shield (or the ineligible mark) and the label in the tone's colour, then a
// short line.
#pragma once

#include <functional>
#include <optional>

#include <imgui.h>

#include "leaderboard_model.h"
#include "page_icons.h"

namespace trg {
class Ui;
struct Theme;
} // namespace trg

namespace sos {

// Green when clean, red when it can never rank, a neutral grey when unknown; never the warning yellow.
ImVec4 IntegrityColor(const trg::Theme& theme, leaderboards::IntegrityTone tone);
void DrawShield(ImDrawList* draw, ImVec2 at, float size, ImU32 color);
// Where the ineligible mark (ineligible.svg) comes from; without it a drawn cross stands in.
void SetIntegrityIconSource(std::function<ImTextureID(const FileIconAsset& icon, int pixels)> source);
// The tone's mark in a square of `size` at `at`: the shield when clean or unknown, the ineligible mark otherwise.
void DrawIntegrityMark(ImDrawList* draw, ImVec2 at, float size, leaderboards::IntegrityTone tone, ImU32 color);
// On the current line; `detail` adds the short line after the label. `tooltip` is shown while the badge is hovered.
void DrawIntegrityBadge(trg::Ui& ui, std::optional<int> integrity, bool preexisting, bool detail, const char* tooltip = nullptr);

} // namespace sos
