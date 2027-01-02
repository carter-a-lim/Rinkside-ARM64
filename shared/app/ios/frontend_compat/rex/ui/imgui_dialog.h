// iOS stand-in for the PC SDK's <rex/ui/imgui_dialog.h>: the base class the
// lobby picture dialog (online/client/ui/nhl_lobby_pictures.cpp) and the chat
// overlay header derive from. Only the declarations those files compile
// against exist here; the iOS front end itself draws in a rex::ui::DialogBase
// (shared/app/ios/frontend.cpp).
#pragma once

#include <imgui.h>

namespace rex::ui {

class ImGuiDrawer;

class ImGuiDialog {
 public:
  explicit ImGuiDialog(ImGuiDrawer* drawer) : drawer_(drawer) {}
  virtual ~ImGuiDialog() = default;
  ImGuiDialog(const ImGuiDialog&) = delete;
  ImGuiDialog& operator=(const ImGuiDialog&) = delete;

  ImGuiDrawer* imgui_drawer() const { return drawer_; }

 protected:
  virtual void OnDraw(ImGuiIO& io) = 0;

 private:
  ImGuiDrawer* drawer_;
};

}  // namespace rex::ui
