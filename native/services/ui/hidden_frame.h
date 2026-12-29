// SPDX-License-Identifier: MIT
// Ui.Frame handlers can drive gameplay. Give their widgets a real layout in a separate window,
// outside the player's focus and hit testing. Keep the window out of ImGui's render lists.
#pragma once
#include "imgui.h"
#include "imgui_internal.h"

namespace kui::hidden_frame {
inline void begin() {
    // Match the implicit window in which a frame handler normally runs. Reading it must not
    // mark it written (that would make ImGui submit the fallback window).
    const auto* outer = ImGui::GetCurrentWindowRead();
    ImGui::SetNextWindowPos(outer->Pos);
    ImGui::SetNextWindowSize(outer->Size);
    ImGui::Begin("###kiln.hidden.frame", nullptr, ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings |
                  ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::BeginDisabled();
}

inline void exclude(ImGuiWindow* window) {
    window->Hidden = true;
    // ImGui hit tests the previous frame's windows individually, including scrolling children.
    window->Flags |= ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoScrollWithMouse;
    for (auto* child : window->DC.ChildWindows) exclude(child);
}

inline void end() {
    ImGui::EndDisabled();
    exclude(ImGui::GetCurrentWindowRead());
    ImGui::End();
}
}  // namespace kui::hidden_frame
