#pragma once
#include "imgui.h"

#include "config.h"
#include "game.h"

namespace esp {

// Draws FOV circle, player boxes/bars/labels/snaplines and the radar ("map scan") using the ImGui background list.
// Call between ImGui::NewFrame and ImGui::Render. disp_w/disp_h = io.DisplaySize (surface pixels).
void draw(float disp_w, float disp_h, const game::Snapshot& snap, const Config& cfg);

}  // namespace esp
