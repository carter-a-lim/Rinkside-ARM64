// iOS RinkSide full-screen front end (RINKSIDE_IOS_FRONTEND): the PC
// fullscreen menu, shared/renderer/core/nhl_frontend.inc, drawn through the
// iOS SDK's ImGui overlay (IUISystem::AddDialog -> ImGuiHost ->
// MetalImmediateDrawer) with the touch overlay's touches routed into ImGuiIO
// and menu_kbm. nhl_overlay.cpp (the PC F1/settings overlay) is not part of the
// iOS build; this file is its minimal host for the front end.
#include "shared/app/ios/frontend.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <rex/logging.h>
#include <rex/ui/immediate_drawer.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/ui_system.h>

#include "online/client/lobby/lobby_pictures.h"
#include "online/client/lobby/lobby_sessions.h"
#include "online/client/match/match_rules.h"
#include "online/client/profile/name_tags.h"
#include "online/client/social/friends_invites.h"
#include "online/client/ui/nhl_chat_overlay.h"
#include "online/client/ui/nhl_lobby_pictures.h"
#include "online/client/ui/nhl_scorer_backgrounds.h"
#include "shared/app/ios/touch_overlay.h"
#include "shared/frontend/branding.h"
#include "shared/frontend/favorite_schedule.h"
#include "shared/frontend/modern_teams.h"
#include "shared/input/menu_kbm.h"
#include "shared/input/ps_buttons.h"
#include "shared/performance/frame_pacing.h"
#include "shared/renderer/core/nhl_front_texture.h"
#include "shared/renderer/core/nhl_input_gate.h"
#include "shared/renderer/core/nhl_settings.h"
#include "shared/renderer/core/rinkside_style.h"

namespace {

// Touch input from the UIKit overlay. The sink queues one transition per touch
// event (press, move, release); ApplyTouch writes at most one of them into
// ImGuiIO per drawn frame, so a press and its release each get their own frame
// however many main-loop iterations run between two presented frames, and a
// release is never skipped by resetting MousePos early (the probe's fix,
// shared/app/ios/imgui_probe.cpp).
struct FrontTouchEvent {
  enum Kind { kDown, kMove, kUp };
  Kind kind = kDown;
  float x = 0.0f;
  float y = 0.0f;
};

constexpr int kTouchQueueSize = 16;
FrontTouchEvent g_queue[kTouchQueueSize];
int g_queue_count = 0;
float g_touch_x = 0.0f;
float g_touch_y = 0.0f;
bool g_touch_held = false;
int g_applied_frame = -1;

// The front end's ImGui display size and whether it is covering the game this
// frame (false: the game's own menu shows through and touches go to the pad).
float g_display[2] = {};
bool g_front_covering = false;

bool g_registered = false;
bool g_clear_touch = false;
int g_frames_drawn = 0;

void PushTouch(FrontTouchEvent::Kind kind, float x, float y) {
  if (kind == FrontTouchEvent::kMove && g_queue_count > 0) {
    FrontTouchEvent& back = g_queue[g_queue_count - 1];
    if (back.kind == FrontTouchEvent::kMove) {
      back.x = x;
      back.y = y;
      return;
    }
  }
  if (g_queue_count == kTouchQueueSize) {
    std::move(g_queue + 1, g_queue + g_queue_count, g_queue);
    --g_queue_count;
  }
  g_queue[g_queue_count++] = {kind, x, y};
}

// The UIKit overlay's touch sink. While the front end covers the screen every
// touch belongs to it; otherwise (the game's own page shows through) touches go
// to the gamepad recogniser as before.
bool FrontTouchSink(float nx, float ny, nhl::ios::OverlayTouchPhase phase) {
  if (!g_registered || g_frames_drawn < 3) return false;
  const float x = nx * g_display[0];
  const float y = ny * g_display[1];
  if (phase == nhl::ios::OverlayTouchPhase::Down) {
    if (!g_front_covering) return false;
    // A touch that starts while the last one is still down means its up never
    // reached us: cancel it off-screen so the new press starts clean.
    if (g_touch_held) PushTouch(FrontTouchEvent::kUp, -FLT_MAX, -FLT_MAX);
    g_touch_x = x;
    g_touch_y = y;
    g_touch_held = true;
    PushTouch(FrontTouchEvent::kDown, x, y);
    return true;
  }
  if (!g_touch_held) return false;
  g_touch_x = x;
  g_touch_y = y;
  if (phase == nhl::ios::OverlayTouchPhase::Up || phase == nhl::ios::OverlayTouchPhase::Cancel) {
    g_touch_held = false;
    PushTouch(FrontTouchEvent::kUp, x, y);
  } else {
    PushTouch(FrontTouchEvent::kMove, x, y);
  }
  return true;
}

void ApplyTouch(ImGuiIO& io) {
  if (g_applied_frame == g_frames_drawn) return;
  if (g_queue_count > 0) {
    const FrontTouchEvent e = g_queue[0];
    std::move(g_queue + 1, g_queue + g_queue_count, g_queue);
    --g_queue_count;
    io.MousePos = ImVec2(e.x, e.y);
    if (e.kind == FrontTouchEvent::kDown) {
      io.MouseDown[0] = true;
    } else if (e.kind == FrontTouchEvent::kUp) {
      io.MouseDown[0] = false;
    }
  } else if (g_touch_held) {
    io.MousePos = ImVec2(g_touch_x, g_touch_y);
    io.MouseDown[0] = true;
  } else if (io.MouseDown[0]) {
    io.MouseDown[0] = false;
  } else {
    io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
  }
  g_applied_frame = g_frames_drawn;
}

void ClearTouch(ImGuiIO& io) {
  g_queue_count = 0;
  g_touch_held = false;
  g_touch_x = 0.0f;
  g_touch_y = 0.0f;
  g_applied_frame = -1;
  g_front_covering = false;
  io.MouseDown[0] = false;
  io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
}

}  // namespace

namespace nhl::ui {

// The fonts the full-screen front end draws with (nhl_frontend.inc), loaded
// once from the app's branding directory.
ImFont* g_menu_font = nullptr;
ImFont* g_menu_semibold = nullptr;
ImFont* g_menu_bold = nullptr;
ImFont* g_front_bold = nullptr;
ImFont* g_front_caption = nullptr;
ImFont* g_front_display = nullptr;
ImFont* g_front_matchup = nullptr;

// The chat font (online/client/ui/nhl_chat_overlay.h): player initials on the
// lobby pictures use the regular menu font on iOS.
ImFont* ChatFont() { return g_menu_font; }

namespace {
constexpr float kMenuFontSize = 19.0f;
constexpr float kBoldBakeSize = 56.0f;

// Standard XInput button bits (the PC overlay's constants, nhl_overlay.cpp).
constexpr uint16_t kPadDpadUp = 0x0001;
constexpr uint16_t kPadDpadDown = 0x0002;
constexpr uint16_t kPadDpadLeft = 0x0004;
constexpr uint16_t kPadDpadRight = 0x0008;
constexpr uint16_t kPadStart = 0x0010;
constexpr uint16_t kPadBack = 0x0020;
constexpr uint16_t kPadLShoulder = 0x0100;
constexpr uint16_t kPadRShoulder = 0x0200;
constexpr uint16_t kPadA = 0x1000;
constexpr uint16_t kPadB = 0x2000;
constexpr uint16_t kPadX = 0x4000;
constexpr uint16_t kPadY = 0x8000;
}  // namespace

// The front end's host: the state nhl_frontend.inc draws from and its drawer,
// without the PC F1/settings overlay (nhl_overlay.cpp).
class NhlEnhancementsDialog {
 public:
  // APT fades a list all the way out before drawing its replacement.
  struct FrontState {
    double last_draw = -100, title_until = 0;
    double rink_started = -1, intro_at = -1, wipe_at = -1, first_present = -1;
    std::string away_team, home_team;
    std::string dialog;
    int dialog_row = 0;
    std::string section, user, news;
    std::shared_ptr<struct FrontPage> online;
    std::vector<std::string> items;
    int picked = -1;
  } front_;
  std::shared_ptr<struct FrontArt> front_art_;
  bool tile_navigation_ = false;
  rex::ui::ImGuiDrawer* imgui_drawer() { return &drawer_; }
  bool DrawFrontEnd(ImGuiIO& io, bool paint);
  // One drawn frame: paints the front end, updates the menu_kbm state it owns
  // and feeds this frame's touch input into the guest's controller 1.
  bool Tick(ImGuiIO& io);
  // The PC overlay's FeedKeys for touch: clicks become the target's button (or
  // A), hovered tiles select in one move or step the strip, no keyboard.
  void FeedTouch(ImGuiIO& io);

 private:
  rex::ui::ImGuiDrawer drawer_;
  bool bg_drawer_set_ = false;
};

#include "shared/renderer/core/nhl_frontend.inc"

// Fonts from the app's branding directory: Archivo (10212 regular, 10213
// semibold, 10214 extra bold) and Barlow Condensed Bold (10218), the same
// resources the PC overlay loads from its executable.
void LoadFrontFonts(ImFontAtlas& atlas) {
  const auto dir = nhl::branding::BrandingDirectory();
  ImFontConfig config;
  config.OversampleH = 2;
  config.OversampleV = 2;
  auto load = [&](const char* id, float pixels) -> ImFont* {
    if (dir.empty()) return nullptr;
    const auto file = dir / id;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) return nullptr;
    const std::string path = file.string();
    return atlas.AddFontFromFileTTF(path.c_str(), pixels, &config, atlas.GetGlyphRangesDefault());
  };
  g_menu_font = load("10212", kMenuFontSize);
  g_menu_semibold = load("10213", kMenuFontSize);
  g_menu_bold = load("10214", kBoldBakeSize);
  g_front_bold = load("10214", 24.f);
  g_front_caption = load("10218", 22.f);
  g_front_display = load("10218", 44.f);
  g_front_matchup = load("10218", 88.f);
  if (!g_menu_semibold) g_menu_semibold = g_menu_font;
  if (!g_menu_bold) g_menu_bold = g_menu_semibold;
  if (!g_front_bold) g_front_bold = g_menu_bold;
  if (!g_front_display) g_front_display = g_menu_bold;
  if (!g_front_caption) g_front_caption = g_front_display;
  if (!g_front_matchup) g_front_matchup = g_front_display;
  rinkside::GetFonts() = {g_menu_font, g_menu_semibold, g_menu_bold, g_front_display, g_front_matchup};
  REXLOG_INFO("[frontend] fonts from {}: regular={} semibold={} bold={} display={}", dir.string(),
              g_menu_font != nullptr, g_menu_semibold != nullptr, g_menu_bold != nullptr,
              g_front_display != nullptr);
}

bool NhlEnhancementsDialog::Tick(ImGuiIO& io) {
  if (!front_art_) front_art_ = std::make_shared<FrontArt>();
  front_art_->drawer = imgui_drawer();
  if (!bg_drawer_set_) {
    scorer_backgrounds::SetDrawer(imgui_drawer());
    bg_drawer_set_ = true;
  }
  // No branding fonts (an older bundle): ImGui's own font keeps the page legible.
  if (!g_menu_font) {
    ImFont* fallback = ImGui::GetFont();
    g_menu_font = g_menu_semibold = g_menu_bold = fallback;
    g_front_bold = g_front_caption = g_front_display = g_front_matchup = fallback;
    rinkside::GetFonts() = {g_menu_font, g_menu_semibold, g_menu_bold, g_front_display, g_front_matchup};
  }
  const auto boot = menu_kbm::Boot();
  menu_kbm::SetTitleOverlay(boot != menu_kbm::BootScreen::Finished &&
                            boot != menu_kbm::BootScreen::Language);
  tile_navigation_ = false;
  pointer = {};
  const bool front = DrawFrontEnd(io, true);
  g_menu_enter.store(front && (tile_navigation_ || front_.online || !front_.dialog.empty()) &&
                     front_.rink_started < 0);
  menu_kbm::SetTileNavigation(tile_navigation_);
  menu_kbm::SetLobbyTile(front && tile_navigation_ && front_.picked >= 0 &&
                             FrontArt::lobbyBranch(front_.section, front_.items) >= 0
                         ? front_.picked
                         : -1,
                         int(front_.items.size()));
  FeedTouch(io);
  return front;
}

void NhlEnhancementsDialog::FeedTouch(ImGuiIO& io) {
  menu_kbm::Keys keys;
  keys.gameplay = menu_kbm::MatchKeysActive();
  auto& b = keys.buttons;
  auto& triggers = keys.triggers;
  float wheel = 0.0f;
  static bool wait_release = false;
  static int click = 0;
  static double until = 0;
  // Same busy gate as the PC overlay: text being typed (chat box, an ImGui
  // text field) or the game's own lobby create/password form keeps the keys out.
  const bool busy = nhl::g_chat_typing.load(std::memory_order_relaxed) || io.WantTextInput ||
                    online::CurrentRoomForm() != online::RoomForm::None;
  g_mouse_tile = -1;
  if (busy || keys.gameplay) until = 0;
  auto publish = [&] {
    if (busy) wait_release = true;
    else if (!keys.Held()) wait_release = false;
    menu_kbm::Feed(keys, wheel, wait_release);
  };
  if (!busy && !keys.gameplay) {
    // The main menu selects an item in one move through its Y handler: point at
    // the item with select-only (online::PointAt), then a short Y.
    const auto select = [&](int index) {
      online::PointAt("?tile", index, true);
      click = kPadY;
      until = ImGui::GetTime() + .095;
    };
    if (const int index = menu_kbm::TakeSelectRequest(); index >= 0) select(index);
    if (!io.WantCaptureMouse && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      const bool title = menu_kbm::OnTitle() || menu_kbm::TitleOverlay() || menu_kbm::AwaitingPress();
      click = g_menu_enter.load() ? pointer.button : title ? kPadStart : kPadA;
      if (g_menu_enter.load() && menu_kbm::Enabled()) {
        if (pointer.session && !online::PickSession(pointer.session)) click = 0;
        if (pointer.query) online::PointAt(pointer.query, pointer.index);
      }
      static const bool logClicks = std::getenv("NHL_MENU_KBM_LOG") != nullptr;
      if (logClicks)
        REXLOG_INFO("[menu-kbm] tap x={} y={} action={} target={} row={}", io.MousePos.x,
                    io.MousePos.y, click, pointer.query ? pointer.query : "-", pointer.index);
      until = ImGui::GetTime() + .095;
    }
    if (ImGui::GetTime() < until) {
      b |= uint16_t(click);
      triggers |= click >> 16;
    }
    wheel = io.MouseWheel;
    // On a tile page the pointer selects as the controller does: moving it makes
    // the pointer the input, and the tile under it becomes the game's selection.
    bool& mouse_mode = g_mouse_mode;
    if (menu_kbm::TakePadActivity()) mouse_mode = false;
    else if (io.MouseDelta.x != 0 || io.MouseDelta.y != 0 || wheel != 0.0f) mouse_mode = true;
    const bool tiles = tile_navigation_ && front_.picked >= 0;
    if (mouse_mode && tiles) {
      g_rail_wheel += wheel;
      wheel = 0.0f;
    }
    if (mouse_mode && !io.WantCaptureMouse && tiles) {
      static int hover_selected = -1;
      if (pointer.query && std::string_view(pointer.query) == "?tile" && pointer.index >= 0) {
        g_mouse_tile = pointer.index;
        menu_kbm::SetLobbyFocus(false);
        if (front_.section == "MAIN MENU") {
          if (pointer.index != front_.picked && pointer.index != hover_selected &&
              ImGui::GetTime() >= until)
            select(hover_selected = pointer.index);
        } else if (pointer.index != front_.picked && menu_kbm::PulseIdle()) {
          wheel = pointer.index > front_.picked ? -1.0f : 1.0f;
        }
        if (pointer.index == front_.picked) hover_selected = -1;
      } else if (pointer.button == kPadY && !pointer.query) {
        menu_kbm::SetLobbyFocus(true);   // the LOBBY tile (no-op on pages without one)
      }
    }
  }
  publish();
}

}  // namespace nhl::ui

namespace nhl::ios {
namespace {

// The front end's ImGui dialog over the game's menus. The UI system owns the
// dialog and deletes it after Draw returns false (in a match).
class FrontEndDialog final : public rex::ui::DialogBase {
 public:
  bool Draw(ImGuiIO& io) override {
    if (nhl::menu_kbm::MatchKeysActive()) return false;
    ++g_frames_drawn;
    g_display[0] = io.DisplaySize.x;
    g_display[1] = io.DisplaySize.y;
    ApplyTouch(io);
    g_front_covering = host_.Tick(io);
    nhl::ios::SetOverlayTouchOnly(g_front_covering);
    return true;
  }

  void OnClose() override {
    g_registered = false;
    g_clear_touch = true;
    nhl::ios::SetOverlayTouchOnly(false);
    nhl::ios::SetOverlayTouchSink(nullptr);
  }

 private:
  nhl::ui::NhlEnhancementsDialog host_;
};

}  // namespace

// Off only when RINKSIDE_FRONTEND=0 (diag.env or setenv); read once, after
// PrepareInstallEnvironment has applied diag.env and before the first frame.
bool FrontEndEnabled() {
  static const bool enabled = [] {
    const char* v = std::getenv("RINKSIDE_FRONTEND");
    return !(v && *v && *v == '0');
  }();
  return enabled;
}

void UpdateFrontEnd(rex::ui::IUISystem& ui) {
  if (!FrontEndEnabled() || ui.IsHeadless()) return;
  if (g_clear_touch) {
    g_clear_touch = false;
    ClearTouch(ui.GetImGuiIO());
    REXLOG_INFO("[frontend] dialog removed");
  }
  if (g_registered) return;
  if (nhl::menu_kbm::MatchKeysActive()) return;
  static bool fonts_loaded = false;
  if (!fonts_loaded) {
    fonts_loaded = true;
    nhl::ui::LoadFrontFonts(ui.GetFonts());
    rinkside::SetDark(nhl::LoadMenuTheme() == nhl::kMenuDark);
  }
  ClearTouch(ui.GetImGuiIO());
  ui.AddDialog(std::make_unique<FrontEndDialog>());
  g_registered = true;
  g_frames_drawn = 0;
  g_front_covering = false;
  SetOverlayTouchSink(&FrontTouchSink);
  REXLOG_INFO("[frontend] dialog registered over the menus");
}

}  // namespace nhl::ios
