#pragma once

#include "imgui.h"
#include "imgui_internal.h"

namespace sos {

// Keeps a page's content a margin short of the page's scrollbar.
inline void KeepClearOfScrollbar(float margin) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    window->WorkRect.Max.x -= margin;
    window->ContentRegionRect.Max.x -= margin;
}

}  // namespace sos
