// iOS ImGui spike: proves an SDK ImGui dialog draws over the menus on the
// iPhone through IUISystem::AddDialog -> ImGuiHost -> MetalImmediateDrawer,
// with the bundled Archivo fonts and the touch overlay's touches routed into
// ImGuiIO. Scratch probe for the RinkSide full-screen front end port.
#pragma once

#include <rex/ui/ui_system.h>

namespace nhl::ios {

// Registers the probe window while the game is in its menus, loads the bundled
// fonts once and feeds the queued touch state into ImGuiIO. Call once per frame
// on the UI thread. NHL_IMGUI_PROBE=0 turns it off.
void UpdateImGuiProbe(rex::ui::IUISystem& ui);

}  // namespace nhl::ios
