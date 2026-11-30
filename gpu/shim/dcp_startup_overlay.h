#pragma once
#include <chrono>
#include <cmath>
#include "dcp_overlay_box.h"
#include "imgui.h"
#include "startup_overlay.h"

inline bool StartupOverlayVisible() {
    const int state = sos_startup_overlay_state();
    return state >= SOS_OVERLAY_SKIPPING && state <= SOS_OVERLAY_READY;
}

inline void DrawStartupActivity(const DcpOverlayBox::Box& box, float size) {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const float angle = float(ms % 1600) * (6.28318530718f / 1600.0f);
    const float x = box.rect.x1 - box.pad_x - size * 0.45f;
    const float y = (box.rect.y0 + box.rect.y1) * 0.5f;
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    draw->AddCircle(ImVec2(x, y), size * 0.24f, IM_COL32(255, 255, 255, 90), 16, 1.0f);
    draw->AddCircleFilled(ImVec2(x + std::cos(angle) * size * 0.24f,
                                 y + std::sin(angle) * size * 0.24f), size * 0.08f, IM_COL32_WHITE);
    sos_startup_overlay_drawn();
}
