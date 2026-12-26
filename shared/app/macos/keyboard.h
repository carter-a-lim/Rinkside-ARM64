#pragma once

#include <filesystem>
#include <mach-o/dyld.h>
#include <optional>
#include <SDL3/SDL.h>
#include <rex/ui/ui_system.h>

#include "online/client/spectating/observer.h"
#include "shared/app/macos/social.h"
#include "shared/renderer/core/nhl_keyboard.h"

namespace nhl::mac {

// The SDK draws the editor on the UI thread. Keep it unregistered outside
// Controller Settings so normal gameplay doesn't need an ImGui frame.
class Keyboard final : public rex::ui::DialogBase {
 public:
  void Update(rex::ui::IUISystem& ui, bool automated) {
    const bool match = menu_kbm::MatchKeysActive();
    const bool visible = menu_kbm::ControllerSettings() && !social::Capturing();
    if (visible && !dialog_) {
      if (!fonts_loaded_) {
        LoadFonts(ui.GetFonts());
        fonts_loaded_ = true;
      }
      dialog_.emplace(ui.AddDialog(*this));
    } else if (!visible && dialog_) {
      dialog_.reset();
      match_keys::DrawControllerSettings(false);
      menu_kbm::editing_keys = false;
    }
    if (automated) return;

    menu_kbm::Keys keys{.gameplay = match};
    const bool busy = !SDL_GetKeyboardFocus() || social::Capturing() || menu_kbm::editing_keys ||
                      (SDL_GetModState() & (SDL_KMOD_GUI | SDL_KMOD_ALT)) || (match && observer::Active());
    if (busy) {
      wait_release_ = true;
    } else {
      const bool* down = SDL_GetKeyboardState(nullptr);
      match_keys::Read(keys, [&](ImGuiKey, int code) { return down[code]; },
                       match ? match_keys::Current() : match_keys::kDefaults);
      if (!match) {
        // Keep the existing Mac menu aliases, including Return at PRESS START.
        if (down[SDL_SCANCODE_RETURN]) keys.buttons |= rex::input::X_INPUT_GAMEPAD_START;
        if (down[SDL_SCANCODE_LSHIFT] || down[SDL_SCANCODE_RSHIFT]) keys.buttons |= rex::input::X_INPUT_GAMEPAD_X;
      }
      if (!keys.Held()) wait_release_ = false;
    }
    menu_kbm::Feed(keys, 0, wait_release_);
  }

  bool Draw(ImGuiIO&) override {
    menu_kbm::editing_keys = match_keys::DrawControllerSettings(
        menu_kbm::ControllerSettings() && !social::Capturing());
    return true;
  }

 private:
  static void LoadFonts(ImFontAtlas& atlas) {
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> path(size);
    if (_NSGetExecutablePath(path.data(), &size)) return;
    const auto dir = std::filesystem::path(path.data()).parent_path().parent_path() / "Resources/branding";
    auto load = [&](const char* id, float pixels) -> ImFont* {
      const auto file = dir / id;
      if (!std::filesystem::exists(file)) return nullptr;
      return atlas.AddFontFromFileTTF(file.c_str(), pixels);
    };
    rinkside::GetFonts() = {load("10212", 20), load("10213", 20), load("10214", 26)};
  }

  bool fonts_loaded_ = false;
  bool wait_release_ = false;
  std::optional<rex::ScopeGuard> dialog_;
};

}  // namespace nhl::mac
