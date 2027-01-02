// iOS stand-in for the PC SDK's <rex/ui/imgui_drawer.h>: only the drawer the
// front end's textures come from (FrontArt::drawer, bg::SetDrawer). The SDK's
// own overlay draws everything through ImGuiHost and MetalImmediateDrawer.
#pragma once

#include <rex/ui/immediate_drawer.h>

namespace rex::ui {

class ImGuiDrawer {
 public:
  ImmediateDrawer* immediate_drawer() { return &immediate_drawer_; }

 private:
  ImmediateDrawer immediate_drawer_;
};

}  // namespace rex::ui
