// The spectator's own menu (START, or M on the keyboard): the camera, dropping in on a Team Play match with
// open positions, and leaving. A spectator's pad never reaches the game (NhlLocal+432 is off), so
// the game's pause menu cannot open. The buttons come from observer_camera.cpp's input thread, the drawing is
// called by the chat overlay (nhl_chat_overlay.cpp).
#pragma once

#include <imgui.h>

#include "online/client/spectating/midjoin.h"

namespace rex::ui {
class ImGuiDrawer;
}

namespace nhl::spectator_menu {

void Toggle();
// A button while the menu is open: true when the menu took it (it takes them all then).
bool Press(nhl::midjoin::PickInput input);
// The menu or the position chooser is up: the game gets no pad (shared/input/input_block.cpp), whose loading
// and menu screens would otherwise act on the same presses.
bool HoldsInput();
void Draw(ImDrawList* draw, rex::ui::ImGuiDrawer* drawer, const ImGuiIO& io);

}  // namespace nhl::spectator_menu
