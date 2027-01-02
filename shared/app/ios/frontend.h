// iOS RinkSide full-screen front end: the PC fullscreen menu (mode select,
// team + side select, match loading; shared/renderer/core/nhl_frontend.inc)
// drawn through the iOS SDK's ImGui overlay, with the touch overlay's touches
// routed into ImGuiIO. Built with RINKSIDE_IOS_FRONTEND=1; RINKSIDE_FRONTEND=0
// turns it off at run time (see FrontEndEnabled).
#pragma once

#include <rex/ui/ui_system.h>

namespace nhl::ios {

// Runtime kill-switch: off only when RINKSIDE_FRONTEND=0 (diag.env or setenv);
// unset or any other value is on. When off, main.cpp keeps the probe/native
// menus instead of registering the front end.
bool FrontEndEnabled();

// Registers the front-end dialog while the game is in its menus, loads the
// bundled Archivo/Barlow fonts once and feeds the queued touch state into
// ImGuiIO. Call once per frame on the UI thread.
void UpdateFrontEnd(rex::ui::IUISystem& ui);

}  // namespace nhl::ios
