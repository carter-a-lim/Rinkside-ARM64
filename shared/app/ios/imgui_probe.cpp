#include "shared/app/ios/imgui_probe.h"

#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>

#include <rex/logging.h>
#include <rex/ui/ui_system.h>

#include "shared/app/ios/touch_overlay.h"
#include "shared/frontend/branding.h"
#include "shared/input/menu_kbm.h"

namespace nhl::ios {
namespace {

// Off only when NHL_IMGUI_PROBE=0 (diag.env or setenv).
bool ProbeEnabled() {
  static const bool enabled = [] {
    const char* v = std::getenv("NHL_IMGUI_PROBE");
    return !(v && *v && *v == '0');
  }();
  return enabled;
}

// Touch state from the UIKit overlay, applied to ImGuiIO once per frame. A down
// stays down for one frame even when the finger lifts before the next frame, so
// a quick tap reaches ImGui as a press followed by a release.
struct ProbeTouch {
  float x = 0.0f;
  float y = 0.0f;
  bool held = false;
  bool down_pending = false;
  bool release_pending = false;
  bool shown_down = false;
  bool reset_pos = false;
};
ProbeTouch g_touch;

// The probe window's last drawn rectangle and the ImGui display size, both in
// ImGui coordinates, for deciding whether a touch belongs to the window.
float g_rect[4] = {};
float g_display[2] = {};
bool g_have_rect = false;

ImFont* g_regular_font = nullptr;
ImFont* g_bold_font = nullptr;
bool g_fonts_loaded = false;
bool g_registered = false;
bool g_dismissed = false;
bool g_clear_touch = false;
int g_frames_drawn = 0;

void LoadFonts(ImFontAtlas& atlas) {
  g_fonts_loaded = true;
  const auto dir = nhl::branding::BrandingDirectory();
  if (dir.empty()) {
    REXLOG_WARN("[imgui-probe] no branding directory; using ImGui's default font");
    return;
  }
  ImFontConfig config;
  config.OversampleH = 2;
  config.OversampleV = 2;
  auto load = [&](const char* id, float pixels) -> ImFont* {
    const auto file = dir / id;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) {
      REXLOG_WARN("[imgui-probe] missing bundled font {}", file.string());
      return nullptr;
    }
    const std::string path = file.string();
    return atlas.AddFontFromFileTTF(path.c_str(), pixels, &config, atlas.GetGlyphRangesDefault());
  };
  g_regular_font = load("10212", 22.0f);
  g_bold_font = load("10214", 32.0f);
  REXLOG_INFO("[imgui-probe] fonts from {}: regular={} bold={}", dir.string(),
              g_regular_font != nullptr, g_bold_font != nullptr);
}

// One ImGui window over the menus: Archivo from the app bundle, a button that
// counts taps and logs each press, and a title-bar close that dismisses it.
// The UI system owns the dialog and deletes it after Draw returns false.
class RinkSideProbeDialog final : public rex::ui::DialogBase {
 public:
  bool Draw(ImGuiIO& io) override {
    if (nhl::menu_kbm::MatchKeysActive()) return false;
    ++g_frames_drawn;
    g_display[0] = io.DisplaySize.x;
    g_display[1] = io.DisplaySize.y;
    const float width = std::max(240.0f, std::min(440.0f, io.DisplaySize.x - 48.0f));
    const float height = std::max(150.0f, std::min(220.0f, io.DisplaySize.y - 48.0f));
    ImGui::SetNextWindowPos(
        ImVec2((io.DisplaySize.x - width) * 0.5f, (io.DisplaySize.y - height) * 0.5f),
        ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 24.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.055f, 0.055f, 0.051f, 0.96f));
    ImGui::PushStyleColor(ImGuiCol_TitleBg, ImVec4(0.055f, 0.055f, 0.051f, 0.96f));
    ImGui::PushStyleColor(ImGuiCol_TitleBgActive, ImVec4(0.055f, 0.055f, 0.051f, 0.96f));
    if (g_regular_font) ImGui::PushFont(g_regular_font, 22.0f);
    bool open = true;
    if (ImGui::Begin("RinkSide", &open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoSavedSettings)) {
      if (g_bold_font) ImGui::PushFont(g_bold_font, 34.0f);
      ImGui::TextUnformatted("RinkSide");
      if (g_bold_font) ImGui::PopFont();
      ImGui::TextWrapped("ImGui on iPhone: SDK dialog, Metal overlay, Archivo.");
      ImGui::Dummy(ImVec2(0.0f, 14.0f));
      if (ImGui::Button("Tap me", ImVec2(170.0f, 46.0f))) {
        ++taps_;
        REXLOG_INFO("[imgui-probe] button tapped ({} total)", taps_);
      }
      ImGui::SameLine();
      ImGui::Text("taps: %d", taps_);
    }
    const ImVec2 pos = ImGui::GetWindowPos();
    const ImVec2 size = ImGui::GetWindowSize();
    g_rect[0] = pos.x;
    g_rect[1] = pos.y;
    g_rect[2] = pos.x + size.x;
    g_rect[3] = pos.y + size.y;
    g_have_rect = true;
    ImGui::End();
    if (g_regular_font) ImGui::PopFont();
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar();
    if (!open) g_dismissed = true;
    return open;
  }

  void OnClose() override {
    g_registered = false;
    g_clear_touch = true;
    SetOverlayTouchSink(nullptr);
  }

 private:
  int taps_ = 0;
};

// The UIKit overlay's touch sink. A touch that starts inside the probe window
// is consumed and fed to ImGuiIO; touches outside go to the gamepad recogniser.
bool ProbeTouchSink(float nx, float ny, OverlayTouchPhase phase) {
  // Let the window settle first: ImGui's navigation init on a new window marks
  // its first item as just-moved-to and would misroute a click on those frames.
  if (!g_registered || g_frames_drawn < 3) return false;
  const float x = nx * g_display[0];
  const float y = ny * g_display[1];
  if (phase == OverlayTouchPhase::Down) {
    if (!g_have_rect || x < g_rect[0] || x > g_rect[2] || y < g_rect[1] || y > g_rect[3]) {
      return false;
    }
    g_touch.x = x;
    g_touch.y = y;
    g_touch.held = true;
    g_touch.down_pending = true;
    g_touch.release_pending = false;
    return true;
  }
  if (!g_touch.held) return false;
  g_touch.x = x;
  g_touch.y = y;
  if (phase == OverlayTouchPhase::Up || phase == OverlayTouchPhase::Cancel) {
    g_touch.held = false;
    g_touch.release_pending = true;
  }
  return true;
}

void ApplyTouch(ImGuiIO& io) {
  if (g_touch.down_pending) {
    io.MousePos = ImVec2(g_touch.x, g_touch.y);
    io.MouseDown[0] = true;
    g_touch.down_pending = false;
    g_touch.shown_down = true;
  } else if (g_touch.release_pending && g_touch.shown_down) {
    io.MouseDown[0] = false;
    g_touch.release_pending = false;
    g_touch.shown_down = false;
    g_touch.reset_pos = true;
  } else if (g_touch.reset_pos) {
    io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
    g_touch.reset_pos = false;
  } else if (g_touch.held) {
    io.MousePos = ImVec2(g_touch.x, g_touch.y);
    io.MouseDown[0] = true;
  }
}

void ClearTouch(ImGuiIO& io) {
  g_touch = {};
  g_have_rect = false;
  io.MouseDown[0] = false;
  io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
}

}  // namespace

void UpdateImGuiProbe(rex::ui::IUISystem& ui) {
  if (!ProbeEnabled() || ui.IsHeadless()) return;
  const bool show = !g_dismissed && !nhl::menu_kbm::MatchKeysActive();
  if (show && !g_registered) {
    if (!g_fonts_loaded) LoadFonts(ui.GetFonts());
    ui.AddDialog(std::make_unique<RinkSideProbeDialog>());
    g_registered = true;
    g_frames_drawn = 0;
    SetOverlayTouchSink(&ProbeTouchSink);
    REXLOG_INFO("[imgui-probe] dialog registered over the menus");
  } else if (g_clear_touch) {
    g_clear_touch = false;
    ClearTouch(ui.GetImGuiIO());
    REXLOG_INFO("[imgui-probe] dialog removed");
  }
  if (g_registered) ApplyTouch(ui.GetImGuiIO());
}

}  // namespace nhl::ios
