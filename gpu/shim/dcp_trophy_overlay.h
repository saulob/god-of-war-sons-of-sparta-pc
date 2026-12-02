// SPDX-License-Identifier: GPL-2.0-or-later
// Trophy notifications in the game: the present thread takes the trophy service's notices, decodes the icon and plays
// the chime outside the overlay's ImGui lock, then draws the card inside the overlay frame. Purely local presentation.

#pragma once

#include <vector>

#include "trophies/trophy_notice.h"

namespace DcpTrophyOverlay {

/// Present thread, every presented frame, without the ImGui lock: takes new notices and advances the animation.
void Poll();
/// Present thread, ImGui lock held, before NewFrame: uploads the active icon and frees retired ones.
void PrepareTextures();
/// Present thread, inside the overlay frame. `area`: where the game's picture is; `avoid`: the overlay's other panels.
void Draw(const sos::trophies::notice::Rect& area, const std::vector<sos::trophies::notice::Rect>& avoid);
bool Visible();
/// Tests: replaces the audio device; the chime is requested through `output` with its gain.
void SetChimeOutput(void (*output)(float gain));

} // namespace DcpTrophyOverlay
