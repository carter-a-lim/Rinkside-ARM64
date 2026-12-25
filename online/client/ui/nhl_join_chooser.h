// The position chooser of a player joining a match in progress (nhl::spectate_ui::JoinCard's
// chooser): the score on top, the away team's logo and open positions on the left, the home
// team's on the right. Drawn by the chat overlay (nhl_chat_overlay.cpp DrawJoinCard).
#pragma once

#include <imgui.h>

#include "online/client/spectating/spectate_ui.h"

namespace rex::ui {
class ImGuiDrawer;
}

namespace nhl::ui {

// `cover`: the copy still catches up behind a full-screen card; `catching` is its line.
void DrawJoinChooser(ImDrawList* draw, rex::ui::ImGuiDrawer* drawer, const ImGuiIO& io,
                     const nhl::spectate_ui::JoinCard::Chooser& c, const char* catching);

// The game's own icon of a controller button ("a", "lb", "start", "select" for BACK), the PlayStation one with a PlayStation
// pad, `size` high (a wide one keeps its shape) with its left edge at `x`. Its width; 0 until it has
// loaded. A null `draw` only measures.
float DrawButtonIcon(ImDrawList* draw, rex::ui::ImGuiDrawer* drawer, const char* button, float x, float middle, float size);

}  // namespace nhl::ui
