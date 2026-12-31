#include "online/client/match/private_roster.h"
#include "shared/renderer/core/nhl_overlay.h"
#include "shared/renderer/core/nhl_team_logo.h"

#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <rex/ui/imgui_drawer.h>
#include "shared/frontend/branding.h"
#include "online/client/social/chat.h"
#include "shared/frontend/modern_teams.h"
#include "shared/input/ps_buttons.h"
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <rex/chrono/clock.h>
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/ui/keybinds.h>


#include "online/client/ui/nhl_chat_overlay.h"
#include "shared/renderer/core/nhl_input_gate.h"
#include "online/client/ui/nhl_lobby_pictures.h"
#include "shared/renderer/core/nhl_present_pacing.h"
#include "online/client/ui/nhl_name_colors.h"
#include "online/client/ui/nhl_scorer_backgrounds.h"
#include "online/client/ui/nhl_level_badge.h"
#include "online/client/ui/nhl_scorer_banner.h"
#include "shared/renderer/core/nhl_settings.h"
#include "shared/renderer/core/nhl_keyboard.h"
#include "shared/renderer/core/rinkside_style.h"
#include "online/client/profile/account.h"
#include "shared/input/menu_kbm.h"
#include "online/client/network/online.h"
#include "shared/performance/frame_pacing.h"
#include "shared/app/language.h"
#include "online/client/match/live_score.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/observer.h"
#include "shared/diagnostics/menu_probe.h"
#include "online/client/lobby/lobby_pictures.h"
#include "shared/frontend/favorite_schedule.h"
#include "online/client/profile/name_tags.h"
#include "shared/performance/perf_mode.h"
#include "online/client/social/voice.h"
#include "online/client/match/forfeit.h"
#include "online/client/match/vote_kick.h"

namespace {
// Unfocused windows can be throttled by Windows and the GPU driver, so frame
// rate reports say whether the game had focus. (<windows.h> already comes in
// through the SDK headers above.)
bool GameHasFocus() {
  DWORD pid = 0;
  GetWindowThreadProcessId(GetForegroundWindow(), &pid);
  return pid == GetCurrentProcessId();
}
}  // namespace

// SDK GPU cvars driven by the cheap-win knobs. draw_resolution_scale_* are
// defined in the SDK texture cache and read at backend init (VulkanTextureCache::
// Create) — changing them live does NOT reallocate the internal buffers, so the
// supersampling slider is restart-required (labelled as such in the UI).
REXCVAR_DECLARE(int32_t, draw_resolution_scale_x);
REXCVAR_DECLARE(int32_t, anisotropic_override);
REXCVAR_DECLARE(int32_t, draw_resolution_scale_y);
REXCVAR_DECLARE(bool, vsync);

// Bilinear filtering for guest depth/shadow maps (SDK texture cache). Read
// per-draw, so toggling it takes effect immediately — no restart.
REXCVAR_DECLARE(bool, shadow_filter_linear);
// Extra depth-domain blur passes on depth/shadow maps (0..4). Read per texture
// upload, so it takes effect within a frame or two — no restart.
REXCVAR_DECLARE(int32_t, shadow_softness);

// NHL Legacy color-grade post-process cvars (defined in the SDK Vulkan command
// processor; applied in place on the guest-output image right after the swap
// gamma-apply). All hot-reloadable, so slider edits take effect on the next
// present. Defaults are identity, so the pass is a no-op until enabled.
REXCVAR_DECLARE(bool, present_grade_enable);
REXCVAR_DECLARE(double, present_grade_exposure);
REXCVAR_DECLARE(double, present_grade_contrast);
REXCVAR_DECLARE(double, present_grade_saturation);
REXCVAR_DECLARE(double, present_grade_brightness);
REXCVAR_DECLARE(double, present_grade_temperature);
REXCVAR_DECLARE(double, present_grade_tint);
REXCVAR_DECLARE(double, present_grade_tonemap);

// AMD FidelityFX present-time scaler cvars (UI/Presenter). These only exist when
// the SDK is built with REXGLUE_ENABLE_FIDELITYFX=ON — the same switch that
// defines REX_HAS_FIDELITYFX_SDK (exported as an interface compile-def), so this
// whole control surface compiles in lockstep with the SDK's capability.
#if defined(REX_HAS_FIDELITYFX_SDK)
REXCVAR_DECLARE(std::string, present_effect);
REXCVAR_DECLARE(double, present_cas_additional_sharpness);
REXCVAR_DECLARE(double, present_fsr_sharpness_reduction);
#endif

namespace nhl::ui {

// From nhl_rating_card.cpp: the exe's PNG resources and the rank icons.
void DrawRankIcon(ImDrawList* draw, int rank, ImVec2 center, float size, float alpha);

namespace {
// Archivo, as on the website and the launcher (shared/assets/branding/fonts, inside
// the exe); Segoe UI when the exe has none. The drawer's atlas bakes each font
// once, so text is baked at menu size and the bold one big (headings and numbers
// are drawn from it smaller, which stays sharp).
ImFont* g_menu_font = nullptr;      // regular: body text
ImFont* g_menu_semibold = nullptr;  // labels, buttons, tabs
// Controller X presses while the menu reads the pad (FeedGamepadNav); the scorer card picker equips on one.
std::atomic<uint32_t> g_pad_x_presses{0};
ImFont* g_menu_bold = nullptr;      // ExtraBold: headings, big numbers
// This backend builds the atlas once. Keep the source glyphs close to
// the displayed sizes so small capitals retain their counters.
ImFont* g_front_bold = nullptr;
ImFont* g_front_caption = nullptr;
ImFont* g_front_display = nullptr;
ImFont* g_front_matchup = nullptr;
constexpr float kBoldBakeSize = 56.0f;

// The menu is laid out for a 1080p window and grows with taller ones.
constexpr float kMenuFontSize = 19.0f;
float g_menu_scale = 1.0f;
float U(float v) { return v * g_menu_scale; }

// Standard XInput button bits (mirror rex::input::X_INPUT_GAMEPAD_*); the app
// fills PadState::buttons with these same values.
constexpr uint16_t kPadDpadUp = 0x0001;
constexpr uint16_t kPadDpadDown = 0x0002;
constexpr uint16_t kPadDpadLeft = 0x0004;
constexpr uint16_t kPadDpadRight = 0x0008;
constexpr uint16_t kPadStart = 0x0010;
constexpr uint16_t kPadBack = 0x0020;
constexpr uint16_t kPadLShoulder = 0x0100;
constexpr uint16_t kPadRShoulder = 0x0200;
constexpr uint16_t kPadGuide = 0x0400;
constexpr uint16_t kPadA = 0x1000;
constexpr uint16_t kPadB = 0x2000;
constexpr uint16_t kPadX = 0x4000;
constexpr uint16_t kPadY = 0x8000;

// Whether Windows' apps use the dark theme (the menu's "System" choice). Light
// when the setting is missing (older Windows, Wine).
bool SystemPrefersDark() {
  DWORD value = 1, size = sizeof(value);
  if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                   L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS) {
    return false;
  }
  return value == 0;
}

// A font from the exe's resources. The resource stays mapped, so the atlas
// reads it in place.
ImFont* ResourceFont(ImFontAtlas* atlas, int resource, float size) {
  HMODULE module = GetModuleHandleW(nullptr);
  HRSRC found = FindResourceW(module, MAKEINTRESOURCEW(resource), MAKEINTRESOURCEW(10));  // RT_RCDATA
  if (!found) return nullptr;
  const DWORD length = SizeofResource(module, found);
  void* data = LockResource(LoadResource(module, found));
  if (!data || !length) return nullptr;
  ImFontConfig config;
  config.FontDataOwnedByAtlas = false;
  config.OversampleH = 2;
  config.OversampleV = 2;
  return atlas->AddFontFromMemoryTTF(data, int(length), size, &config, atlas->GetGlyphRangesDefault());
}

// The game dims behind the open menu, and the panel casts a soft shadow.
void DrawBackdrop(const ImGuiIO& io, ImVec2 pos, ImVec2 size, float t) {
  ImDrawList* bg = ImGui::GetBackgroundDrawList();
  bg->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, int(115 * t)));
  for (int i = 0; i < 8; ++i) {
    const float g = U(3.0f + float(i) * 5.0f);
    bg->AddRectFilled(ImVec2(pos.x - g, pos.y - g + U(12)), ImVec2(pos.x + size.x + g, pos.y + size.y + g + U(12)),
                      IM_COL32(0, 0, 0, int(9 * t)), U(24) + g);
  }
}

// A setting: its name (and a line of help) on the left, its control on the
// right, centred on the text. RowBegin leaves the cursor where the control goes,
// `control_w` wide; RowEnd draws the hairline under the row.
void RowBegin(const char* label, const char* help, float control_w, bool restart = false) {
  const float x0 = ImGui::GetCursorPosX();
  const float avail = ImGui::GetContentRegionAvail().x;
  const float top = ImGui::GetCursorPosY();
  ImGui::BeginGroup();
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(U(10), U(3)));
  ImGui::PushFont(g_menu_semibold, 0.0f);
  ImGui::TextUnformatted(label);
  ImGui::PopFont();
  if (restart) {
    ImGui::SameLine(0, U(10));
    rinkside::Chip("Restart", rinkside::P().warn);
  }
  if (help && help[0]) {
    ImGui::PushTextWrapPos(x0 + avail - control_w - U(36));
    rinkside::Note(help);
    ImGui::PopTextWrapPos();
  }
  ImGui::PopStyleVar();
  ImGui::EndGroup();
  const float h = ImGui::GetItemRectSize().y;
  ImGui::SameLine(x0 + avail - control_w);
  ImGui::SetCursorPosY(top + std::max(0.0f, (h - ImGui::GetFrameHeight()) * 0.5f));
  ImGui::SetNextItemWidth(control_w);
}

void RowEnd() {
  ImGui::Dummy(ImVec2(0, U(2)));
  rinkside::Rule();
  ImGui::Dummy(ImVec2(0, U(2)));
}

// How wide the switch is (rinkside::Toggle), for RowBegin.
float ToggleWidth() { return std::round(std::round(ImGui::GetFontSize() * 1.5f) * 1.68f); }

// The height a person row's buttons line up at (PersonBegin sets it).
float g_person_buttons_y = 0;

// The next button in a person row: beside the last, at the same height.
void NextButton() {
  ImGui::SameLine();
  ImGui::SetCursorPosY(g_person_buttons_y);
}

// One person: a round initial, their name and what they're doing. Leaves the
// cursor at the right for `buttons_w` of buttons, centred on the row, and
// returns the row's top for PersonEnd.
float PersonBegin(const std::string& name, const std::string& status, const ImVec4& status_color, bool online,
                 bool dim, float buttons_w) {
  const rinkside::Palette& p = rinkside::P();
  const float x0 = ImGui::GetCursorPosX(), avail = ImGui::GetContentRegionAvail().x;
  const float top = ImGui::GetCursorPosY(), size = U(40);
  rinkside::Avatar(name.c_str(), online, dim, size);
  ImGui::SameLine(0, U(14));
  ImGui::SetCursorPosY(top + U(1));
  ImGui::BeginGroup();
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
  ImGui::PushFont(g_menu_semibold, 0.0f);
  ImGui::PushStyleColor(ImGuiCol_Text, dim ? p.ink2 : p.ink);
  ImGui::TextUnformatted(name.c_str());
  ImGui::PopStyleColor();
  ImGui::PopFont();
  if (!status.empty()) {
    ImGui::PushFont(nullptr, ImGui::GetFontSize() * 0.82f);
    ImGui::PushStyleColor(ImGuiCol_Text, status_color);
    ImGui::TextUnformatted(status.c_str());
    ImGui::PopStyleColor();
    ImGui::PopFont();
  }
  ImGui::PopStyleVar();
  ImGui::EndGroup();
  if (buttons_w > 0) {
    ImGui::SameLine(x0 + avail - buttons_w);
    g_person_buttons_y = std::round(top + (size - rinkside::ButtonHeight()) * 0.5f);
    ImGui::SetCursorPosY(g_person_buttons_y);
  }
  return top;
}

// The row after a person: their line ends here.
void PersonEnd(float top_before) {
  const float bottom = top_before + U(40) + U(10);
  if (ImGui::GetCursorPosY() < bottom) ImGui::SetCursorPosY(bottom);
}

// How wide a pill button is (rinkside::Button, not Primary) for this label.
float PillWidth(const char* label) { return rinkside::ButtonWidth(label); }
constexpr int kInviteRows = 7;  // invite list rows on screen; it scrolls past that
}  // namespace

NhlEnhancementsDialog::NhlEnhancementsDialog(rex::ui::ImGuiDrawer* drawer,
                                             std::function<PadState()> poll_pad,
                                             std::function<PerfSnapshot()> perf,
                                             std::function<void()> on_exit,
                                             std::function<void(int)> set_display_mode,
                                             std::function<int()> display_mode,
                                             std::function<void(int, int)> set_window_size,
                                             ITunableStore* tunables,
                                             std::function<void()> dev_scan_stick_list)
    : rex::ui::ImGuiDialog(drawer),
      poll_pad_(std::move(poll_pad)),
      perf_(std::move(perf)),
      on_exit_(std::move(on_exit)),
      set_display_mode_(std::move(set_display_mode)),
      display_mode_(std::move(display_mode)),
      set_window_size_(std::move(set_window_size)),
      tunables_(tunables),
      dev_scan_stick_list_(std::move(dev_scan_stick_list)) {
  // Keyboard fallback toggle. Backed by a "Keybinds" cvar so it is rebindable
  // and appears in the SDK settings overlay (F4). The base ReXApp::OnKeyDown
  // dispatches registered binds via ProcessKeyEvent.
  rex::ui::RegisterBind("bind_nhl_overlay", "F1",
                        "Toggle NHL enhancements overlay",
                        [this] { visible_ = !visible_; });
  // Windowed <-> the fullscreen kind last used (borderless or fullscreen), live
  // and remembered (as the Display combo below).
  rex::ui::RegisterBind("bind_nhl_fullscreen", "F11", "Toggle fullscreen", [this] {
    if (!set_display_mode_ || !display_mode_) return;
    set_display_mode_(display_mode_() == nhl::kWindowed ? nhl::LoadFullscreenKind() : nhl::kWindowed);
  });
  show_fps_ = nhl::LoadShowFps(/*fallback=*/true);
  theme_ = nhl::LoadMenuTheme();
  full_menu_ = nhl::LoadBool("fullscreen_menu", false);
  // Rigs that drive the RinkSide menu (tools/e2e/otp_match.ps1, three_humans.ps1) share one exe
  // folder and its ini: NHL_FULLSCREEN_MENU=1|0 sets the menu for this copy only.
  if (const char* v = std::getenv("NHL_FULLSCREEN_MENU"); v && *v) full_menu_ = *v == '1';
  nhl::lobby_pictures::CaptureMenu(full_menu_);
  menu_scale_ = nhl::LoadMenuScale();
  chat_theme_ = nhl::LoadChatTheme();
  chat_scale_ = nhl::LoadChatScale();
  chat_opacity_ = nhl::LoadChatOpacity();
  nhl::LoadMenuPlace(menu_place_);
  show_ping_ = nhl::LoadShowPing();
  hud_corner_ = nhl::LoadHudCorner();
  hud_box_ = nhl::LoadHudBox();
  hud_details_ = nhl::LoadHudDetails();
  rex::ui::RegisterBind("bind_nhl_fps_counter", "F2", "Toggle FPS counter", [this] {
    show_fps_ = !show_fps_;
    nhl::SaveShowFps(show_fps_);
  });
}

void NhlEnhancementsDialog::UpdatePresentStats() {
  const auto now = std::chrono::steady_clock::now();
  if (present_window_start_ == std::chrono::steady_clock::time_point{}) {
    present_window_start_ = now;
    last_present_ = now;
  }
  // The window is also repainted without a new game frame (UI redraws), so a
  // present counts as a frame only when the game has swapped since the last
  // counted one.
  ++present_window_paints_;
  const uint64_t swaps = perf_ ? perf_().swaps_live : 0;
  static uint32_t probe_paints = 0;  // repaints that showed the same swap again
  if (swaps != last_present_swaps_ || !perf_) {
    nhl::menu_probe::Log("present {} {}", swaps, probe_paints);
    probe_paints = 0;
    last_present_swaps_ = swaps;
    nhl::graphics::NotePresentedSwap(swaps);
    const double frame_ms =
        std::chrono::duration<double, std::milli>(now - last_present_).count();
    last_present_ = now;
    present_window_max_ms_ = std::max(present_window_max_ms_, frame_ms);
    ++present_window_frames_;
  } else {
    ++probe_paints;
  }
  const double elapsed = std::chrono::duration<double>(now - present_window_start_).count();
  if (elapsed >= 1.0) {
    presented_fps_ = double(present_window_frames_) / elapsed;
    repaint_fps_ = double(present_window_paints_) / elapsed;
    presented_max_ms_ = present_window_max_ms_;
    REXLOG_INFO("[nhl-present] fps={:.1f} max_ms={:.1f} paints={:.1f} focus={}", presented_fps_,
                presented_max_ms_, repaint_fps_, GameHasFocus() ? 1 : 0);
    present_window_start_ = now;
    present_window_frames_ = 0;
    present_window_paints_ = 0;
    present_window_max_ms_ = 0.0;
  }
}

// The corner readout: FPS, the ping (to the server, or to the other player of a peer-to-peer
// match: CounterPingMs), and (optional) frame-time
// details. Plain text with a shadow by default, drawn behind the menus so it
// never covers them; a box behind it is an option.
void NhlEnhancementsDialog::DrawFpsCounter(ImGuiIO& io) {
  struct Line {
    std::string text;
    ImU32 color;
  };
  // Rebuilt only when what it shows can have changed: the 1 s FPS window, the ping or the options.
  static std::vector<Line> lines;
  static std::chrono::steady_clock::time_point built_window;
  static int built_ping = -3, built_flags = -1;
  const int ping = show_ping_ ? nhl::online::CounterPingMs() : -1;
  const int flags = (show_fps_ ? 1 : 0) | (hud_details_ ? 2 : 0) | (show_ping_ ? 4 : 0);
  if (built_window != present_window_start_ || built_ping != ping || built_flags != flags) {
    built_window = present_window_start_;
    built_ping = ping;
    built_flags = flags;
    lines.clear();
    const ImU32 dim = IM_COL32(205, 212, 222, 200);
    if (show_fps_ && presented_fps_ > 0.0) {
      // Green at or above 144, amber from 60, red below.
      const ImU32 color = presented_fps_ >= 143.0  ? IM_COL32(115, 242, 115, 255)
                          : presented_fps_ >= 59.0 ? IM_COL32(255, 209, 89, 255)
                                                   : IM_COL32(255, 115, 102, 255);
      lines.push_back({fmt::format("{:.0f} FPS", presented_fps_), color});
      if (hud_details_) {
        lines.push_back({fmt::format("slowest {:.1f} ms", presented_max_ms_), dim});
        const PerfSnapshot p = perf_ ? perf_() : PerfSnapshot{};
        if (p.valid && p.frames_total > 0) {
          lines.push_back({fmt::format("game {:.0f} fps, {:.0f} draws", p.fps, p.draws_per_frame), dim});
        }
      }
    }
    if (show_ping_) {
      if (ping >= 0) {
        const ImU32 color = ping < 80    ? IM_COL32(115, 242, 115, 255)
                            : ping < 150 ? IM_COL32(255, 209, 89, 255)
                                         : IM_COL32(255, 115, 102, 255);
        lines.push_back({fmt::format("Ping {} ms", ping), color});
      } else if (ping == -2) {
        lines.push_back({"Ping: no answer", IM_COL32(255, 115, 102, 255)});
      }
    }
  }
  if (lines.empty()) return;

  ImFont* font = ImGui::GetFont();
  const float size = ImGui::GetFontSize();
  const float gap = 2.0f, margin = 12.0f, pad = hud_box_ ? 7.0f : 0.0f;
  float width = 0.0f, height = 0.0f;
  for (const Line& l : lines) {
    width = std::max(width, font->CalcTextSizeA(size, FLT_MAX, 0.0f, l.text.c_str()).x);
    height += size + gap;
  }
  height -= gap;
  const bool right = hud_corner_ == nhl::kHudTopRight || hud_corner_ == nhl::kHudBottomRight;
  const bool bottom = hud_corner_ == nhl::kHudBottomLeft || hud_corner_ == nhl::kHudBottomRight;
  const float x0 = right ? io.DisplaySize.x - margin - pad * 2 - width : margin;
  const float y0 = bottom ? io.DisplaySize.y - margin - pad * 2 - height : margin;
  ImDrawList* draw = ImGui::GetBackgroundDrawList();
  if (hud_box_) {
    draw->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + width + pad * 2, y0 + height + pad * 2),
                        IM_COL32(10, 14, 20, 150), 6.0f);
  }
  float y = y0 + pad;
  for (const Line& l : lines) {
    // Lines line up on the side of the screen edge they sit against.
    const float w = font->CalcTextSizeA(size, FLT_MAX, 0.0f, l.text.c_str()).x;
    const float x = right ? x0 + pad + width - w : x0 + pad;
    if (!hud_box_) draw->AddText(font, size, ImVec2(x + 1.0f, y + 1.0f), IM_COL32(0, 0, 0, 190), l.text.c_str());
    draw->AddText(font, size, ImVec2(x, y), l.color, l.text.c_str());
    y += size + gap;
  }
}

NhlEnhancementsDialog::~NhlEnhancementsDialog() {
  menu_kbm::ReserveButtons(0);
  menu_kbm::SetTitleOverlay(false);
  menu_kbm::SetTileNavigation(false);
  menu_kbm::RequestArena(false);
  nhl::lobby_pictures::CaptureMenu(false);
  rex::ui::UnregisterBind("bind_nhl_overlay");
  rex::ui::UnregisterBind("bind_nhl_fullscreen");
  rex::ui::UnregisterBind("bind_nhl_fps_counter");
  // Never leave the guest with input blocked if we're torn down while open.
  nhl::g_block_guest_input.store(false, std::memory_order_relaxed);
}

void NhlEnhancementsDialog::FeedGamepadNav(ImGuiIO& io, const PadState& pad) {
  // ImGui reads these from its input queue on the next NewFrame() (one frame of
  // latency, imperceptible). Feed digital buttons at level (ImGui derives edges)
  // and the left stick as analog so nav movement + slider tweaking both work.
  // ImGui face-button naming is positional: FaceDown = bottom = Xbox A (activate),
  // FaceRight = right = Xbox B (cancel).
  io.AddKeyEvent(ImGuiKey_GamepadDpadUp, (pad.buttons & kPadDpadUp) != 0);
  io.AddKeyEvent(ImGuiKey_GamepadDpadDown, (pad.buttons & kPadDpadDown) != 0);
  io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, (pad.buttons & kPadDpadLeft) != 0);
  io.AddKeyEvent(ImGuiKey_GamepadDpadRight, (pad.buttons & kPadDpadRight) != 0);
  io.AddKeyEvent(ImGuiKey_GamepadFaceDown, (pad.buttons & kPadA) != 0);
  io.AddKeyEvent(ImGuiKey_GamepadFaceRight, (pad.buttons & kPadB) != 0);
  // X is not ImGui's: there a tap toggles the menu layer, which jumps focus to the tab bar. Here X
  // equips the scorer card on view (Profile tab, scorer_card_picker), from this rising edge.
  {
    static bool was_x = false;
    const bool x = (pad.buttons & kPadX) != 0;
    if (x && !was_x) g_pad_x_presses.fetch_add(1, std::memory_order_relaxed);
    was_x = x;
  }
  io.AddKeyEvent(ImGuiKey_GamepadFaceUp, (pad.buttons & kPadY) != 0);
  io.AddKeyEvent(ImGuiKey_GamepadL1, (pad.buttons & kPadLShoulder) != 0);
  io.AddKeyEvent(ImGuiKey_GamepadR1, (pad.buttons & kPadRShoulder) != 0);
  io.AddKeyEvent(ImGuiKey_GamepadStart, (pad.buttons & kPadStart) != 0);
  io.AddKeyEvent(ImGuiKey_GamepadBack, (pad.buttons & kPadBack) != 0);

  // Left stick -> directional analog nav (deadzoned). Each direction is a
  // separate 0..1 magnitude key.
  constexpr float kDeadzone = 0.25f;
  auto analog = [&io](ImGuiKey key, float v) {
    const float m = v > kDeadzone ? v : 0.0f;
    io.AddKeyAnalogEvent(key, m > 0.0f, m);
  };
  analog(ImGuiKey_GamepadLStickLeft, -pad.lx);
  analog(ImGuiKey_GamepadLStickRight, pad.lx);
  analog(ImGuiKey_GamepadLStickUp, pad.ly);
  analog(ImGuiKey_GamepadLStickDown, -pad.ly);
}

#include "shared/renderer/core/nhl_frontend.inc"

static int ScorebugClub(std::string_view abbreviation) {
  // The scorebug's short forms of the clubs list's abbreviations.
  static constexpr std::pair<std::string_view, std::string_view> kShort[] = {
      {"LA", "LAK"}, {"SJ", "SJS"}, {"TB", "TBL"}, {"NJ", "NJD"}, {"ARI", "UTA"}, {"PHX", "UTA"}, {"VEG", "VGK"}};
  for (const auto& [short_form, full] : kShort)
    if (abbreviation == short_form) abbreviation = full;
  return ClubIndex(abbreviation);
}

std::string TeamLogoPath(std::string_view abbreviation) { return ClubLogo(ScorebugClub(abbreviation)); }

std::string TeamNickname(std::string_view abbreviation) {
  const int club = ScorebugClub(abbreviation);
  return club < 0 ? std::string() : std::string(kClubNames[club]);
}

// Set each frame before FeedKeys: a controller button or stick is in use.
static bool g_pad_touched = false;

void NhlEnhancementsDialog::FeedKeys(ImGuiIO& io, bool ours) {
  using namespace rex::input;
  menu_kbm::Keys keys;
  keys.gameplay = menu_kbm::MatchKeysActive();
  auto& b = keys.buttons;
  auto& triggers = keys.triggers;
  float wheel = 0.0f;
  // Keys still held from the chat box, the lobby name/password form or this menu (Esc that
  // closed it) wait for a release.
  static bool wait_release = false;
  const bool busy = ours || !GameHasFocus() || (keys.gameplay && observer::Active()) ||
                    nhl::g_chat_typing.load(std::memory_order_relaxed) || io.WantTextInput ||
                    nhl::online::CurrentRoomForm() != nhl::online::RoomForm::None;
  static int click = 0;
  static double until = 0;
  g_mouse_tile = -1;
  if (busy || keys.gameplay) until = 0;
  auto publish = [&] {
    if (busy) wait_release = true;
    else if (!keys.Held()) wait_release = false;
    menu_kbm::Feed(keys, wheel, wait_release);
  };
  if (!busy) {
    // ImGui's key state alone can stay down: the SDK window passes WM_KEYUP but not WM_SYSKEYUP,
    // so a key let go while Alt is held (or while another window has focus) never comes up, and
    // its button would be held on controller 1 for good (the real pad's press of it then never
    // reaches the game). A key counts only while Windows also says it is down; a stale one is
    // let go in ImGui too.
    auto key = [&io](ImGuiKey k, int vk) {
      if (!ImGui::IsKeyDown(k)) return false;
      if (GetAsyncKeyState(vk) & 0x8000) return true;
      io.AddKeyEvent(k, false);
      return false;
    };
    if (keys.gameplay) {
      match_keys::Read(keys, [&](ImGuiKey k, int vk) {
        return !(k == ImGuiKey_Tab && io.KeyAlt) && key(k, vk);
      });
      publish();
      return;
    }
    if (key(ImGuiKey_UpArrow, VK_UP) || key(ImGuiKey_W, 'W')) b |= X_INPUT_GAMEPAD_DPAD_UP;
    if (key(ImGuiKey_DownArrow, VK_DOWN) || key(ImGuiKey_S, 'S')) b |= X_INPUT_GAMEPAD_DPAD_DOWN;
    if (key(ImGuiKey_LeftArrow, VK_LEFT) || key(ImGuiKey_A, 'A')) b |= X_INPUT_GAMEPAD_DPAD_LEFT;
    if (key(ImGuiKey_RightArrow, VK_RIGHT) || key(ImGuiKey_D, 'D')) b |= X_INPUT_GAMEPAD_DPAD_RIGHT;
    if (g_menu_enter.load()) {
      if (key(ImGuiKey_Enter,VK_RETURN) || key(ImGuiKey_KeypadEnter,VK_RETURN)) b |= kPadA;
      if (key(ImGuiKey_I,'I')) b |= X_INPUT_GAMEPAD_LEFT_THUMB;
      if (key(ImGuiKey_H,'H')) b |= kPadBack;
    }
    if (key(ImGuiKey_Space, VK_SPACE)) b |= X_INPUT_GAMEPAD_A;
    if (key(ImGuiKey_Escape, VK_ESCAPE) || key(ImGuiKey_Backspace, VK_BACK)) b |= X_INPUT_GAMEPAD_B;
    if (key(ImGuiKey_X, 'X')) b |= X_INPUT_GAMEPAD_X;
    if (key(ImGuiKey_Y, 'Y')) b |= X_INPUT_GAMEPAD_Y;
    if (key(ImGuiKey_Q, 'Q')) b |= X_INPUT_GAMEPAD_LEFT_SHOULDER;
    if (key(ImGuiKey_E, 'E')) b |= X_INPUT_GAMEPAD_RIGHT_SHOULDER;
    if (key(ImGuiKey_1, '1') || key(ImGuiKey_PageUp, VK_PRIOR)) triggers |= 1;
    if (key(ImGuiKey_3, '3') || key(ImGuiKey_PageDown, VK_NEXT)) triggers |= 2;
    if (!g_menu_enter.load() && key(ImGuiKey_Tab, VK_TAB)) b |= kPadStart;
    // PRESS START takes any key (not modifiers, so Alt+Tab is safe, nor F-keys: F1 is this menu).
    if (nhl::menu_kbm::OnTitle() || nhl::menu_kbm::TitleOverlay() || nhl::menu_kbm::AwaitingPress())
      for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) {
        const ImGuiKey kk = ImGuiKey(k);
        if ((kk >= ImGuiKey_F1 && kk <= ImGuiKey_F24) || (kk >= ImGuiKey_LeftCtrl && kk <= ImGuiKey_RightSuper) ||
            (kk >= ImGuiKey_GamepadStart && kk <= ImGuiKey_GamepadRStickDown) || kk >= ImGuiKey_MouseLeft)
          continue;
        if (ImGui::IsKeyDown(kk)) b |= X_INPUT_GAMEPAD_START;
      }
    // The main menu selects an item in one move through its Y handler: point at the item with
    // select-only (online::PointAt), then a short Y. A mapped direction (menu_kbm) or the hovered
    // tile (below) asks for it, so no item between is stepped through.
    const uint16_t keyBits = b;   // the keys alone, before the mouse and our own pulses
    const auto select = [&](int index) {
      online::PointAt("?tile", index, true);
      click = kPadY;
      until = ImGui::GetTime() + .095;
    };
    if (const int index = menu_kbm::TakeSelectRequest(); index >= 0) select(index);
    if (!io.WantCaptureMouse) {
      // Same for the mouse buttons (GetAsyncKeyState follows the swapped-buttons setting).
      if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        click = g_menu_enter.load() ? pointer.button : kPadA;
        if (g_menu_enter.load() && menu_kbm::Enabled()) {
          if (pointer.session && !online::PickSession(pointer.session)) click = 0;
          if (pointer.query) online::PointAt(pointer.query,pointer.index);
        }
        static const bool logClicks = std::getenv("NHL_MENU_KBM_LOG") != nullptr;
        if (logClicks) REXLOG_INFO("[menu-kbm] click x={} y={} action={} target={} row={}",
            io.MousePos.x,io.MousePos.y,click,pointer.query ? pointer.query : "-",pointer.index);
        until = ImGui::GetTime()+.095;
      }
      if (ImGui::GetTime()<until) {
        b |= uint16_t(click);
        triggers |= click >> 16;
      }
      if (ImGui::IsMouseDown(ImGuiMouseButton_Right) && (GetAsyncKeyState(VK_RBUTTON) & 0x8000)) b |= X_INPUT_GAMEPAD_B;
      wheel = io.MouseWheel;
    }
    // On a tile page the pointer selects as the controller does: moving it makes the mouse the
    // input, and the tile under it becomes the game's selection (red, raised), one step at a
    // time; a key or controller press hands selection back until the mouse moves again.
    bool& mouse_mode = g_mouse_mode;
    // TakePadActivity: the game's own controller read (the overlay's poll does not see every pad).
    if (menu_kbm::TakePadActivity() || keyBits || g_pad_touched) mouse_mode = false;
    else if (io.MouseDelta.x != 0 || io.MouseDelta.y != 0 || wheel != 0.0f) mouse_mode = true;
    const bool tiles = tile_navigation_ && front_.picked >= 0;
    // The wheel scrolls the strip itself (FrontCanvas::strip), never the game's selection.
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
          if (pointer.index != front_.picked && pointer.index != hover_selected && ImGui::GetTime() >= until)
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

void NhlEnhancementsDialog::OnDraw(ImGuiIO& io) {
  // Runs every presented frame (the dialog is always registered), so this is
  // also where frames reaching the screen are counted.
  UpdatePresentStats();
  // Another program in front (alt-tabbed, same monitor): the pointer is not ours. ImGui still
  // tracks the cursor over the game's window, so hover, clicks and the wheel would act on the
  // menus behind; blank them for this frame's queries.
  if (!GameHasFocus()) {
    io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
    io.MouseWheel = io.MouseWheelH = 0.0f;
    for (int b = 0; b < IM_ARRAYSIZE(io.MouseDown); ++b) {
      io.MouseDown[b] = io.MouseClicked[b] = io.MouseReleased[b] = io.MouseDoubleClicked[b] = false;
      io.MouseClickedCount[b] = 0;
    }
  }
  // The theme for everything drawn in RinkSide's look (the chat box too), open or not.
  ApplyTheme();
  if (show_fps_ || show_ping_) DrawFpsCounter(io);
  // Poll the pad and toggle on the Guide/PS button's rising edge — this works
  // while hidden, so the button both opens AND closes the overlay.
  PadState pad;
  if (poll_pad_) {
    pad = poll_pad_();
    const bool guide = (pad.buttons & kPadGuide) != 0;
    if (guide && !prev_guide_) {
      visible_ = !visible_;
      REXLOG_INFO("[overlay] menu {} by the Guide button", visible_ ? "open" : "shut");  // rigs
      if (!visible_) {
        confirm_exit_ = false;  // reset the exit confirm when closing
      }
    }
    prev_guide_ = guide;
  }
  // ImGui discards queued gamepad events unless the backend reports a pad.
  if (pad.connected) {
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
  } else {
    io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
  }
  // Block the guest's controller input while the overlay or one of its prompts is
  // open (the game keeps running but ignores the pad — see shared/input/input_block.cpp).
  // Keep input blocked until the button used to close settings is released.
  if (visible_ && was_visible_ && full_settings_ && !io.WantTextInput &&
      !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup) &&
      (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
    visible_ = false;
    confirm_exit_ = false;
  }
  // Join or Spectate, pressed on the Lobbies page, has worked: out of its way. The position chooser is
  // drawn over this menu, which would take the controller from it.
  const bool spectating = nhl::observer::Active();
  if ((spectating && !was_spectating_) || (spectating && nhl::midjoin::Seats().pick >= 0)) {
    visible_ = false;
    confirm_exit_ = false;
  }
  was_spectating_ = spectating;
  // A mode switch can briefly change present interval before the next menu
  // publishes its fields. DrawFrontEnd keeps the last page through that gap
  // and clears itself once gameplay or GM Connected takes over.
  const bool eligible = full_menu_ && !nhl::online::GmcIce();
  const auto boot = menu_kbm::Boot();
  menu_kbm::SetTitleOverlay(eligible && !visible_ && boot != menu_kbm::BootScreen::Finished &&
                            boot != menu_kbm::BootScreen::Language);
  if (!eligible) front_ = {};
  // Keep the opaque page underneath the invite picker, including on button release.
  tile_navigation_ = false;
  pointer = {};
  const bool front = eligible && DrawFrontEnd(io, !visible_);
  const int native_players = !full_menu_ && !nhl::frame_pacing::InGameplay() &&
      nhl::online::OnlineTeamPlay() && nhl::online::LobbySessionClubRules() == 1
      ? nhl::online::NativeFormatPlayers() : 0;
  if (native_players)
    nhl::online::SetFormatBoard(native_players);
  else if (!front || !front_.online || front_.online->screen != "SIDE SELECT" || front_.rink_started >= 0)
    nhl::online::SetFormatBoard(0);
  nhl::online::ShowRoomGrid(front && front_.online && SessionRoom(front_.online->screen), eligible);
  menu_kbm::RequestArena(front && !visible_ && front_.rink_started >= 0);
  // Menu clock: while the RinkSide menu covers the native one, the native menu's fades,
  // timers and script steps run on a faster guest clock (title, loading, every menu page),
  // so pages arrive several times sooner and nobody sees the sped-up animations. Never in a
  // match or its intro, nor in a game session's pages (lobby, Side Select), where other
  // players share timers. NHL_MENU_CLOCK=<x> sets the speed (default 4; 1 turns it off).
  {
    static const double menu_clock = [] {
      const char* v = std::getenv("NHL_MENU_CLOCK");
      return v ? std::atof(v) : 4.0;
    }();
    if (menu_clock > 1.0) {
      const std::string& page = front_.online ? front_.online->screen : std::string();
      const bool session = page == "SIDE SELECT" || page == "TEAM PLAY LOBBY" || page == "DROP-IN LOBBY";
      const bool fast = front && !visible_ && !nhl::frame_pacing::InGameplay() && front_.rink_started < 0 &&
                        !session && menu_kbm::MatchLoading() == menu_kbm::MatchPhase::None;
      static const int repeat = [] {
        const char* v = std::getenv("NHL_MENU_REPEAT");
        return v ? std::atoi(v) : 4;
      }();
      menu_kbm::SetMenuRepeat(fast ? repeat : 1);
      static bool was_fast = false;
      if (fast != was_fast) {
        rex::chrono::Clock::set_guest_time_scalar(fast ? menu_clock : 1.0);
        REXLOG_INFO("[menu-clock] guest clock x{}", fast ? menu_clock : 1.0);
        was_fast = fast;
      }
    }
  }
  static const bool trace_front = std::getenv("NHL_FRONT_TRACE") != nullptr;
  if (trace_front) {
    static int last = -1;
    const int state = !eligible ? 0 : !front ? 1 : visible_ ? 2 : tile_navigation_ ? 3 : front_.online ? 4 : 5;
    if (last != state) REXLOG_INFO("[front-coverage] {} gameplay={}", state, nhl::frame_pacing::InGameplay());
    last = state;
  }
  const auto form = online::CurrentRoomForm();
  const bool editing = eligible && form != online::RoomForm::None;
  if (front_art_ && !visible_) {
    FrontCanvas editor{*front_art_};
    DrawLobbyForm(editor,eligible ? form : online::RoomForm::None,pad.buttons & ~previous_buttons_,front_.user,front || !eligible);
  }
  if (const auto status = online::custom::Status(); !status.empty()) {
    auto* dl = ImGui::GetForegroundDrawList();
    const float scale = io.DisplaySize.y / 720.f;
    const float size = 18.f * scale;
    const float w = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0, status.c_str()).x;
    const float left = (io.DisplaySize.x - w) * .5f;
    dl->AddRectFilled({left-16*scale, 8*scale}, {left+w+16*scale, 46*scale}, IM_COL32(8, 14, 22, 240));
    dl->AddText(ImGui::GetFont(), size, {left, 18*scale}, IM_COL32_WHITE, status.c_str());
  }
  const bool prompt = editing || (!visible_ && (DrawInvitePicker(io, pad) || DrawInvitePrompt(io, pad)));
  // These shortcuts belong only to recognized interactive pages. Reserve
  // them at the guest input boundary before the first press can leak through.
  const uint16_t pressed = pad.buttons & ~previous_buttons_;
  previous_buttons_ = pad.buttons;
  const bool interactive = front && (tile_navigation_ || front_.online) && front_.rink_started < 0 &&
                           front_.dialog.empty() && !nhl::frame_pacing::InGameplay();
  g_menu_enter.store(front && (tile_navigation_ || front_.online || !front_.dialog.empty()) && front_.rink_started < 0);
  const bool host = (interactive || native_players > 0) && nhl::online::FormatHost();
  if (native_players && host) {
    if (!front_art_) front_art_ = std::make_shared<FrontArt>();
    front_art_->drawer = imgui_drawer();
  }
  // Back opens the game's manual from the mode tiles; RinkSide's menus have no use for it there.
  menu_kbm::ReserveButtons((interactive ? kPadStart : 0) |
                           (host || (interactive && tile_navigation_) ? kPadBack : 0));
  if (!host || prompt || visible_) setup_open_ = false;
  if (front_art_ && !prompt && !nhl::g_chat_typing.load() && !io.WantTextInput && !wait_for_release_) {
    FrontCanvas c{*front_art_};
    auto hit = [&](float x, float y, float w, float h) {
      return ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
             ImGui::IsMouseHoveringRect(c.at(x,y),c.at(x+w,y+h),false);
    };
    if (setup_open_) {
      const bool apply = (pressed & kPadA) || ImGui::IsKeyPressed(ImGuiKey_Enter,false) ||
                         ImGui::IsKeyPressed(ImGuiKey_Space,false) || hit(508,447,176,65);
      if ((pressed & (kPadB | kPadBack)) || ImGui::IsKeyPressed(ImGuiKey_Escape,false) || ImGui::IsMouseClicked(1) || hit(804,447,163,65)) {
        setup_open_ = false;
      } else if (apply && nhl::online::RequestFormat(setup_choice_)) {
        setup_open_ = false;
      } else {
        const int axis = pad.lx < -.55f ? -1 : pad.lx > .55f ? 1 : 0;
        int dir = axis != setup_axis_ ? axis : 0;
        setup_axis_ = axis;
        if ((pressed & kPadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_LeftArrow,false) || hit(320,447,89,65) || hit(734,288,110,62)) dir = -1;
        if ((pressed & kPadDpadRight) || ImGui::IsKeyPressed(ImGuiKey_RightArrow,false) || hit(409,447,83,65) || hit(844,288,121,62)) dir = 1;
        if (dir) {
          setup_choice_ = 8-setup_choice_;
          slide_dir_ = dir;
          slide_at_ = ImGui::GetTime();
        }
      }
      if (!setup_open_) wait_for_release_ = true;
    } else if (!visible_ && host && ((pressed & kPadBack) || ImGui::IsKeyPressed(ImGuiKey_F6,false) || (pointer.button == kPadBack && hit(529,22,222,58)))) {
      setup_open_ = true;
      slide_dir_ = setup_axis_ = 0;
      setup_choice_ = nhl::online::ThreeOnThree() ? 3 : 5;
      REXLOG_INFO("[overlay] lobby setup open");
    } else if ((!visible_ && interactive && ((pressed & kPadStart) ||
                (menu_kbm::Enabled() && ImGui::IsKeyPressed(ImGuiKey_Tab,false)) ||
                (pointer.button == kPadStart && ImGui::IsMouseClicked(0)))) ||
               (visible_ && full_settings_ && (pressed & kPadStart))) {
      visible_ = !visible_;
      confirm_exit_ = false;
      REXLOG_INFO("[overlay] controller settings {}", visible_ ? "open" : "closed");
    }
  }
  if (setup_open_) {
    FrontCanvas c{*front_art_};
    c.d = ImGui::GetForegroundDrawList();
    const float remaining = std::clamp(1.f-float(ImGui::GetTime()-slide_at_)/.16f,0.f,1.f);
    c.setup(setup_choice_, nhl::online::FormatPlayers(),slide_dir_*remaining*remaining);
  }
  // Consume editor input before FeedKeys can forward a click to the native preset.
  const bool editing_keys = match_keys::DrawControllerSettings(
      menu_kbm::ControllerSettings() && !visible_ &&
      !was_visible_ && !prompt && !setup_open_ && !io.WantTextInput && !nhl::g_chat_typing.load());
  if (visible_ && !was_visible_) {
    full_settings_ = front;
    if (front) tab_ = kPageGeneral;
  }
  if (editing_keys || visible_ || was_visible_ || editing) wait_for_release_ = true;
  if (!pad.buttons && std::abs(pad.lx) < 0.35f && std::abs(pad.ly) < 0.35f) wait_for_release_ = false;
  const bool capture = editing_keys || visible_ || setup_open_ || prompt || wait_for_release_;
  nhl::g_block_guest_input.store(capture, std::memory_order_relaxed);
  menu_kbm::SetTileNavigation(tile_navigation_ && !capture);
  menu_kbm::SetLobbyTile(front && !visible_ && !capture && tile_navigation_ && front_.picked >= 0 &&
                         FrontArt::lobbyBranch(front_.section, front_.items) >= 0 ? front_.picked : -1,
                         int(front_.items.size()));
  g_pad_touched = pad.buttons || std::abs(pad.lx) > 0.35f || std::abs(pad.ly) > 0.35f;
  FeedKeys(io, capture);
  // Engine tunables only play in games against a friend: write the overrides
  // live while in one and the stock values otherwise (ranked, public, offline).
  const bool friend_game = nhl::online::InFriendGame();
  if (tunables_ && tunables_->GetState() == ITunableStore::State::kReady &&
      friend_game != tunables_live_) {
    tunables_->SetApplied(friend_game);
    tunables_live_ = friend_game;
  }
  // Opening the menu refreshes the account tabs (once, on the opening frame).
  const bool opened = visible_ && !was_visible_;
  if (!visible_ && was_visible_) FeedGamepadNav(io, PadState{});
  was_visible_ = visible_;
  if (!visible_) return;
  const bool game_invite_waiting = nhl::online::Enabled() && nhl::online::PendingInvite(nullptr);

  // Enable + feed gamepad navigation while the menu is open so it is fully
  // controller-drivable (no mouse needed); the guest gets no pad input meanwhile.
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard;
  FeedGamepadNav(io, pad);

  if (opened && nhl::account::Available()) {
    nhl::account::RefreshProfile();
    nhl::account::RefreshFriends();
    friends_polled_at_ = ImGui::GetTime();
  }

  // RinkSide's look (the launcher's and the website's), for this window only:
  // the SDK's own dialogs and the chat box keep theirs.
  ImGuiStyle saved_style = ImGui::GetStyle();
  // Laid out for 1080p and grown with the window, times the player's Menu size.
  g_menu_scale = std::clamp(io.DisplaySize.y / 1080.0f, 1.0f, 2.0f) * float(menu_scale_) / 100.0f;
  if (full_settings_)
    g_menu_scale = std::min(g_menu_scale, std::max(0.55f, std::min(io.DisplaySize.x / 940, io.DisplaySize.y / 640)));
  ApplyTheme();
  ImGuiStyle& style = ImGui::GetStyle();
  rinkside::ApplyStyle(style);
  style.ScaleAllSizes(g_menu_scale);
  // Opening: the game dims behind and the panel fades and rises into place.
  open_anim_ = opened ? 0.0f : std::min(1.0f, open_anim_ + io.DeltaTime / 0.22f);
  const float ease = 1.0f - std::pow(1.0f - open_anim_, 3.0f);
  style.Alpha = full_settings_ ? 1.0f : std::max(ease, 0.01f);
  ImGui::PushFont(g_menu_font, U(kMenuFontSize));

  const char* dev_overlays = std::getenv("NHL_DEV_OVERLAYS");
  const bool dev = dev_overlays && std::strcmp(dev_overlays, "1") == 0;
  // The pages shown: Match only while in an online match, Developer only with NHL_DEV_OVERLAYS.
  // tab_ is a page id (kPage*), so a page coming or going doesn't move the one shown.
  std::vector<int> pages{kPageGraphics, kPageFriends, kPageLobbies, kPageHut, kPageProfile, kPageVoice};
  if (full_settings_) pages.insert(pages.begin(), kPageGeneral);
  if (nhl::voice::GetStatus().in_match && !full_settings_) pages.push_back(kPageMatch);
  if (dev) pages.push_back(kPageDeveloper);
  if (opened && game_invite_waiting) tab_ = kPageFriends;  // an invite opens on Friends
  if (std::find(pages.begin(), pages.end(), tab_) == pages.end()) tab_ = kPageGraphics;

  // Where the panel goes: centred at its normal size until the player drags its
  // top bar or pulls an edge, then where they left it. Worked out again from the
  // saved fractions on opening and when the screen size changes.
  const ImVec2 ds = io.DisplaySize;
  const ImVec2 smallest(std::min(U(640), ds.x * 0.94f), std::min(U(440), ds.y * 0.92f));
  bool place = opened || open_anim_ < 1.0f || ds.x != menu_display_[0] || ds.y != menu_display_[1];
  if (full_settings_) {
    style.WindowRounding = 0;
    style.WindowPadding.x = std::max(U(26), (ds.x - U(1120)) * 0.5f);
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ds);
  } else {
    if (place) {
      ImVec2 size(std::min(U(880), ds.x * 0.94f), std::min(U(700), ds.y * 0.92f));
      if (menu_place_[2] > 0.0f && menu_place_[3] > 0.0f) size = ImVec2(menu_place_[2] * ds.x, menu_place_[3] * ds.y);
      size = ImVec2(std::clamp(size.x, smallest.x, ds.x), std::clamp(size.y, smallest.y, ds.y));
      ImVec2 centre(ds.x * 0.5f, ds.y * 0.5f);
      if (menu_place_[0] >= 0.0f && menu_place_[1] >= 0.0f) centre = ImVec2(menu_place_[0] * ds.x, menu_place_[1] * ds.y);
      menu_rect_[0] = std::round(std::clamp(centre.x - size.x * 0.5f, 0.0f, ds.x - size.x));
      menu_rect_[1] = std::round(std::clamp(centre.y - size.y * 0.5f, 0.0f, ds.y - size.y));
      menu_rect_[2] = size.x;
      menu_rect_[3] = size.y;
      menu_display_[0] = ds.x;
      menu_display_[1] = ds.y;
      menu_dragging_ = false;
    }
    DrawBackdrop(io, ImVec2(menu_rect_[0], menu_rect_[1]), ImVec2(menu_rect_[2], menu_rect_[3]), ease);
    if (place) {
      ImGui::SetNextWindowPos(ImVec2(menu_rect_[0], menu_rect_[1] + std::round((1.0f - ease) * U(16))),
                              ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(menu_rect_[2], menu_rect_[3]), ImGuiCond_Always);
    }
    ImGui::SetNextWindowSizeConstraints(smallest, ds);
  }
  // Resizable from every edge and corner (no title bar or grip drawn); moved by
  // the top bar only, so a click that misses a control doesn't shift it.
  if (ImGui::Begin(full_settings_ ? "##rinkside_settings" : "##rinkside_menu", nullptr,
                   (full_settings_ ? ImGuiWindowFlags_NoResize : 0) |
                   ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoCollapse |
                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) {
    // LB / RB: the previous / next page.
    const int count = int(pages.size());
    const int at = int(std::find(pages.begin(), pages.end(), tab_) - pages.begin());
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_PageUp,false))) tab_ = pages[size_t((at + count - 1) % count)];
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_PageDown,false))) tab_ = pages[size_t((at + 1) % count)];
    DrawHeader(pages, game_invite_waiting);
    if (!full_settings_ && !place) TrackMenuPlace(io, ImGui::GetCursorScreenPos().y);

    // A new page fades in and slides a little.
    if (tab_ != shown_tab_) {
      tab_anim_ = shown_tab_ < 0 ? 1.0f : 0.0f;
      shown_tab_ = tab_;
      REXLOG_INFO("[overlay] page {}", tab_);  // rigs: which page is open (tools/e2e/konami_card_test.ps1)
    }
    tab_anim_ = std::min(1.0f, tab_anim_ + io.DeltaTime / 0.2f);
    const float page_ease = 1.0f - std::pow(1.0f - tab_anim_, 3.0f);
    const float footer = U(84);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, style.Alpha * (0.25f + 0.75f * page_ease));
    ImGui::PushID(tab_);
    ImGui::BeginChild("##page", ImVec2(0, -footer), ImGuiChildFlags_NavFlattened);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (1.0f - page_ease) * U(14));
    ImGui::BeginGroup();
    switch (tab_) {
      case kPageGeneral: DrawGeneralTab(); break;
      case kPageGraphics: DrawGraphicsTab(); break;
      case kPageFriends: DrawFriendsTab(); break;
      case kPageLobbies: DrawLobbiesTab(); break;
      case kPageHut: DrawHutTab(); break;
      case kPageProfile: DrawProfileTab(); break;
      case kPageVoice: DrawVoiceTab(); break;
      case kPageMatch: DrawMatchTab(); break;
      default: DrawDeveloperTab(friend_game); break;
    }
    ImGui::EndGroup();
    ImGui::Dummy(ImVec2(0, U(12)));
    rinkside::ScrollFade();
    ImGui::EndChild();
    ImGui::PopID();
    ImGui::PopStyleVar();
    DrawFooter();
  }
  ImGui::End();
  ImGui::PopFont();
  ImGui::GetStyle() = saved_style;
}

void NhlEnhancementsDialog::TrackMenuPlace(const ImGuiIO& io, float bar_bottom) {
  ImVec2 at = ImGui::GetWindowPos();
  const ImVec2 size = ImGui::GetWindowSize();
  // Pressed on the top bar's empty space (not a page tab, the theme picker or
  // an edge being resized): the panel follows the mouse until it is let go.
  const bool on_bar = ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive() &&
                      io.MousePos.y < bar_bottom;
  if (on_bar && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) menu_dragging_ = true;
  if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) menu_dragging_ = false;
  if (on_bar || menu_dragging_) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
  if (menu_dragging_) {
    at.x += io.MouseDelta.x;
    at.y += io.MouseDelta.y;
  }
  // Always wholly on screen, so it can't be lost off an edge.
  const ImVec2 kept(std::round(std::clamp(at.x, 0.0f, std::max(0.0f, io.DisplaySize.x - size.x))),
                    std::round(std::clamp(at.y, 0.0f, std::max(0.0f, io.DisplaySize.y - size.y))));
  const ImVec2 now = ImGui::GetWindowPos();
  if (kept.x != now.x || kept.y != now.y) ImGui::SetWindowPos(kept);
  if (kept.x != menu_rect_[0] || kept.y != menu_rect_[1] || size.x != menu_rect_[2] || size.y != menu_rect_[3]) {
    menu_rect_[0] = kept.x;
    menu_rect_[1] = kept.y;
    menu_rect_[2] = size.x;
    menu_rect_[3] = size.y;
    menu_place_[0] = (kept.x + size.x * 0.5f) / io.DisplaySize.x;
    menu_place_[1] = (kept.y + size.y * 0.5f) / io.DisplaySize.y;
    menu_place_[2] = size.x / io.DisplaySize.x;
    menu_place_[3] = size.y / io.DisplaySize.y;
    menu_place_dirty_ = true;
  }
  if (menu_place_dirty_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    nhl::SaveMenuPlace(menu_place_);
    menu_place_dirty_ = false;
  }
}

void NhlEnhancementsDialog::ApplyTheme() {
  bool dark = theme_ == nhl::kMenuDark;
  if (theme_ == nhl::kMenuSystem) {
    // Checked every few seconds: switching Windows' theme shows on the next open.
    if (ImGui::GetTime() - system_checked_ > 5.0) {
      system_dark_ = SystemPrefersDark();
      system_checked_ = ImGui::GetTime();
    }
    dark = system_dark_;
  }
  rinkside::SetDark(dark);
}

// A person as a circle `size` across at the cursor: their Discord picture, or their
// initial (as rinkside::Avatar) until it's downloaded or without one.
void NhlEnhancementsDialog::DrawFace(const std::string& name, const std::string& picture, float size) {
  const ImVec2 at = ImGui::GetCursorScreenPos();
  const ImVec2 center(at.x + size / 2, at.y + size / 2);
  if (DrawPicture(ImGui::GetWindowDrawList(), imgui_drawer(), picture, center, size, ImGui::GetStyle().Alpha)) {
    ImGui::Dummy(ImVec2(size, size));
  } else {
    rinkside::Avatar(name.c_str(), false, false, size);
  }
}

void NhlEnhancementsDialog::DrawHeader(const std::vector<int>& pages, bool invite) {
  const rinkside::Palette& p = rinkside::P();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  static const char* const kThemes[] = {"Light", "Dark", "System"};
  std::vector<const char*> tabs;
  for (int page : pages) {
    switch (page) {
      case kPageGeneral: tabs.push_back("General"); break;
      case kPageGraphics: tabs.push_back("Graphics"); break;
      case kPageFriends: tabs.push_back(invite ? "Friends (invite)" : "Friends"); break;
      case kPageLobbies: tabs.push_back("Lobbies"); break;
      case kPageHut: tabs.push_back("HUT"); break;
      case kPageProfile: tabs.push_back("Profile"); break;
      case kPageVoice: tabs.push_back("Voice"); break;
      case kPageMatch: tabs.push_back("Match"); break;
      default: tabs.push_back("Developer"); break;
    }
  }
  const int count = int(tabs.size());
  const float row_h = rinkside::SegmentedHeight(true);  // the page tabs' height
  const float x0 = ImGui::GetCursorPosX(), top = ImGui::GetCursorPosY();
  const float avail = ImGui::GetContentRegionAvail().x;

  if (full_settings_) {
    // A fixed page heading and controller tabs leave the rest to the scrolling controls.
    theme_in_header_ = false;
    const float y = top + U(3);
    dl->AddRectFilled({x0,y},{x0+U(6),y+U(38)}, FrontCanvas::red);
    dl->AddText(g_front_display,U(45),{x0+U(20),y-U(6)},rinkside::U32(p.ink),"SETTINGS");
    const char* hint = ps_buttons::PlayStationPad() ? "L1   /   R1      Change page"
                      : ps_buttons::SwitchPad() ? "L   /   R      Change page" : "LB   /   RB      Change page";
    const float hintW = ImGui::CalcTextSize(hint).x;
    dl->AddText({x0+avail-hintW,y+U(9)},rinkside::U32(p.ink2),hint);
    const float ty = y+U(53), width = avail/count;
    for (int i=0; i<count; ++i) {
      const bool on = tab_ == pages[i];
      const float x = x0+i*width;
      ImGui::SetCursorPos({x,ty});
      if (ImGui::InvisibleButton(tabs[i],{width-U(3),U(48)})) tab_ = pages[i];
      const ImU32 bg = on ? FrontCanvas::red : ImGui::IsItemHovered() ?
                        IM_COL32(180,178,178,90) : IM_COL32(145,145,145,30);
      dl->AddRectFilled({x,ty},{x+width-U(3),ty+U(48)},bg,U(4));
      const float size = U(20);
      const auto dim = g_menu_bold->CalcTextSizeA(size,FLT_MAX,0,tabs[i]);
      dl->AddText(g_menu_bold,size,{x+(width-dim.x)/2,ty+(U(48)-dim.y)/2},
                  on ? FrontCanvas::white : rinkside::U32(p.ink),tabs[i]);
    }
    ImGui::SetCursorPos({x0,ty+U(60)});
    return;
  }
  // The pages.
  ImGui::SetCursorPosY(top);
  const float tabs_x = ImGui::GetCursorPosX();
  int shown = int(std::find(pages.begin(), pages.end(), tab_) - pages.begin());
  if (rinkside::Segmented("##pages", &shown, tabs.data(), count, true)) tab_ = pages[size_t(shown)];

  // Light, dark or the system's, at the right when it fits (else on Graphics), and
  // right of it your picture (signed in), which opens Profile.
  const float theme_w = rinkside::SegmentedWidth(kThemes, 3);
  const bool signed_in = nhl::account::Available();
  const float face = signed_in ? rinkside::SegmentedHeight() : 0.0f, face_gap = signed_in ? U(14) : 0.0f;
  const float right_w = theme_w + face_gap + face;
  theme_in_header_ = tabs_x + rinkside::SegmentedWidth(tabs.data(), count, true) + U(16) < x0 + avail - right_w;
  if (theme_in_header_) {
    ImGui::SameLine(x0 + avail - right_w);
    const float theme_h = rinkside::SegmentedHeight();
    ImGui::SetCursorPosY(top + (row_h - theme_h) * 0.5f);
    DrawThemePicker();
  }
  if (signed_in) {
    const nhl::account::Profile me = nhl::account::GetProfile();
    const std::string name = me.loaded ? me.username : nhl::account::Username();
    ImGui::SameLine(x0 + avail - face);
    ImGui::SetCursorPosY(top + (row_h - face) * 0.5f);
    DrawFace(name, me.avatar, face);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", name.c_str());
    if (ImGui::IsItemClicked()) tab_ = 2;
  }
  ImGui::SetCursorPosY(top + row_h + U(10));
  ImGui::PushStyleColor(ImGuiCol_Text, p.ink3);
  ImGui::PushFont(nullptr, ImGui::GetFontSize() * 0.82f);
  const float hint_y = ImGui::GetCursorPosY();
  if (full_settings_) ImGui::TextUnformatted("LB / RB    Switch page");
  else ImGui::TextUnformatted("The game ignores your controller while this menu is open. LB and RB change the page.");
  const float hint_end = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + ImGui::GetScrollX();
  // Everyone on RinkSide right now (/api/online: the launcher or the game open), at the
  // right of the hint. The list is the Friends page's, kept fresh while the menu is open.
  if (signed_in) {
    if (ImGui::GetTime() - friends_polled_at_ > 30.0) {
      nhl::account::RefreshFriends();
      friends_polled_at_ = ImGui::GetTime();
    }
    const nhl::account::Friends f = nhl::account::GetFriends();
    if (f.loaded && !f.online.empty()) {
      char online[48];
      std::snprintf(online, sizeof(online), "%d %s online", int(f.online.size()),
                    f.online.size() == 1 ? "player" : "players");
      const float text_w = ImGui::CalcTextSize(online).x, dot = U(8), gap = U(8);
      const float x = x0 + avail - text_w;
      if (x - gap - dot - U(16) < hint_end) {
        // too narrow beside the hint: under it, at the right
        ImGui::SetCursorPosX(x);
      } else {
        ImGui::SameLine(x);
        ImGui::SetCursorPosY(hint_y);
      }
      const ImVec2 at_text = ImGui::GetCursorScreenPos();
      const float mid = at_text.y + ImGui::GetTextLineHeight() * 0.5f;
      dl->AddCircleFilled(ImVec2(at_text.x - gap - dot * 0.5f, mid), dot * 0.5f, rinkside::U32(p.good));
      ImGui::PushStyleColor(ImGuiCol_Text, p.ink2);
      ImGui::TextUnformatted(online);
      ImGui::PopStyleColor();
    }
  }
  ImGui::PopFont();
  ImGui::PopStyleColor();
  ImGui::Dummy(ImVec2(0, U(4)));
  rinkside::Rule();
}

void NhlEnhancementsDialog::DrawThemePicker() {
  static const char* const kThemes[] = {"Light", "Dark", "System"};
  if (rinkside::Segmented("##theme", &theme_, kThemes, 3)) {
    nhl::SaveMenuTheme(theme_);
    system_checked_ = -1e9;
  }
}

void NhlEnhancementsDialog::AddFonts(ImFontAtlas* atlas) {
  g_menu_font = ResourceFont(atlas, 10212, kMenuFontSize);
  g_menu_semibold = ResourceFont(atlas, 10213, kMenuFontSize);
  g_menu_bold = ResourceFont(atlas, 10214, kBoldBakeSize);
  g_front_bold = ResourceFont(atlas, 10214, 24.f);
  g_front_caption = ResourceFont(atlas, 10218, 22.f);
  g_front_display = ResourceFont(atlas, 10218, 44.f);
  g_front_matchup = ResourceFont(atlas, 10218, 88.f);
  // An exe without them (an older resource file): Segoe UI.
  ImFontConfig config;
  config.OversampleH = 2;
  config.OversampleV = 2;
  const auto system_font = [&](const char* path, float size) -> ImFont* {
    return std::filesystem::exists(path)
               ? atlas->AddFontFromFileTTF(path, size, &config, atlas->GetGlyphRangesDefault())
               : nullptr;
  };
  if (!g_menu_font) g_menu_font = system_font("C:\\Windows\\Fonts\\segoeui.ttf", kMenuFontSize);
  if (!g_menu_semibold) g_menu_semibold = system_font("C:\\Windows\\Fonts\\seguisb.ttf", kMenuFontSize);
  if (!g_menu_bold) g_menu_bold = system_font("C:\\Windows\\Fonts\\segoeuib.ttf", kBoldBakeSize);
  if (!g_menu_semibold) g_menu_semibold = g_menu_font;
  if (!g_menu_bold) g_menu_bold = g_menu_semibold;
  if (!g_front_bold) g_front_bold = g_menu_bold;
  if (!g_front_display) g_front_display = g_menu_bold;
  if (!g_front_caption) g_front_caption = g_front_display;
  if (!g_front_matchup) g_front_matchup = g_front_display;
  rinkside::GetFonts() = {g_menu_font, g_menu_semibold, g_menu_bold, g_front_display, g_front_matchup};
}

// The Graphics tab's On-screen counter section: what the corner readout shows
// and where (DrawFpsCounter).
void NhlEnhancementsDialog::DrawCounterSettings() {
  rinkside::Section("On-screen counter");
  RowBegin("FPS", "Frames shown on screen. F2 shows or hides it.", ToggleWidth());
  if (rinkside::Toggle("##hud_fps", &show_fps_)) nhl::SaveShowFps(show_fps_);
  RowEnd();
  RowBegin("Ping",
           show_ping_ && nhl::online::ServerPingMs() == -1
               ? "To the server, or to the other player in a peer-to-peer match. Shows when you're playing online."
               : "To the server, or to the other player in a peer-to-peer match.",
           ToggleWidth());
  if (rinkside::Toggle("##hud_ping", &show_ping_)) nhl::SaveShowPing(show_ping_);
  RowEnd();
  static const char* const kCorners[] = {"Top left", "Top right", "Bottom left", "Bottom right"};
  RowBegin("Position", "The corner of the screen it sits in.", U(300));
  if (rinkside::Combo("##hud_corner", &hud_corner_, kCorners, IM_ARRAYSIZE(kCorners))) {
    nhl::SaveHudCorner(hud_corner_);
  }
  RowEnd();
  RowBegin("Background box", "A dark box behind the text.", ToggleWidth());
  if (rinkside::Toggle("##hud_box", &hud_box_)) nhl::SaveHudBox(hud_box_);
  RowEnd();
  RowBegin("Frame details", "The slowest frame and the game's own frame rate.", ToggleWidth());
  if (rinkside::Toggle("##hud_details", &hud_details_)) nhl::SaveHudDetails(hud_details_);
  RowEnd();
}

void NhlEnhancementsDialog::DrawGeneralTab() {
  // The menu itself: its size (and its theme when the header has no room).
  rinkside::Section("Menu");
  RowBegin("Full-screen menu", "Off uses the original menus and the compact F1 / Guide panel.", U(68));
  if (rinkside::Toggle("##fullscreen_menu", &full_menu_)) {
    nhl::SaveSetting("fullscreen_menu", full_menu_ ? "1" : "0");
    nhl::lobby_pictures::CaptureMenu(full_menu_);
  }
  RowEnd();
  if (!theme_in_header_) {
    static const char* const kThemes[] = {"Light", "Dark", "System"};
    RowBegin("Theme", "As on the launcher and the website.", rinkside::SegmentedWidth(kThemes, 3));
    DrawThemePicker();
    RowEnd();
  }
  {
    static const int kScales[] = {80, 90, 100, 110, 125};
    static const char* const kScaleNames[] = {"80%", "90%", "100%", "110%", "125%"};
    int pick = 2;
    for (int i = 0; i < int(std::size(kScales)); ++i) {
      if (kScales[i] == menu_scale_) pick = i;
    }
    RowBegin("Menu size", "Makes the text and everything else in this menu smaller or larger.",
             rinkside::SegmentedWidth(kScaleNames, int(std::size(kScaleNames))));
    if (rinkside::Segmented("##menu_scale", &pick, kScaleNames, int(std::size(kScaleNames)))) {
      menu_scale_ = kScales[pick];
      nhl::SaveMenuScale(menu_scale_);
    }
    RowEnd();
  }
  if (!full_settings_) {
    const bool moved = menu_place_[0] >= 0.0f || menu_place_[2] > 0.0f;
    RowBegin("Position", "Drag the top bar to move the menu, or pull an edge or corner to resize it.",
             rinkside::ButtonWidth("Reset"));
    if (rinkside::Button("Reset", rinkside::Kind::Line, ImVec2(0, 0), moved)) {
      for (float& v : menu_place_) v = -1.0f;
      nhl::SaveMenuPlace(menu_place_);
      menu_display_[0] = 0.0f;  // centred at the normal size from the next frame
    }
    RowEnd();
  }

  rinkside::Section("Language");
  {
    bool ask = !nhl::language::Remembered();
    RowBegin("Ask at launch", "On: the game asks for the language at the next launch. Off: it keeps the last one.",
             ToggleWidth());
    if (rinkside::Toggle("##ask_language", &ask)) nhl::language::Remember(!ask);
    RowEnd();
  }

  // The chat box (bottom left): its look and size, as the menu's own.
  rinkside::Section("Chat");
  {
    static const char* const kChatThemes[] = {"Dark", "Light", "Like the menu"};
    RowBegin("Theme", "The chat box at the bottom left. Dark reads best over the ice.",
             rinkside::SegmentedWidth(kChatThemes, 3));
    if (rinkside::Segmented("##chat_theme", &chat_theme_, kChatThemes, 3)) {
      nhl::SaveChatTheme(chat_theme_);
      SetChatLook(chat_theme_, chat_scale_);
    }
    RowEnd();
    static const int kScales[] = {80, 90, 100, 110, 125};
    static const char* const kScaleNames[] = {"80%", "90%", "100%", "110%", "125%"};
    int pick = 2;
    for (int i = 0; i < int(std::size(kScales)); ++i) {
      if (kScales[i] == chat_scale_) pick = i;
    }
    RowBegin("Chat size", "Makes the chat box and its messages smaller or larger.",
             rinkside::SegmentedWidth(kScaleNames, int(std::size(kScaleNames))));
    if (rinkside::Segmented("##chat_scale", &pick, kScaleNames, int(std::size(kScaleNames)))) {
      chat_scale_ = kScales[pick];
      nhl::SaveChatScale(chat_scale_);
      SetChatLook(chat_theme_, chat_scale_);
    }
    RowEnd();
    RowBegin("Pop-up messages", "New messages show for a few seconds at the bottom left. F6 turns them on or off too.",
             ToggleWidth());
    bool popups = ChatPopupsShown();
    if (rinkside::Toggle("##chat_popups", &popups)) ShowChatPopups(popups);
    RowEnd();
    static const int kOpacities[] = {20, 30, 50, 70, 90};
    static const char* const kOpacityNames[] = {"20%", "30%", "50%", "70%", "90%"};
    int solid = 1;
    for (int i = 0; i < int(std::size(kOpacities)); ++i) {
      if (kOpacities[i] == chat_opacity_) solid = i;
    }
    RowBegin("Background", "How see-through the chat box and its messages are.",
             rinkside::SegmentedWidth(kOpacityNames, int(std::size(kOpacityNames))));
    if (rinkside::Segmented("##chat_opacity", &solid, kOpacityNames, int(std::size(kOpacityNames)))) {
      chat_opacity_ = kOpacities[solid];
      nhl::SaveChatOpacity(chat_opacity_);
      SetChatOpacity(chat_opacity_);
    }
    RowEnd();
  }
}

void NhlEnhancementsDialog::DrawGraphicsTab() {
  const float combo_w = U(300);
  // Performance: frames shown on screen (overlay present count) and the game's
  // own frame rate (Vulkan IssueSwap tap).
  const PerfSnapshot p = perf_ ? perf_() : PerfSnapshot{};
  {
    char line[160] = {};
    int n = 0;
    if (presented_fps_ > 0.0) {
      n = std::snprintf(line, sizeof(line), "On screen: %.0f FPS, slowest frame %.1f ms.", presented_fps_,
                        presented_max_ms_);
    }
    if (p.valid && p.frames_total > 0 && n >= 0 && n < int(sizeof(line))) {
      std::snprintf(line + n, sizeof(line) - n, "%sGame: %.0f FPS (%.1f ms per frame).", n ? "  " : "", p.fps,
                    p.frame_ms);
    }
    if (line[0]) {
      ImGui::Dummy(ImVec2(0, U(4)));
      rinkside::Note(line);
    }
  }
  if (!full_settings_) DrawGeneralTab();
  rinkside::Section("Frame rate");
  {
    static const int kCaps[] = {0, 60, 120, 144, 165, 240, -1};
    static const char* const kCapNames[] = {"Game default (30 / 60)", "60 fps", "120 fps",
                                            "144 fps", "165 fps", "240 fps", "Uncapped"};
    static int cap_index = [] {
      const int saved = nhl::LoadFpsCap(nhl::kDefaultFpsCap);
      for (int i = 0; i < int(std::size(kCaps)); ++i) {
        if (kCaps[i] == saved) return i;
      }
      return 0;
    }();
    RowBegin("Frame rate",
             "How many pictures per second the game draws. Higher feels smoother but works your PC "
             "harder. Game default is what the console did (30 or 60). Uncapped turns V-Sync off. "
             "The game speed stays the same either way.",
             combo_w, true);
    if (rinkside::Combo("##fps", &cap_index, kCapNames, int(std::size(kCapNames)))) {
      nhl::SaveFpsCap(kCaps[cap_index]);
    }
    RowEnd();
    bool vsync_on = REXCVAR_GET(vsync);
    RowBegin("V-Sync",
             "Keeps each picture in step with your monitor, so there is no tearing (a split line "
             "across the screen while the camera moves). Adds a little input delay; turn it off for "
             "the most responsive controls.",
             ToggleWidth(), true);
    if (rinkside::Toggle("##vsync", &vsync_on)) {
      REXCVAR_SET(vsync, vsync_on);
      nhl::SaveVsync(vsync_on);
    }
    RowEnd();
  }

  DrawCounterSettings();

  rinkside::Section("Goal cards");
  RowBegin("Show goal cards", "The card over the player who scores in EASHL. Only your screen changes.", ToggleWidth());
  bool goal_cards = nhl::ui::GoalCardsShown();
  if (rinkside::Toggle("##goal_cards", &goal_cards)) nhl::ui::ShowGoalCards(goal_cards);
  RowEnd();

  rinkside::Section("Display");
  if (set_display_mode_ && display_mode_) {
    int mode = display_mode_();
    const char* kModes[] = {"Windowed", "Borderless", "Fullscreen"};
    const char* help =
        mode == nhl::kBorderless
            ? "Borderless: a window that fills the whole screen. Switching to other programs "
              "(alt-tab) is instant. F11 switches between a window and fullscreen."
        : mode == nhl::kExclusiveFullscreen
            ? "Fullscreen: the game takes over the screen, from the next start on. NVIDIA cards are "
              "faster in Borderless. Switching to other programs (alt-tab) minimizes the game. F11 "
              "switches back to a window."
            : "Windowed: the game in a normal window you can move and resize. F11 switches to "
              "fullscreen.";
    RowBegin("Display", help, combo_w);
    if (rinkside::Combo("##display", &mode, kModes, IM_ARRAYSIZE(kModes))) {
      set_display_mode_(mode);  // live; persists internally
    }
    RowEnd();
  }
  {
    struct Size { int w, h; const char* name; };
    static const Size kSizes[] = {{1280, 720, "720p (1280 x 720)"},
                                  {1920, 1080, "1080p (1920 x 1080)"},
                                  {2560, 1440, "1440p (2560 x 1440)"}};
    // Read once, not every frame; only this page saves it.
    static int cur_w = nhl::LoadWindowWidth(1920), cur_h = nhl::LoadWindowHeight(1080);
    const char* preview = "Custom";
    for (const Size& sz : kSizes) {
      if (sz.w == cur_w && sz.h == cur_h) {
        preview = sz.name;
        break;
      }
    }
    const bool fullscreen = display_mode_ && display_mode_() != nhl::kWindowed;
    RowBegin("Window size",
             fullscreen ? "Fullscreen always uses your monitor's own size."
                        : "How big the game window is on your screen. It doesn't change how sharp the "
                          "game looks; that's Internal render resolution below.",
             combo_w);
    const bool size_open = ImGui::BeginCombo("##size", preview, ImGuiComboFlags_NoArrowButton);
    rinkside::ComboChevron(size_open);
    if (size_open) {
      for (const Size& sz : kSizes) {
        if (ImGui::Selectable(sz.name, sz.w == cur_w && sz.h == cur_h)) {
          nhl::SaveWindowSize(sz.w, sz.h);
          cur_w = sz.w, cur_h = sz.h;
          if (set_window_size_) set_window_size_(sz.w, sz.h);
        }
      }
      ImGui::EndCombo();
    }
    RowEnd();
  }

  rinkside::Section("Image quality");
  {
    // Internal render resolution: 720p, 1080p (1.5x) or 1440p (2x supersampling,
    // capped there, nhl_settings.h). Restart-required, so this shows the saved
    // choice, not what the running game uses.
    static int render = nhl::LoadRenderResolutionIndex();
    static const char* const kRenders[] = {"720p (console)", "1080p (sharper)",
                                           "1440p (sharpest, needs a stronger GPU)"};
    RowBegin("Internal render resolution",
             "How many pixels the game draws before it's stretched to your screen. More pixels "
             "means a sharper picture but more work for your graphics card. 720p is what the "
             "console used and the lightest; 1080p is sharper and matches most monitors; 1440p is "
             "the sharpest and needs a strong graphics card (about 4x the work of 720p).",
             combo_w, true);
    if (rinkside::Combo("##render", &render, kRenders, IM_ARRAYSIZE(kRenders))) {
      nhl::SaveRenderResolutionIndex(render);
    }
    RowEnd();
  }
#if defined(REX_HAS_FIDELITYFX_SDK)
  {
    static const char* const kEffects[] = {"bilinear", "fsr", "cas"};
    static const char* const kEffectNames[] = {"Off (plain scaling)", "AMD FSR 1 (sharper upscale)",
                                               "AMD CAS (sharpen only)"};
    const std::string cur = REXCVAR_GET(present_effect);
    int idx = -1;
    for (int i = 0; i < IM_ARRAYSIZE(kEffects); ++i) {
      if (cur == kEffects[i]) idx = i;
    }
    RowBegin("Upscaling",
             "How the drawn picture is stretched to fit your screen. Off is plain, smooth scaling. "
             "AMD FSR 1 keeps edges sharper when the game draws fewer pixels than your screen has. "
             "AMD CAS doesn't scale, it only sharpens the picture.",
             combo_w, true);
    const bool upscale_open =
        ImGui::BeginCombo("##upscale", idx >= 0 ? kEffectNames[idx] : cur.c_str(), ImGuiComboFlags_NoArrowButton);
    rinkside::ComboChevron(upscale_open);
    if (upscale_open) {
      for (int i = 0; i < IM_ARRAYSIZE(kEffects); ++i) {
        if (ImGui::Selectable(kEffectNames[i], i == idx)) {
          REXCVAR_SET(present_effect, std::string(kEffects[i]));
          nhl::SaveFfxEffect(kEffects[i]);
        }
      }
      ImGui::EndCombo();
    }
    RowEnd();
  }
#endif
  {
    static const char* const kAniso[] = {"Off", "1x", "2x", "4x", "8x", "16x (sharpest)"};
    int aniso = REXCVAR_GET(anisotropic_override);
    if (aniso < 0 || aniso > 5) aniso = 5;
    RowBegin("Texture filtering",
             "Keeps surfaces seen at an angle, like the ice and the boards, sharp instead of "
             "blurry. 16x looks best and costs almost nothing on today's graphics cards.",
             combo_w);
    if (rinkside::Combo("##aniso", &aniso, kAniso, IM_ARRAYSIZE(kAniso))) {
      REXCVAR_SET(anisotropic_override, aniso);  // live
      nhl::SaveAnisotropic(aniso);
    }
    RowEnd();
  }
  {
    static const char* const kAa[] = {"Off", "FXAA (smoother edges, softer HUD text)"};
    static int aa = nhl::LoadFxaa(/*fallback=*/false) ? 1 : 0;
    RowBegin("Anti-aliasing",
             "Smooths jagged, stair-step edges on players, sticks and rink lines. FXAA is light on "
             "the graphics card but makes the picture and HUD text a little softer.",
             combo_w, true);
    if (rinkside::Combo("##aa", &aa, kAa, IM_ARRAYSIZE(kAa))) nhl::SaveFxaa(aa == 1);
    RowEnd();
  }
  {
    bool soften = REXCVAR_GET(shadow_filter_linear);
    RowBegin("Soft shadows",
             "Blurs the edges of player shadows on the ice so they look natural instead of blocky. "
             "Very light on performance.",
             ToggleWidth());
    if (rinkside::Toggle("##shadows", &soften)) {
      REXCVAR_SET(shadow_filter_linear, soften);  // live
      nhl::SaveShadowFilterLinear(soften);
    }
    RowEnd();
  }
  rinkside::Section("Performance");
  {
    static const char* const kCrowd[] = {"Full", "Empty seats", "Off"};
    int crowd = nhl::perf::GetCrowdMode();
    RowBegin("Crowd",
             "Hides the fans in the stands to give the graphics card less to draw. Empty seats keeps "
             "the seats; Off hides them too. Only the picture changes: gameplay and online matches "
             "are not affected.",
             combo_w);
    if (rinkside::Combo("##crowd", &crowd, kCrowd, IM_ARRAYSIZE(kCrowd))) {
      nhl::perf::SetCrowdMode(crowd);  // live
      nhl::SaveCrowdMode(crowd);
    }
    RowEnd();
  }
  {
    // One "Show ..." toggle per hidden item (on = drawn, the game default).
    static const struct {
      const char* label;
      const char* help;
      uint32_t bit;
      bool restart;  // a change only fully applies after a restart (cached draw lists)
    } kItems[] = {
        {"Post effects", "Bloom, depth of field and colour effects. Off keeps a plain, sharper picture.",
         nhl::perf::kHidePostFx, false},
        {"Ice reflections", "Players and arena mirrored in the ice.", nhl::perf::kHideIceReflection, false},
        {"Glass reflections", "Reflections in the glass around the rink.", nhl::perf::kHideGlassReflection, false},
        {"Shadows", "Shadows of players and the arena on the ice.", nhl::perf::kHideShadows, false},
        {"Coaches", "The coaches behind the benches.", nhl::perf::kHideCoaches, true},
        {"Camera flashes", "Photo flashes in the stands.", nhl::perf::kHideCrowdFlashes, false},
        {"Particles", "Ice spray from skates and other particle effects.", nhl::perf::kHideParticles, false},
        {"Four officials", "Show two referees and two linesmen instead of one referee. Only your view changes, even online.",
         nhl::perf::kHideExtraOfficials, false},
    };
    for (const auto& item : kItems) {
      const uint32_t hidden = nhl::perf::GetHidden();
      bool shown = !(hidden & item.bit);
      RowBegin(item.label, item.help, ToggleWidth(), item.restart);
      ImGui::PushID(item.label);
      if (rinkside::Toggle("##show", &shown)) {
        const uint32_t next = shown ? (hidden & ~item.bit) : (hidden | item.bit);
        nhl::perf::SetHidden(next);  // live
        if (item.bit == nhl::perf::kHideExtraOfficials)
          nhl::SaveFourOfficials(shown);
        else
          nhl::SavePerfHide(next & ~nhl::perf::kHideExtraOfficials);
      }
      ImGui::PopID();
      RowEnd();
    }
  }
  ImGui::Dummy(ImVec2(0, U(6)));
  rinkside::Note("Display and render resolution change right away. Settings marked Restart apply the next time "
                 "the game starts.");
}

// In a match: gameplay on screen (the game presents at its gameplay rate), an online
// game joined (its voice/Match page session) or a scoreboard showing. Invites then
// only answer to the keyboard (DrawInvitePrompt).
bool NhlEnhancementsDialog::InMatch() {
  return nhl::frame_pacing::InGameplay() || nhl::voice::GetStatus().in_match ||
         nhl::live_score::Shown().has_value();
}

// The invite during a match: a small card in the top right corner, over the game,
// taking no input.
void NhlEnhancementsDialog::DrawInviteCard(ImGuiIO& io, const std::string& from, const std::string& what,
                                           bool league) {
  if (!front_art_) front_art_ = std::make_shared<FrontArt>();
  front_art_->drawer = imgui_drawer();
  FrontCanvas c{*front_art_};
  c.d = ImGui::GetForegroundDrawList();
  const bool compact = InMatch();
  const float w = compact ? 452 : 632, x = compact ? 1280-w-30 : (1280-w)/2;
  const float y = compact ? 24 : 408, h = compact ? 104 : 142;
  if (!compact) c.d->AddRectFilled({}, io.DisplaySize, IM_COL32(9,12,21,95));
  c.raised(x, y, w, h+65);
  c.banner(from, x, y, w, h, false);
  c.box(x,y,6,h,c.red);
  const float avatar = compact ? 58 : 84;
  DrawPerson(c.d, c.art.drawer, from, c.at(x+23+avatar/2,y+h/2), avatar*c.s, 1,
             c.ink, c.white, g_menu_bold);
  const float tx = x+avatar+41, limit = w-avatar-60;
  c.label(tx,y+h*.20f,compact ? 15 : 18,c.ice,league ? "GM CONNECTED INVITE" : "GAME INVITE",
          limit,false,g_menu_bold);
  c.label(tx,y+h*.49f,compact ? 30 : 41,c.white,from,limit,false,g_menu_bold);
  c.label(tx,y+h*.79f,compact ? 18 : 22,c.white,what.empty() ? "Invited you to play" : "Invited you to " + what,limit);
  c.box(x,y+h,w,65,c.white);
  if (league) {
    c.label(x+w/2,y+h+20,17,c.ink,"Find the league at the top of GM Connected > Search Leagues",w-32,true);
    c.label(x+w/2,y+h+44,18,c.red,compact ? "F3 / F4   Dismiss" : "A / B   or   Enter / Esc   Dismiss",w-32,true,g_menu_bold);
  } else if (compact) {
    c.label(x+19,y+h+20,18,c.ink,"F3   Accept and leave this game",w-38,false,g_menu_bold);
    c.label(x+19,y+h+44,17,c.muted,"F4   Decline       F1   Friends",w-38);
  } else {
    c.command(x+37,y+h+32,"a","Accept    /    Enter",239);
    c.command(x+344,y+h+32,"b","Decline    /    Esc",243);
  }
}

// A friend's game invite (online/client), on screen while the menu is closed: A or
// Enter accepts, B or Esc declines (the menu's Friends tab answers it too). The
// game gets no controller input while it shows, nor until the answering button is
// let go (it would act on that press too).
//
// In a match (an online game joined, or a scoreboard on screen) the pad keeps
// playing: A is pass/shoot there, and an accepted invite leaves the game. The invite
// shows as a small card that takes no input; only the keyboard answers it (F3
// accepts, F4 declines; Enter is chat's), or the F1 menu's Friends tab.
bool NhlEnhancementsDialog::DrawInvitePrompt(ImGuiIO& io, const PadState& pad) {
  static bool answered = false;   // waiting for the buttons to be let go
  static uint16_t prev = 0xFFFF;  // a button held when the invite arrives doesn't answer it
  std::string from, what;
  bool league = false;  // a GM Connected league invite: only shown (A or B takes it away)
  const bool pending = nhl::online::Enabled() && nhl::online::PendingInvite(&from, &what, &league);
  if (!pending && !answered) {
    prev = 0xFFFF;
    return false;
  }
  const uint16_t pressed = pad.buttons & ~prev;
  prev = pad.buttons;
  if (answered) {
    if (!(pad.buttons & (kPadA | kPadB))) answered = false;
    return true;
  }
  if (InMatch()) {
    if (ImGui::IsKeyPressed(ImGuiKey_F3, false)) nhl::online::AnswerInvite(!league);
    else if (ImGui::IsKeyPressed(ImGuiKey_F4, false)) nhl::online::AnswerInvite(false);
    else DrawInviteCard(io, from, what, league);
    prev = 0xFFFF;  // a press held through the match doesn't answer it once the match is over
    return false;   // the game keeps the controller
  }
  // Enter and Esc typed into the chat box are the chat's (send, cancel), not an answer.
  const bool keys = !nhl::g_chat_typing.load(std::memory_order_relaxed) && !io.WantTextInput;
  if (!front_art_) front_art_ = std::make_shared<FrontArt>();
  FrontCanvas c{*front_art_};
  auto hit = [&](float x, float w) {
    return keys && ImGui::IsMouseClicked(0) && ImGui::IsMouseHoveringRect(c.at(x,550),c.at(x+w,615),false);
  };
  const bool accept = (!league && hit(361,239)) || (pressed & kPadA) || (keys && ImGui::IsKeyPressed(ImGuiKey_Enter, false));
  const bool decline = (league ? hit(324,632) : hit(668,243)) || (keys && ImGui::IsMouseClicked(1)) || (pressed & kPadB) || (keys && ImGui::IsKeyPressed(ImGuiKey_Escape, false));
  if (accept || decline) {
    nhl::online::AnswerInvite(accept);
    answered = true;
    return true;
  }
  DrawInviteCard(io, from, what, league);
  return true;
}

// "Invite Friends" in the Online Team Play and Versus lobbies (online/client stands in
// for the Guide's friends list): the friends, online first; Up / Down (D-pad, left
// stick or arrow keys, held to repeat) choose, LB / RB page, A / Enter invites,
// B / Esc closes. The game gets no controller input while it shows, nor until the
// closing button is let go (B would leave the lobby).
bool NhlEnhancementsDialog::DrawInvitePicker(ImGuiIO& io, const PadState& pad) {
  static bool closing = false;    // waiting for the buttons to be let go
  static uint16_t prev = 0xFFFF;  // a button held when it opens does nothing
  static int selected = 0, first = 0;
  static int held_dir = 0;        // -1 up, +1 down while a direction is held
  static double next_repeat = 0;  // ImGui time of that direction's next step
  if (!closing && !nhl::online::InvitePickerOpen()) {
    prev = 0xFFFF;
    selected = first = held_dir = 0;
    return false;
  }
  const uint16_t pressed = pad.buttons & ~prev;
  prev = pad.buttons;
  if (closing) {
    if (!(pad.buttons & (kPadA | kPadB))) closing = false;
    return true;
  }
  // Keys typed into the chat box are the chat's.
  const bool keys = !nhl::g_chat_typing.load(std::memory_order_relaxed) && !io.WantTextInput;
  if ((pressed & kPadB) || (keys && (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsMouseClicked(1)))) {
    nhl::online::CloseInvitePicker();
    closing = true;
    return true;
  }
  std::vector<nhl::online::InviteFriend> friends;
  const bool loaded = nhl::online::InvitePickerFriends(&friends);
  const int count = int(friends.size());

  // One step on a press, then repeating while held (as the game's menus do).
  const int dir = (pad.buttons & kPadDpadDown) || pad.ly < -0.5f ? 1
                  : (pad.buttons & kPadDpadUp) || pad.ly > 0.5f  ? -1
                                                                 : 0;
  const double now = ImGui::GetTime();
  int step = 0;
  if (dir != held_dir) {
    held_dir = dir;
    step = dir;
    next_repeat = now + 0.4;
  } else if (dir && now >= next_repeat) {
    step = dir;
    next_repeat = now + 0.08;
  }
  if (keys && ImGui::IsKeyPressed(ImGuiKey_DownArrow)) step = 1;
  if (keys && ImGui::IsKeyPressed(ImGuiKey_UpArrow)) step = -1;
  if ((pressed & kPadRShoulder) || (keys && ImGui::IsKeyPressed(ImGuiKey_PageDown))) step = kInviteRows;
  if ((pressed & kPadLShoulder) || (keys && ImGui::IsKeyPressed(ImGuiKey_PageUp))) step = -kInviteRows;
  if (keys && io.MouseWheel != 0) step = io.MouseWheel>0 ? -1 : 1;
  selected = std::clamp(selected + step, 0, std::max(count - 1, 0));
  // The view moves only when the choice leaves it.
  if (selected < first) first = selected;
  if (selected >= first + kInviteRows) first = selected - kInviteRows + 1;
  first = std::clamp(first, 0, std::max(count - kInviteRows, 0));

  // No game session yet (Online Versus before Create Session): nothing to invite to.
  const float scale = io.DisplaySize.y / 720.f;
  const float mx = (io.MousePos.x-io.DisplaySize.x/2)/scale;
  const int shown = std::clamp(count,1,kInviteRows);
  const float my = (io.MousePos.y-io.DisplaySize.y/2)/scale + (150+34*shown)/2.f;
  const bool click = keys && ImGui::IsMouseClicked(0);
  const int row = my >= 86 && my < 86+shown*34 ? int((my-86)/34) : shown;
  const bool over = std::abs(mx)<230 && my>=86 && row<shown && first+row<count;
  const bool footer = my>=98+34*shown && my<=150+34*shown && std::abs(mx)<120;
  if (click && footer && mx>0) {
    online::CloseInvitePicker();
    closing = true;
    return true;
  }
  if (over && (click || io.MouseDelta.x || io.MouseDelta.y)) selected = first+row;
  if (((click && (over || footer)) || (pressed & kPadA) || (keys && ImGui::IsKeyPressed(ImGuiKey_Enter, false))) && selected < count &&
      friends[selected].online && nhl::online::HasInviteSession())
    nhl::online::InviteToGame(friends[selected].xuid);

  DrawGamePopupList(io, friends, loaded, selected, first);
  return true;
}

// The invite list as a game-style popup, centred: the screen dimmed, a black box
// with a thin light border, a title and hint over a divider, the friends (the
// chosen one on a light bar behind the green A button, its invite on the right,
// a scroll bar when they don't all fit) and the button hints under a second
// divider. Sized on a 720-line frame.
void NhlEnhancementsDialog::DrawGamePopupList(ImGuiIO& io,
                                              const std::vector<nhl::online::InviteFriend>& friends,
                                              bool loaded, int selected, int first) {
  const float s = io.DisplaySize.y / 720.0f;
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  ImFont* bold = g_menu_semibold ? g_menu_semibold : ImGui::GetFont();
  ImFont* font = g_menu_font ? g_menu_font : bold;
  const float text = 18.0f * s, note = 15.0f * s, row = 34.0f * s, pad = 28.0f * s;
  const ImU32 white = IM_COL32(255, 255, 255, 255), grey = IM_COL32(140, 146, 152, 255);
  const ImU32 rule = IM_COL32(255, 255, 255, 40);

  const int count = int(friends.size());
  const int shown = std::max(1, std::min(count, kInviteRows));
  const bool scrolls = count > kInviteRows;

  const float w = 500.0f * s, header = 74.0f * s, footer = 52.0f * s;
  const float h = header + 12.0f * s + shown * row + 12.0f * s + footer;
  const float x0 = (io.DisplaySize.x - w) * 0.5f, y0 = (io.DisplaySize.y - h) * 0.5f;
  const float x1 = x0 + w, y1 = y0 + h;
  dl->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 140));
  dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), IM_COL32(8, 10, 12, 245));
  dl->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), IM_COL32(205, 205, 205, 255), 0.0f, 0, 1.5f * s);

  dl->AddText(bold, 22.0f * s, ImVec2(x0 + pad, y0 + 18.0f * s), white, "INVITE FRIENDS");
  dl->AddText(font, note, ImVec2(x0 + pad, y0 + 46.0f * s), grey,
              nhl::online::HasInviteSession() ? "Choose a friend to invite to your game session."
                                              : "Create a game session first, then invite friends here.");
  if (count > 1) {  // where the choice is in the list
    char where[32];
    std::snprintf(where, sizeof(where), "%d / %d", selected + 1, count);
    const float ww = font->CalcTextSizeA(note, FLT_MAX, 0.0f, where).x;
    dl->AddText(font, note, ImVec2(x1 - pad - ww, y0 + 22.0f * s), grey, where);
  }
  dl->AddLine(ImVec2(x0 + pad, y0 + header), ImVec2(x1 - pad, y0 + header), rule, 1.0f * s);

  // A face button as the game draws it: a coloured disc with the letter centred
  // on its glyph (not its line box, which sits it low).
  auto button = [&](ImVec2 c, ImU32 fill, char letter) {
    const float r = 10.0f * s, size = 14.0f * s;
    dl->AddCircleFilled(c, r, fill, 24);
    const char str[2] = {letter, 0};
    ImVec2 at(c.x - size * 0.3f, c.y - size * 0.5f);
    if (const ImFontGlyph* g = bold->GetFontBaked(size)->FindGlyph(ImWchar(letter)))
      at = ImVec2(c.x - (g->X0 + g->X1) * 0.5f, c.y - (g->Y0 + g->Y1) * 0.5f);
    dl->AddText(bold, size, at, white, str);
  };
  static const char* const kInvite[] = {"Online", "Sending invite...", "Invite sent", "Not in the game",
                                        "No answer"};
  const float list0 = y0 + header + 12.0f * s;
  float y = list0;
  const float bar0 = x0 + pad - 8.0f * s, bar1 = x1 - pad + 8.0f * s - (scrolls ? 14.0f * s : 0.0f);
  const float name_x = x0 + pad + 26.0f * s, status_x = bar1 - 8.0f * s;
  if (!loaded || friends.empty()) {
    const char* msg = !loaded ? "Loading friends..." : "Add friends in Settings > Friends.";
    const float mw = font->CalcTextSizeA(text, FLT_MAX, 0.0f, msg).x;
    dl->AddText(font, text, ImVec2((x0 + x1 - mw) * 0.5f, y + (row - text) * 0.5f), grey, msg);
  }
  for (int i = first; i < count && i < first + kInviteRows; ++i, y += row) {
    const auto& f = friends[i];
    const bool on = i == selected;
    const float ty = y + (row - text) * 0.5f;
    if (on) {
      dl->AddRectFilledMultiColor(ImVec2(bar0, y + 2.0f * s), ImVec2(bar1, y + row - 2.0f * s),
                                  IM_COL32(238, 240, 242, 255), IM_COL32(238, 240, 242, 255),
                                  IM_COL32(196, 200, 204, 255), IM_COL32(196, 200, 204, 255));
      button(ImVec2(x0 + pad + 8.0f * s, y + row * 0.5f), IM_COL32(96, 168, 48, 255), 'A');
    }
    const ImU32 ink = on ? IM_COL32(16, 16, 16, 255) : f.online ? white : grey;
    dl->AddText(bold, text, ImVec2(name_x, ty), ink, f.name.c_str());
    const char* status = f.online ? kInvite[std::clamp(f.invite, 0, 4)] : "Offline";
    const ImU32 status_ink = f.online && f.invite == 2 ? (on ? IM_COL32(40, 120, 20, 255)
                                                             : IM_COL32(120, 200, 80, 255))
                                                       : on ? IM_COL32(70, 74, 78, 255) : grey;
    const float sw = font->CalcTextSizeA(note, FLT_MAX, 0.0f, status).x;
    dl->AddText(font, note, ImVec2(status_x - sw, y + (row - note) * 0.5f), status_ink, status);
  }
  if (scrolls) {  // a thin rail with a thumb the size of the visible share
    const float rx = x1 - pad + 4.0f * s, top = list0 + 2.0f * s, bottom = list0 + shown * row - 2.0f * s;
    const float span = bottom - top;
    const float thumb = std::max(span * kInviteRows / count, 16.0f * s);
    const float t = top + (span - thumb) * first / float(count - kInviteRows);
    dl->AddRectFilled(ImVec2(rx - 1.5f * s, top), ImVec2(rx + 1.5f * s, bottom), IM_COL32(255, 255, 255, 30),
                      2.0f * s);
    dl->AddRectFilled(ImVec2(rx - 2.5f * s, t), ImVec2(rx + 2.5f * s, t + thumb), IM_COL32(205, 205, 205, 220),
                      3.0f * s);
  }

  // The button hints, centred under a divider.
  const float fy = y1 - footer;
  dl->AddLine(ImVec2(x0 + pad, fy), ImVec2(x1 - pad, fy), rule, 1.0f * s);
  const float invite_w = font->CalcTextSizeA(text, FLT_MAX, 0.0f, "Invite").x;
  const float close_w = font->CalcTextSizeA(text, FLT_MAX, 0.0f, "Close").x;
  const float gap = 30.0f * s, icon = 26.0f * s;
  float hx = (x0 + x1 - (icon + invite_w + gap + icon + close_w)) * 0.5f;
  const float hy = fy + footer * 0.5f;
  for (int i=0;i<2;++i) {
    const float x = io.DisplaySize.x/2+(i-1)*120*s;
    if (ImGui::IsMouseHoveringRect({x,fy},{x+120*s,y1},false))
      dl->AddRectFilled({x,fy},{x+120*s,y1},IM_COL32(255,255,255,36));
  }
  button(ImVec2(hx + 10.0f * s, hy), IM_COL32(96, 168, 48, 255), 'A');
  dl->AddText(font, text, ImVec2(hx + icon, hy - text * 0.5f), white, "Invite");
  hx += icon + invite_w + gap;
  button(ImVec2(hx + 10.0f * s, hy), IM_COL32(200, 40, 30, 255), 'B');
  dl->AddText(font, text, ImVec2(hx + icon, hy - text * 0.5f), white, "Close");
}

// Voice chat (online/client/social/voice.h): on/off, microphone, volumes, and muting the players of the match.
void NhlEnhancementsDialog::DrawVoiceTab() {
  rinkside::Section("Voice chat");
  {
    const nhl::voice::Status vs = nhl::voice::GetStatus();
    RowBegin("Voice chat", "Talk with the other players of an online match (in EASHL, your team only).",
             ToggleWidth());
    bool on = nhl::voice::Enabled();
    if (rinkside::Toggle("##voice_on", &on)) nhl::voice::SetEnabled(on);
    RowEnd();
    static const char* const kModes[] = {"Open mic", "Push to talk"};
    int mode = int(nhl::voice::GetMode());
    RowBegin("Microphone", "Open mic sends your voice whenever you talk; push to talk only while you hold the key.",
             rinkside::SegmentedWidth(kModes, 2));
    if (rinkside::Segmented("##voice_mode", &mode, kModes, 2)) nhl::voice::SetMode(nhl::voice::Mode(mode));
    RowEnd();
    if (nhl::voice::GetMode() == nhl::voice::Mode::kPushToTalk) {
      static const int kKeys[] = {'V', VK_CAPITAL, VK_LMENU, VK_XBUTTON1, VK_XBUTTON2};
      static const char* const kKeyNames[] = {"V", "Caps Lock", "Left Alt", "Mouse 4", "Mouse 5"};
      int key = 0;
      for (int i = 0; i < int(std::size(kKeys)); ++i)
        if (kKeys[i] == nhl::voice::PushToTalkKey()) key = i;
      RowBegin("Push-to-talk key", "Hold it to talk.", rinkside::SegmentedWidth(kKeyNames, int(std::size(kKeyNames))));
      if (rinkside::Segmented("##voice_key", &key, kKeyNames, int(std::size(kKeyNames))))
        nhl::voice::SetPushToTalkKey(kKeys[key]);
      RowEnd();
    } else {
      static const char* const kLevels[] = {"Low", "Medium", "High"};
      int level = nhl::voice::Sensitivity();
      RowBegin("Sensitivity", "How quiet a voice can be and still be sent. Lower it if noise gets through.",
               rinkside::SegmentedWidth(kLevels, 3));
      if (rinkside::Segmented("##voice_sens", &level, kLevels, 3)) nhl::voice::SetSensitivity(level);
      RowEnd();
    }
    // The microphone: the Windows default or one by name (the launcher's setting too).
    {
      const std::vector<std::string> mics = nhl::voice::InputDevices();
      const std::string chosen = nhl::voice::InputDevice();
      std::vector<std::string> labels{"System default"};
      labels.insert(labels.end(), mics.begin(), mics.end());
      int pick = 0;
      if (!chosen.empty()) {
        pick = -1;
        for (size_t i = 0; i < mics.size(); ++i)
          if (_stricmp(mics[i].c_str(), chosen.c_str()) == 0) pick = int(i) + 1;
        if (pick < 0) {
          labels.push_back(chosen + " (not connected)");
          pick = int(labels.size()) - 1;
        }
      }
      std::vector<const char*> items;
      for (const auto& l : labels) items.push_back(l.c_str());
      RowBegin("Input device", "The microphone voice chat uses. It switches at once.", rinkside::Px(300.0f));
      ImGui::SetNextItemWidth(rinkside::Px(300.0f));
      const int before = pick;
      if (rinkside::Combo("##voice_input", &pick, items.data(), int(items.size())) && pick != before &&
          pick <= int(mics.size()))
        nhl::voice::SetInputDevice(pick == 0 ? std::string() : mics[size_t(pick - 1)]);
      RowEnd();
    }
    // Volumes: sliders that apply as they move and are saved when let go.
    auto volume_row = [](const char* label, const char* help, const char* id, int value, auto set) {
      const float value_w = ImGui::CalcTextSize("200%").x + rinkside::Px(10.0f);
      RowBegin(label, help, rinkside::Px(220.0f) + value_w);
      ImGui::SetNextItemWidth(rinkside::Px(220.0f));
      int v = value;
      // In the menu's look: a pill track and a round red handle.
      const rinkside::Palette& pal = rinkside::P();
      ImGui::PushStyleColor(ImGuiCol_FrameBg, pal.ground3);
      ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, pal.ground3);
      ImGui::PushStyleColor(ImGuiCol_FrameBgActive, pal.ground3);
      ImGui::PushStyleColor(ImGuiCol_SliderGrab, pal.red);
      ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, pal.red);
      ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, rinkside::Px(20.0f));
      ImGui::PushStyleVar(ImGuiStyleVar_GrabRounding, rinkside::Px(20.0f));
      ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, rinkside::Px(22.0f));
      if (ImGui::SliderInt(id, &v, 0, 200, "", ImGuiSliderFlags_AlwaysClamp)) set(v, false);
      if (ImGui::IsItemDeactivatedAfterEdit()) set(v, true);
      ImGui::PopStyleVar(3);
      ImGui::PopStyleColor(5);
      ImGui::SameLine(0, rinkside::Px(10.0f));
      ImGui::AlignTextToFramePadding();
      ImGui::Text("%d%%", v);
      RowEnd();
    };
    volume_row("Voice chat volume", "How loud the other players are.", "##voice_vol", nhl::voice::Volume(),
               [](int v, bool save) { nhl::voice::SetVolume(v, save); });
    volume_row("Microphone volume", "How loud you are to the others.", "##voice_mic", nhl::voice::MicVolume(),
               [](int v, bool save) { nhl::voice::SetMicVolume(v, save); });
    RowBegin("Mute microphone", "F7 mutes or unmutes it too.", ToggleWidth());
    bool mic_muted = nhl::voice::MicMuted();
    if (rinkside::Toggle("##voice_mic_mute", &mic_muted)) nhl::voice::SetMicMuted(mic_muted);
    RowEnd();
    if (vs.enabled) {
      std::string state;
      if (!vs.active) state = vs.problem.empty() ? "Turns on in an online match." : vs.problem;
      else if (!vs.problem.empty()) state = vs.problem;
      else if (vs.members.empty()) state = "On. Nobody else in this match has voice chat on yet.";
      else state = "On.";
      if (vs.active && vs.mic_ok) {
        char level[64];
        std::snprintf(level, sizeof(level), "  Microphone level: %d%%%s", int(vs.level * 100.0f + 0.5f),
                      vs.transmitting ? " (sending)" : "");
        state += level;
      }
      ImGui::TextWrapped("%s", state.c_str());
      if (vs.in_match) ImGui::TextDisabled("Mute players on the Match page.");
    }
  }
}

// In an online match: its players, your team first, each with a Mute button. Muting silences
// their voice and hides their chat messages (online/client/social/voice.h IsMuted, online/client/social/chat.cpp).
void NhlEnhancementsDialog::DrawMatchTab() {
  const nhl::voice::Status vs = nhl::voice::GetStatus();
  rinkside::Note(vs.team_only ? "Muting a player silences their voice and hides their chat messages. In EASHL you "
                                "hear your own team only."
                              : "Muting a player silences their voice and hides their chat messages.");
  // Forfeit (team games, online/client/match/forfeit.h): start a vote for your team, or answer the one going on.
  const nhl::forfeit::State ff = nhl::forfeit::Get();
  if (ff.available) {
    rinkside::Section("Forfeit");
    if (ff.active) {
      char help[160];
      std::snprintf(help, sizeof(help), "Started by %s. %d of %d accepted, %d s left.%s", ff.starter.c_str(), ff.yes,
                    ff.needed, ff.seconds, ff.mine == 1 ? " You accepted." : ff.mine == 2 ? " You declined." : "");
      const float w = rinkside::ButtonWidth("Accept") + U(8) + rinkside::ButtonWidth("Decline");
      RowBegin("Forfeit the match?", help, w);
      ImGui::BeginDisabled(ff.mine != 0);
      if (rinkside::Button("Accept", rinkside::Kind::Solid, ImVec2(rinkside::ButtonWidth("Accept"), 0)))
        nhl::forfeit::Vote(true);
      ImGui::SameLine(0, U(8));
      if (rinkside::Button("Decline", rinkside::Kind::Line, ImVec2(rinkside::ButtonWidth("Decline"), 0)))
        nhl::forfeit::Vote(false);
      ImGui::EndDisabled();
      RowEnd();
    } else {
      const std::string help = ff.allowed ? std::string("Starts a vote: your team forfeits when every human on it accepts "
                                                        "(F8 accept, F9 decline). Your team takes the loss.")
                                          : ff.why_not;
      RowBegin("Forfeit the match", help.c_str(), rinkside::ButtonWidth("Forfeit"));
      ImGui::BeginDisabled(!ff.allowed);
      if (rinkside::Button("Forfeit", rinkside::Kind::Line, ImVec2(rinkside::ButtonWidth("Forfeit"), 0)))
        nhl::forfeit::Start();
      ImGui::EndDisabled();
      RowEnd();
    }
  }
  // Vote kick (Online Team Play, online/client/match/vote_kick.h): the vote going on, and a Kick button per player.
  const nhl::vote_kick::State vk = nhl::vote_kick::Get();
  if (vk.active) {
    rinkside::Section("Vote kick");
    char help[160];
    std::snprintf(help, sizeof(help), "Started by %s. %d of %d voted yes, %d s left.%s", vk.starter.c_str(), vk.yes,
                  vk.needed, vk.seconds, vk.mine == 1 ? " You voted yes." : vk.mine == 2 ? " You voted no." : "");
    const std::string label = "Kick " + vk.target + "?";
    const float w = rinkside::ButtonWidth("Yes") + U(8) + rinkside::ButtonWidth("No");
    RowBegin(label.c_str(), help, w);
    ImGui::BeginDisabled(vk.mine != 0);
    if (rinkside::Button("Yes", rinkside::Kind::Solid, ImVec2(rinkside::ButtonWidth("Yes"), 0)))
      nhl::vote_kick::Vote(true);
    ImGui::SameLine(0, U(8));
    if (rinkside::Button("No", rinkside::Kind::Line, ImVec2(rinkside::ButtonWidth("No"), 0)))
      nhl::vote_kick::Vote(false);
    ImGui::EndDisabled();
    RowEnd();
  } else if (vk.available) {
    rinkside::Note("Kick starts a vote on a teammate: they are removed when every other player on your team votes "
                   "yes (F8 yes, F9 no). A team needs 3 players for a vote.");
  }
  const std::string self = nhl::account::Username();  // followed live (online/client/profile/account.h)
  // Kick only on teammates (Blaze refuses a vote on the other team).
  auto row = [&vk, &self](const nhl::voice::Member& m, bool teammate) {
    const char* state = m.muted     ? "Muted: no voice or chat messages."
                        : m.talking ? "Talking now."
                        : m.voice   ? "Voice chat on."
                                    : "Voice chat off.";
    const bool kick = vk.available && teammate && !(self.size() == m.name.size() &&
                                        std::equal(self.begin(), self.end(), m.name.begin(), [](char a, char b) {
                                          return std::tolower(uint8_t(a)) == std::tolower(uint8_t(b));
                                        }));
    const float kick_w = kick ? U(8) + rinkside::ButtonWidth("Kick") : 0.0f;
    RowBegin(m.name.c_str(), state, rinkside::ButtonWidth("Unmute") + kick_w);
    ImGui::PushID(m.name.c_str());
    if (rinkside::Button(m.muted ? "Unmute" : "Mute", m.muted ? rinkside::Kind::Solid : rinkside::Kind::Line,
                         ImVec2(rinkside::ButtonWidth("Unmute"), 0)))
      nhl::voice::SetMuted(m.name, !m.muted);
    if (kick) {
      ImGui::SameLine(0, U(8));
      ImGui::BeginDisabled(vk.active);
      if (rinkside::Button("Kick", rinkside::Kind::Line, ImVec2(rinkside::ButtonWidth("Kick"), 0)))
        nhl::vote_kick::Start(m.name);
      ImGui::EndDisabled();
    }
    ImGui::PopID();
    RowEnd();
  };
  std::vector<const nhl::voice::Member*> team, others, unknown;
  for (const auto& m : vs.members) {
    if (vs.side < 0 || m.side < 0) unknown.push_back(&m);
    else (m.side == vs.side ? team : others).push_back(&m);
  }
  if (vs.members.empty()) {
    rinkside::Section("Players");
    ImGui::TextDisabled("The other players show here as their games join the match.");
    return;
  }
  if (!team.empty() || vs.side >= 0) {
    rinkside::Section("Your team");
    if (team.empty()) ImGui::TextDisabled("Only you on your team.");
    for (const auto* m : team) row(*m, true);
  }
  if (!others.empty()) {
    rinkside::Section("Other team");
    for (const auto* m : others) row(*m, false);
  }
  if (!unknown.empty()) {
    rinkside::Section(team.empty() && others.empty() ? "Players" : "Other players");
    for (const auto* m : unknown) row(*m, false);
  }
}

void NhlEnhancementsDialog::DrawFriendsTab() {
  const rinkside::Palette& pal = rinkside::P();
  std::string inviter, what;
  bool league = false;
  if (nhl::online::Enabled() && nhl::online::PendingInvite(&inviter, &what, &league)) {
    ImGui::Dummy(ImVec2(0, U(8)));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.ground2);
    ImGui::BeginChild("##invite", ImVec2(0, 0),
                      ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding |
                          ImGuiChildFlags_NavFlattened);
    ImGui::PushFont(g_menu_bold, U(26));
    ImGui::Text("%s invited you to %s", inviter.c_str(), what.empty() ? "play" : what.c_str());
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, U(2)));
    if (league) {
      ImGui::TextWrapped("Join it from GM Connected > Search Leagues: it's at the top.");
      if (rinkside::Button("OK", rinkside::Kind::Solid)) nhl::online::AnswerInvite(false);
    } else {
      if (rinkside::Button("Accept", rinkside::Kind::Solid)) nhl::online::AnswerInvite(true);
      ImGui::SameLine();
      if (rinkside::Button("Decline", rinkside::Kind::Line)) nhl::online::AnswerInvite(false);
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
  }
  if (!nhl::account::Available()) {
    rinkside::Section("Friends");
    ImGui::TextWrapped("Sign in to the RinkSide launcher and start the game from it to see your "
                       "friends here.");
    return;
  }
  // Keep presence fresh while the tab is open.
  if (ImGui::GetTime() - friends_polled_at_ > 15.0) {
    nhl::account::RefreshFriends();
    friends_polled_at_ = ImGui::GetTime();
  }
  const nhl::account::Friends f = nhl::account::GetFriends();
  const std::string error = nhl::account::LastError();
  if (!error.empty()) {
    ImGui::Dummy(ImVec2(0, U(4)));
    ImGui::TextColored(pal.bad, "%s", error.c_str());
  }
  if (const std::string action = nhl::account::LastAction(); !action.empty()) {
    ImGui::Dummy(ImVec2(0, U(4)));
    rinkside::Note(action.c_str());
  }

  if (!f.incoming.empty()) {
    rinkside::Section("Friend requests");
    for (const std::string& name : f.incoming) {
      ImGui::PushID(name.c_str());
      const float bw = PillWidth("Accept") + PillWidth("Decline") + ImGui::GetStyle().ItemSpacing.x;
      const float top = PersonBegin(name, "Wants to be friends", pal.warn, false, false, bw);
      if (rinkside::Button("Accept", rinkside::Kind::Solid)) nhl::account::AddFriend(name);
      NextButton();
      if (rinkside::Button("Decline", rinkside::Kind::Line)) nhl::account::RemoveFriend(name);
      PersonEnd(top);
      ImGui::PopID();
    }
  }

  rinkside::Section("Friends");
  if (!f.loaded) {
    rinkside::Note("Loading...");
  } else if (f.friends.empty()) {
    rinkside::Note("No friends yet: add one by username below.");
  } else {
    int online = 0;
    for (const auto& fr : f.friends) online += fr.online;
    char count[32];
    std::snprintf(count, sizeof(count), "%d online", online);
    rinkside::Chip(count, online ? pal.good : pal.ink3);
    ImGui::Dummy(ImVec2(0, U(2)));
    for (const auto& fr : f.friends) {
      ImGui::PushID(fr.username.c_str());
      const std::string status = !fr.status.empty() ? fr.status : fr.online ? "In game" : "Offline";
      const float top =
          PersonBegin(fr.username, status, fr.online ? pal.good : pal.ink3, fr.online, !fr.online, PillWidth("Remove"));
      if (rinkside::Button("Remove", rinkside::Kind::Ghost)) nhl::account::RemoveFriend(fr.username);
      PersonEnd(top);
      ImGui::PopID();
    }
  }
  if (!f.outgoing.empty()) {
    std::string waiting = "Waiting for: ";
    for (size_t i = 0; i < f.outgoing.size(); ++i) waiting += (i ? ", " : "") + f.outgoing[i];
    ImGui::Dummy(ImVec2(0, U(2)));
    rinkside::Note(waiting.c_str());
  }

  // Everyone active on RinkSide and what they're doing (queueing for which mode, playing,
  // in the menus or only the launcher open); Add sends a friend request.
  rinkside::Section("Players online");
  if (!f.loaded) {
    rinkside::Note("Loading...");
  } else if (f.online.empty()) {
    rinkside::Note("Nobody else is online right now.");
  } else {
    char count[32];
    std::snprintf(count, sizeof(count), "%d online", static_cast<int>(f.online.size()));
    rinkside::Chip(count, pal.good);
    ImGui::Dummy(ImVec2(0, U(2)));
    const std::string me = nhl::account::Username();
    const auto same = [](const std::string& a, const std::string& b) {
      return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
             });
    };
    for (const auto& p : f.online) {
      ImGui::PushID(("online:" + p.username).c_str());
      const bool known = same(p.username, me) ||
                         std::any_of(f.friends.begin(), f.friends.end(),
                                     [&](const auto& fr) { return same(fr.username, p.username); }) ||
                         std::any_of(f.outgoing.begin(), f.outgoing.end(),
                                     [&](const auto& n) { return same(n, p.username); });
      const float top = PersonBegin(p.username, p.status, pal.ink3, true, false, known ? 0.0f : PillWidth("Add"));
      if (!known && rinkside::Button("Add", rinkside::Kind::Line)) nhl::account::AddFriend(p.username);
      PersonEnd(top);
      ImGui::PopID();
    }
  }

  rinkside::Section("Add a friend");
  ImGui::SetNextItemWidth(U(320));
  const bool enter = ImGui::InputTextWithHint("##add_friend", "Username", add_friend_,
                                              sizeof(add_friend_),
                                              ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::SameLine();
  if ((rinkside::Button("Send request", rinkside::Kind::Solid, ImVec2(0, ImGui::GetFrameHeight())) || enter) &&
      add_friend_[0]) {
    nhl::account::AddFriend(add_friend_);
    add_friend_[0] = 0;
  }
  ImGui::Dummy(ImVec2(0, U(6)));
  rinkside::Note("To play a friend: Online Versus, Play a Friend, then invite them from the team screen. A game "
                 "invite shows at the bottom of the screen; it's here on Friends too.");
}

// The Profile tab's scorer card picker (online/client/ui/nhl_scorer_backgrounds.h): a live preview of
// your goal card in the chosen background, < and > to browse, Equip for an unlocked one; a locked one
// shows its challenge and your progress (your career EASHL line from the match server, fetched in the
// background when the tab opens and every minute while it stays open).
namespace scorer_card_picker {
// The X presses the picker has seen (g_pad_x_presses, FeedGamepadNav).
uint32_t g_x_used = 0;
namespace bg = nhl::ui::scorer_backgrounds;
struct Fetched {
  std::mutex mutex;
  bg::Progress progress;
  std::string user;
  std::chrono::steady_clock::time_point at{};
  bool fetching = false;
};
Fetched& State() {
  static Fetched f;
  return f;
}
bg::Progress Progress(const std::string& user) {
  // Tests: NHL_SCORER_CARD_PROGRESS=games,wins,goals,assists,points[,level,level_xp,level_next] stands in
  // for the server's line (grants still come from the server).
  static const std::optional<bg::Progress> forced = []() -> std::optional<bg::Progress> {
    const char* v = std::getenv("NHL_SCORER_CARD_PROGRESS");
    bg::Progress p;
    if (!v || std::sscanf(v, "%d,%d,%d,%d,%d,%d,%d,%d", &p.games, &p.wins, &p.goals, &p.assists, &p.points, &p.level,
                          &p.level_xp, &p.level_next) < 5)
      return std::nullopt;
    p.known = true;
    return p;
  }();
  Fetched& f = State();
  std::lock_guard lock(f.mutex);
  const auto now = std::chrono::steady_clock::now();
  if (!f.fetching && (f.user != user || now - f.at > std::chrono::seconds(60))) {
    if (f.user != user) f.progress = {};
    f.user = user;
    f.at = now;
    f.fetching = true;
    std::thread([user] {
      const auto line = nhl::name_tags::FetchOtpLine(user, 5000);
      auto granted = nhl::name_tags::FetchGrantedCards(user, 5000);
      Fetched& f = State();
      std::lock_guard lock(f.mutex);
      f.fetching = false;
      if (f.user != user) return;
      if (granted) f.progress.granted = std::move(*granted);
      if (!line) return;
      f.progress.known = true;
      f.progress.games = line->games;
      f.progress.wins = line->wins;
      f.progress.points = line->points;
      f.progress.goals = std::max(line->goals, 0);
      f.progress.assists = std::max(line->assists, 0);
      f.progress.level = line->level;
      f.progress.level_xp = std::max(line->level_xp, 0);
      f.progress.level_next = std::max(line->level_next, 0);
    }).detach();
  }
  if (forced) {
    bg::Progress p = *forced;
    p.granted = f.progress.granted;
    return p;
  }
  return f.progress;
}

// A padlock, `size` tall, centred on `at`.
void Padlock(ImDrawList* dl, ImVec2 at, float size, ImU32 col) {
  const float w = size * 0.78f, body = size * 0.58f;
  const ImVec2 b0(at.x - w / 2, at.y + size / 2 - body), b1(at.x + w / 2, at.y + size / 2);
  dl->PathArcTo(ImVec2(at.x, b0.y), w * 0.32f, 3.14159f, 6.28318f, 16);
  dl->PathStroke(col, 0, size * 0.11f);
  dl->AddLine(ImVec2(at.x - w * 0.32f, b0.y), ImVec2(at.x - w * 0.32f, b0.y + size * 0.05f), col, size * 0.11f);
  dl->AddLine(ImVec2(at.x + w * 0.32f, b0.y), ImVec2(at.x + w * 0.32f, b0.y + size * 0.05f), col, size * 0.11f);
  dl->AddRectFilled(b0, b1, col, size * 0.08f);
}

void Draw(rex::ui::ImGuiDrawer* drawer, const std::string& user, float x0, float avail) {
  const rinkside::Palette& pal = rinkside::P();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  size_t total = 0;
  const bg::Background* every = bg::All(&total);
  const bg::Progress progress = Progress(user);
  // The ones listed: a secret one only once it's unlocked (no padlock, no hint before).
  std::vector<const bg::Background*> all;
  for (size_t i = 0; i < total; ++i)
    if (bg::Listed(every[i], progress)) all.push_back(&every[i]);
  const size_t count = all.size();
  const std::string equipped = bg::Find(bg::Equipped()).id;
  static int shown = -1;  // the background on view
  if (shown < 0 || shown >= int(count)) {
    shown = 0;
    for (size_t i = 0; i < count; ++i)
      if (equipped == all[i]->id) shown = int(i);
  }
  // Controller: Y shows the next card, X equips the one on view (D-pad and A move through the menu).
  if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false)) shown = (shown + 1) % int(count);
  const uint32_t x_presses = g_pad_x_presses.load(std::memory_order_relaxed);
  // Only presses since the last frame it drew count: X pressed elsewhere in the menu, or while it
  // was shut, equips nothing when the Profile tab shows again.
  static int last_frame = -2;
  const bool pad_equip = last_frame == ImGui::GetFrameCount() - 1 && x_presses != g_x_used;
  last_frame = ImGui::GetFrameCount();
  g_x_used = x_presses;
  const bg::Background& b = *all[shown];
  const bool unlocked = bg::Unlocked(b, progress), is_equipped = equipped == b.id;
  {  // Log what is on view when it changes (tools/e2e/scorer_card_picker_test.ps1).
    static std::string logged;
    const std::string now = std::string(b.id) + (unlocked ? " unlocked" : " locked") + (is_equipped ? " equipped" : "");
    if (now != logged) {
      logged = now;
      REXLOG_INFO("[scorer-card] showing {}", now);
    }
  }

  // Player level: the badge, "Level N", a bar for the XP to the next one.
  ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.6f));
  {
    const float badge_r = U(30);
    const ImVec2 o = ImGui::GetCursorScreenPos();
    const auto ext = nhl::ui::level_badge::ExtentOf(progress.level);
    const ImVec2 centre(o.x + badge_r * ext.side, o.y + badge_r * ext.up);
    nhl::ui::level_badge::Draw(dl, ImGui::GetFont(), centre, badge_r, progress.level, 1.0f, ImGui::GetTime());
    const float tx = x0 + badge_r * 2 * ext.side + U(16);
    const float row_top = ImGui::GetCursorPosY();
    ImGui::SetCursorPos(ImVec2(tx, row_top + U(4)));
    ImGui::PushFont(g_menu_bold, ImGui::GetFontSize() * 1.25f);
    if (progress.level >= 1)
      ImGui::Text("Level %d", progress.level);
    else
      ImGui::TextUnformatted("Level");
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::TextColored(pal.ink3, "%s", nhl::ui::level_badge::TierOf(progress.level).name);
    const float bar_w = x0 + avail - tx, bar_h = U(8);
    ImGui::SetCursorPosX(tx);
    const ImVec2 b0 = ImGui::GetCursorScreenPos();
    const float done = progress.level >= nhl::ui::level_badge::kMaxLevel ? 1.0f
                       : progress.level_next > 0 ? std::clamp(float(progress.level_xp) / float(progress.level_next), 0.0f, 1.0f)
                                                 : 0.0f;
    dl->AddRectFilled(b0, ImVec2(b0.x + bar_w, b0.y + bar_h), IM_COL32(255, 255, 255, 30), bar_h / 2);
    if (done > 0)
      dl->AddRectFilled(b0, ImVec2(b0.x + bar_w * done, b0.y + bar_h),
                        nhl::ui::scorer_backgrounds::Color(nhl::ui::level_badge::TierOf(progress.level).mid, 1.0f), bar_h / 2);
    ImGui::Dummy(ImVec2(bar_w, bar_h + U(4)));
    ImGui::SetCursorPosX(tx);
    char what[96];
    if (progress.level < 1)
      std::snprintf(what, sizeof(what), "Play EASHL / Team Play games to earn XP.");
    else if (progress.level >= nhl::ui::level_badge::kMaxLevel)
      std::snprintf(what, sizeof(what), "Top level reached.");
    else
      std::snprintf(what, sizeof(what), "%d / %d XP to level %d", progress.level_xp, progress.level_next, progress.level + 1);
    ImGui::TextColored(pal.ink3, "%s", what);
    {  // Log what it shows when it changes (E2E).
      static std::string logged;
      const std::string now = std::to_string(progress.level) + " " + what;
      if (now != logged) {
        logged = now;
        REXLOG_INFO("[player-level] profile shows level {}", now);
      }
    }
    ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY(), row_top + badge_r * (ext.up + 1.05f)));
  }

  // Heading, with how many are unlocked at the right.
  ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.6f));
  const float y = ImGui::GetCursorPosY();
  ImGui::PushFont(g_menu_bold, ImGui::GetFontSize() * 1.25f);
  ImGui::TextUnformatted("Scorer card");
  ImGui::PopFont();
  {
    int open = 0;
    for (size_t i = 0; i < count; ++i) open += bg::Unlocked(*all[i], progress) ? 1 : 0;
    char tally[32];
    std::snprintf(tally, sizeof(tally), "%d of %d unlocked", open, int(count));
    ImGui::SameLine(x0 + avail - ImGui::CalcTextSize(tally).x);
    ImGui::SetCursorPosY(y + U(6));
    ImGui::TextColored(pal.ink3, "%s", tally);
  }
  rinkside::Note("The card over you when you score in EASHL. Y: next card, X: equip.");
  ImGui::Dummy(ImVec2(0, U(6)));

  // Preview between the arrows: your card, as it shows over you after a goal.
  const float arrow = rinkside::ButtonHeight();
  const float room = avail - 2 * (arrow + U(16));
  const float s = std::min(room / nhl::ui::kScorerCardWidth, 1.4f) * 0.98f;
  const float card_w = nhl::ui::kScorerCardWidth * s, card_h = (nhl::ui::kScorerCardHeight + 10) * s;
  const ImVec2 top = ImGui::GetCursorScreenPos();
  const float row_y = ImGui::GetCursorPosY();
  ImGui::SetCursorPosY(row_y + (card_h - arrow) * 0.5f);
  if (rinkside::Button("<##scorer_prev", rinkside::Kind::Line, ImVec2(arrow, arrow)))
    shown = (shown + int(count) - 1) % int(count);
  ImGui::SameLine(x0 + avail - arrow);
  ImGui::SetCursorPosY(row_y + (card_h - arrow) * 0.5f);
  if (rinkside::Button(">##scorer_next", rinkside::Kind::Line, ImVec2(arrow, arrow))) shown = (shown + 1) % int(count);
  const ImVec2 at(top.x + (avail - card_w) * 0.5f, top.y);
  // The preview loops its animation every 6 s, as a card's life.
  const float t = std::fmod(float(ImGui::GetTime()), 6.0f);
  nhl::scorer_banner::Banner card;
  card.gamertag = user;
  card.goals_this_game = 1;
  if (progress.known) {
    card.goals = progress.goals;
    card.assists = progress.assists;
    card.points = progress.points;
    card.games = progress.games;
    card.level = progress.level;
  }
  nhl::ui::DrawScorerCard(dl, drawer, card, b.id, at, s, unlocked ? 1.0f : 0.55f, t, at.x + card_w / 2);
  if (!unlocked) {
    const ImVec2 b0(at.x, at.y + nhl::ui::kScorerTabHeight * s), b1(at.x + card_w, at.y + nhl::ui::kScorerCardHeight * s);
    dl->AddRectFilled(b0, b1, IM_COL32(8, 10, 16, 120));
    Padlock(dl, ImVec2((b0.x + b1.x) / 2, (b0.y + b1.y) / 2), 30 * s, IM_COL32(255, 255, 255, 235));
  }
  ImGui::SetCursorPosY(row_y + card_h);

  // Dots: where this one is in the list; filled for unlocked ones.
  {
    // Closer together when the list is longer than the row.
    const float step = std::min(U(17), avail / float(std::max<size_t>(count, 1))), d = std::min(U(7), step * 0.55f), gap = step - d;
    const ImVec2 o = ImGui::GetCursorScreenPos();
    const float start = o.x + (avail - (d * float(count) + gap * float(count - 1))) * 0.5f;
    for (size_t i = 0; i < count; ++i) {
      const ImVec2 cc(start + float(i) * (d + gap) + d / 2, o.y + d / 2);
      if (int(i) == shown) dl->AddCircleFilled(cc, d * 0.75f, rinkside::U32(pal.ink), 16);
      else if (bg::Unlocked(*all[i], progress)) dl->AddCircleFilled(cc, d / 2, rinkside::U32(pal.ink3), 16);
      else dl->AddCircle(cc, d / 2, rinkside::U32(pal.ink3), 16, 1.2f);
    }
    ImGui::Dummy(ImVec2(avail, d + U(10)));
  }

  // Its name, then: Equipped, an Equip button, or the challenge with your progress.
  const float line_y = ImGui::GetCursorPosY();
  ImGui::PushFont(g_menu_bold, ImGui::GetFontSize() * 1.1f);
  ImGui::TextUnformatted(b.name);
  ImGui::PopFont();
  const float bw = PillWidth("Equip"), bh = rinkside::ButtonHeight();
  if (unlocked) {
    ImGui::SameLine(x0 + avail - (is_equipped ? PillWidth("Equipped") : bw));
    ImGui::SetCursorPosY(line_y);
    if (is_equipped) {
      rinkside::Chip("Equipped", pal.good);
    } else if (rinkside::Button("Equip##scorer_card", rinkside::Kind::Solid) || pad_equip) {
      bg::Equip(b.id);
      REXLOG_INFO("[scorer-card] equipped {}", b.id);
    }
    ImGui::SetCursorPosY(line_y + std::max(bh, ImGui::GetTextLineHeight() * 1.1f) + U(4));
    rinkside::Note(b.stat == bg::Stat::kNone     ? "Everyone's card. Its colour comes from your profile picture."
                   : b.stat == bg::Stat::kSecret ? "You found it. Up, up, down, down..."
                   : b.stat == bg::Stat::kRandom ? "Redeemed in the launcher. Every 5 EASHL games earn another."
                                                 : "Unlocked.");
    if (const std::string why = bg::EquipError(); !why.empty()) rinkside::Note(("Couldn't equip: " + why).c_str());
  } else {
    char text[128];
    const bool chance = b.stat == bg::Stat::kGranted || b.stat == bg::Stat::kRandom;  // nothing to count toward this one
    if (chance) {
      std::snprintf(text, sizeof(text), "Locked: %s.", b.challenge);
    } else if (!progress.known) {
      std::snprintf(text, sizeof(text), "Locked: %s. Loading your progress...", b.challenge);
    } else {
      std::snprintf(text, sizeof(text), "Locked: %s (%d / %d).", b.challenge,
                    std::min(bg::ProgressOf(b, progress), b.need), b.need);
    }
    rinkside::Note(text);
    if (progress.known && !chance) {
      // A progress bar under the challenge.
      const ImVec2 o = ImGui::GetCursorScreenPos();
      const float w = std::min(avail, U(360)), h = U(6);
      const float f = std::clamp(float(bg::ProgressOf(b, progress)) / float(b.need), 0.0f, 1.0f);
      dl->AddRectFilled(o, ImVec2(o.x + w, o.y + h), rinkside::U32(pal.ground2), h / 2);
      if (f > 0) dl->AddRectFilled(o, ImVec2(o.x + w * f, o.y + h), rinkside::U32(pal.ink), h / 2);
      ImGui::Dummy(ImVec2(w, h + U(4)));
    }
  }
}
}  // namespace scorer_card_picker

void NhlEnhancementsDialog::DrawProfileTab() {  const rinkside::Palette& pal = rinkside::P();
  // Discord Rich Presence (online/client/social/discord_presence.h), signed in or not.
  {
    static bool discord = nhl::LoadDiscordPresence();
    rinkside::Section("Discord");
    RowBegin("Show on Discord",
             "Your Discord profile shows that you're playing RinkSide: the mode, and in a match the "
             "score and the clock. Needs the Discord app open on this PC.",
             ToggleWidth(), true);
    if (rinkside::Toggle("##discord_presence", &discord)) nhl::SaveDiscordPresence(discord);
    RowEnd();
  }
  if (!nhl::account::Available()) {
    rinkside::Section("Profile");
    ImGui::TextWrapped("Sign in to the RinkSide launcher and start the game from it to see your "
                       "rank and record here.");
    return;
  }
  const nhl::account::Profile pr = nhl::account::GetProfile();
  if (!pr.loaded) {
    const std::string error = nhl::account::LastError();
    ImGui::Dummy(ImVec2(0, U(16)));
    rinkside::Note(error.empty() ? "Loading your profile..." : error.c_str());
    return;
  }
  const bool placed = !pr.rank.empty() && pr.rank != "Unranked";
  const int rank = placed ? rinkside::EloRankIndex(pr.rating) : -1;
  const ImVec4 rank_color = placed ? pal.rank[rank] : pal.ink2;
  ImDrawList* dl = ImGui::GetWindowDrawList();

  // Who and where: your picture, the name, the rating.
  ImGui::Dummy(ImVec2(0, U(14)));
  const float x0 = ImGui::GetCursorPosX(), avail = ImGui::GetContentRegionAvail().x;
  const float top = ImGui::GetCursorPosY(), badge = U(104);
  // Your picture (or initial); the rank is the chip under your name.
  ImGui::SetCursorPosY(top + U(2));
  DrawFace(pr.username, pr.avatar, U(100));
  ImGui::SameLine(0, U(22));
  ImGui::SetCursorPosY(top + U(10));
  ImGui::BeginGroup();
  ImGui::PushFont(g_menu_bold, U(44));
  ImGui::TextUnformatted(pr.username.c_str());
  ImGui::PopFont();
  char placement[48];
  std::snprintf(placement, sizeof(placement), "Placement %d/%d", pr.placement_played, pr.placement_required);
  rinkside::Chip(placed ? pr.rank.c_str() : placement, rank_color);
  ImGui::EndGroup();
  // The rating (or the placement games) at the right, in the rank's colour.
  {
    char big[32], caption[32];
    if (placed) {
      std::snprintf(big, sizeof(big), "%d", pr.rating);
      std::snprintf(caption, sizeof(caption), "Rating");
    } else {
      std::snprintf(big, sizeof(big), "%d/%d", pr.placement_played, pr.placement_required);
      std::snprintf(caption, sizeof(caption), "Placement games");
    }
    ImFont* bold = g_menu_bold ? g_menu_bold : ImGui::GetFont();
    const float bs = U(64);
    const ImVec2 bsz = bold->CalcTextSizeA(bs, FLT_MAX, 0, big);
    const float right = ImGui::GetWindowPos().x + x0 + avail - ImGui::GetScrollX();
    const float y = ImGui::GetWindowPos().y + top + U(8) - ImGui::GetScrollY();
    dl->AddText(bold, bs, ImVec2(right - bsz.x, y), rinkside::U32(placed ? rank_color : pal.ink), big);
    ImFont* semi = g_menu_semibold ? g_menu_semibold : ImGui::GetFont();
    const float cs = U(14);
    const ImVec2 csz = semi->CalcTextSizeA(cs, FLT_MAX, 0, caption);
    dl->AddText(semi, cs, ImVec2(right - csz.x, y + bsz.y * 0.92f), rinkside::U32(pal.ink3), caption);
  }
  ImGui::SetCursorPosY(top + badge + U(18));

  // The record, as cards.
  {
    char record[32], games[16], pct[16], goals[32];
    std::snprintf(record, sizeof(record), "%d-%d-%d", pr.wins, pr.losses, pr.draws);
    std::snprintf(games, sizeof(games), "%d", pr.games);
    std::snprintf(pct, sizeof(pct), "%d%%", pr.games > 0 ? int(std::lround(100.0 * pr.wins / pr.games)) : 0);
    std::snprintf(goals, sizeof(goals), "%d:%d", pr.goals_for, pr.goals_against);
    const char* captions[] = {"Record", "Games", "Win rate", "Goals for:against"};
    const char* values[] = {record, games, pct, goals};
    const float gap = U(12), w = (avail - gap * 3) / 4, h = U(92);
    const ImVec2 base = ImGui::GetCursorScreenPos();
    ImFont* semi = g_menu_semibold ? g_menu_semibold : ImGui::GetFont();
    ImFont* bold = g_menu_bold ? g_menu_bold : ImGui::GetFont();
    for (int i = 0; i < 4; ++i) {
      const ImVec2 a(base.x + (w + gap) * float(i), base.y), b(a.x + w, a.y + h);
      dl->AddRectFilled(a, b, rinkside::U32(pal.ground2), U(18));
      dl->AddText(semi, U(14), ImVec2(a.x + U(18), a.y + U(14)), rinkside::U32(pal.ink2), captions[i]);
      dl->AddText(bold, U(34), ImVec2(a.x + U(18), a.y + U(38)), rinkside::U32(pal.ink), values[i]);
    }
    ImGui::Dummy(ImVec2(avail, h));
  }

  nhl::ui::name_colors::Draw(pr.username, g_menu_bold);

  // Your goal card: preview, browse, equip (unlockable backgrounds).
  scorer_card_picker::Draw(imgui_drawer(), pr.username, x0, avail);

  // Recent games, with a Refresh at the right of the heading.
  {
    ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.6f));
    const float y = ImGui::GetCursorPosY();
    ImGui::PushFont(g_menu_bold, ImGui::GetFontSize() * 1.25f);
    ImGui::TextUnformatted("Recent games");
    const float heading_h = ImGui::GetTextLineHeight();
    ImGui::PopFont();
    const float bw = PillWidth("Refresh"), bh = rinkside::ButtonHeight();
    ImGui::SameLine(x0 + avail - bw);
    ImGui::SetCursorPosY(y + (heading_h - bh) * 0.5f);
    if (rinkside::Button("Refresh", rinkside::Kind::Ghost)) nhl::account::RefreshProfile();
    ImGui::SetCursorPosY(y + std::max(heading_h, bh) + ImGui::GetFontSize() * 0.15f);
  }
  if (pr.recent.empty()) {
    rinkside::Note("No recent matches yet.");
  } else if (ImGui::BeginTable("##recent", 4, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp |
                                                  ImGuiTableFlags_PadOuterX)) {
    ImGui::TableSetupColumn("Result", ImGuiTableColumnFlags_WidthFixed, U(70));
    ImGui::TableSetupColumn("Opponent", ImGuiTableColumnFlags_WidthStretch, 2.5f);
    ImGui::TableSetupColumn("Score", ImGuiTableColumnFlags_WidthFixed, U(90));
    ImGui::TableSetupColumn("Rating", ImGuiTableColumnFlags_WidthFixed, U(130));
    ImGui::PushStyleColor(ImGuiCol_Text, pal.ink3);
    ImGui::PushFont(g_menu_semibold, ImGui::GetFontSize() * 0.78f);
    ImGui::TableHeadersRow();
    ImGui::PopFont();
    ImGui::PopStyleColor();
    for (const auto& g : pr.recent) {
      const bool complete = g.confirmed && g.my_score >= 0 && g.their_score >= 0;
      ImGui::TableNextRow(ImGuiTableRowFlags_None, U(46));
      ImGui::TableSetColumnIndex(0);
      {
        // W / L / D in a circle: filled for a win, outlined otherwise.
        const char* letter = !complete ? "-" : g.my_score > g.their_score ? "W" : g.my_score < g.their_score ? "L" : "D";
        const float d = U(30);
        const ImVec2 c0 = ImGui::GetCursorScreenPos();
        const ImVec2 c(c0.x + d * 0.5f, c0.y + d * 0.5f + U(4));
        const bool win = complete && g.my_score > g.their_score;
        if (win) {
          dl->AddCircleFilled(c, d * 0.5f, rinkside::U32(pal.ink), 32);
        } else {
          dl->AddCircle(c, d * 0.5f - 0.75f, rinkside::U32(complete ? pal.ink : pal.rule2), 32, 1.5f);
        }
        ImFont* bold = g_menu_bold ? g_menu_bold : ImGui::GetFont();
        const ImVec2 ls = bold->CalcTextSizeA(U(14), FLT_MAX, 0, letter);
        dl->AddText(bold, U(14), ImVec2(c.x - ls.x * 0.5f, c.y - ls.y * 0.5f),
                    rinkside::U32(win ? pal.ground : complete ? pal.ink : pal.ink3), letter);
        ImGui::Dummy(ImVec2(d, d + U(8)));
      }
      ImGui::TableSetColumnIndex(1);
      ImGui::SetCursorPosY(ImGui::GetCursorPosY() + U(8));
      ImGui::PushFont(g_menu_semibold, 0.0f);
      ImGui::Text("vs %s", g.opponent.c_str());
      ImGui::PopFont();
      ImGui::TableSetColumnIndex(2);
      ImGui::SetCursorPosY(ImGui::GetCursorPosY() + U(5));
      if (g.my_score >= 0 && g.their_score >= 0) {
        ImGui::PushFont(g_menu_bold, U(22));
        ImGui::Text("%d-%d", g.my_score, g.their_score);
        ImGui::PopFont();
      } else {
        ImGui::TextDisabled("-");
      }
      ImGui::TableSetColumnIndex(3);
      ImGui::SetCursorPosY(ImGui::GetCursorPosY() + U(8));
      if (!g.ranked) {
        ImGui::TextDisabled("Unranked");
      } else if (!g.confirmed) {
        ImGui::TextDisabled("Pending");
      } else if (g.has_elo) {
        const ImVec4 color = g.elo_change > 0 ? pal.good : g.elo_change < 0 ? pal.bad : pal.ink3;
        ImGui::PushFont(g_menu_semibold, 0.0f);
        ImGui::TextColored(color, "%.0f  %+.0f", g.elo_after, g.elo_change);
        ImGui::PopFont();
      } else {
        ImGui::TextDisabled("-");
      }
    }
    ImGui::EndTable();
  }
}

// Developers only (NHL_DEV_OVERLAYS): color grade, engine tunables, RE tools.
void NhlEnhancementsDialog::DrawDeveloperTab(bool friend_game) {
  if (ImGui::CollapsingHeader("Color grade")) {
    bool grade_on = REXCVAR_GET(present_grade_enable);
    if (ImGui::Checkbox("Enable color grade", &grade_on)) {
      REXCVAR_SET(present_grade_enable, grade_on);
      nhl::SaveGradeEnable(grade_on);
    }
    ImGui::BeginDisabled(!grade_on);
    auto grade_slider = [](const char* label, float lo, float hi, double (*getter)(),
                           void (*setter)(double), void (*saver)(double)) {
      float v = static_cast<float>(getter());
      if (ImGui::SliderFloat(label, &v, lo, hi, "%.2f")) {
        setter(double(v));
        saver(double(v));
      }
    };
    grade_slider("Exposure (EV)", -2.0f, 2.0f, [] { return REXCVAR_GET(present_grade_exposure); },
                 [](double v) { REXCVAR_SET(present_grade_exposure, v); }, &nhl::SaveGradeExposure);
    grade_slider("Contrast", 0.5f, 1.5f, [] { return REXCVAR_GET(present_grade_contrast); },
                 [](double v) { REXCVAR_SET(present_grade_contrast, v); }, &nhl::SaveGradeContrast);
    grade_slider("Saturation", 0.0f, 2.0f, [] { return REXCVAR_GET(present_grade_saturation); },
                 [](double v) { REXCVAR_SET(present_grade_saturation, v); },
                 &nhl::SaveGradeSaturation);
    grade_slider("Brightness", -0.25f, 0.25f, [] { return REXCVAR_GET(present_grade_brightness); },
                 [](double v) { REXCVAR_SET(present_grade_brightness, v); },
                 &nhl::SaveGradeBrightness);
    grade_slider("Temperature (warm+)", -1.0f, 1.0f,
                 [] { return REXCVAR_GET(present_grade_temperature); },
                 [](double v) { REXCVAR_SET(present_grade_temperature, v); },
                 &nhl::SaveGradeTemperature);
    grade_slider("Tint (green+)", -1.0f, 1.0f, [] { return REXCVAR_GET(present_grade_tint); },
                 [](double v) { REXCVAR_SET(present_grade_tint, v); }, &nhl::SaveGradeTint);
    grade_slider("Filmic tone-map", 0.0f, 1.0f, [] { return REXCVAR_GET(present_grade_tonemap); },
                 [](double v) { REXCVAR_SET(present_grade_tonemap, v); }, &nhl::SaveGradeTonemap);
    ImGui::EndDisabled();
  }
  if (ImGui::CollapsingHeader("Shadows (advanced)")) {
    int softness = std::clamp(int(REXCVAR_GET(shadow_softness)), 0, 4);
    if (ImGui::SliderInt("Shadow softness", &softness, 0, 4, softness == 0 ? "off" : "%d")) {
      REXCVAR_SET(shadow_softness, softness);
      nhl::SaveShadowSoftness(softness);
    }
  }
  if (friend_game) {
    DrawTunables();
    DrawDevTools();
  } else {
    ImGui::TextDisabled("Engine Tunables and Developer Tools: in games against a friend.");
  }
}

void NhlEnhancementsDialog::DrawFooter() {
  const rinkside::Palette& p = rinkside::P();
  rinkside::Rule();
  ImGui::Dummy(ImVec2(0, U(8)));
  const float x0 = ImGui::GetCursorPosX(), avail = ImGui::GetContentRegionAvail().x;
  const float top = ImGui::GetCursorPosY(), slab = U(54);
  const float pill = rinkside::ButtonHeight();
  if (rinkside::Button(full_settings_ ? "Back" : "Resume", rinkside::Kind::Primary, ImVec2(U(230), slab))) {
    visible_ = false;
    confirm_exit_ = false;  // release the pad after the activating button comes up
  }
  ImGui::SameLine(0, U(14));
  ImGui::SetCursorPosY(top + (slab - pill) * 0.5f);
  // Forfeit beside Quit game in every online game: the Match tab's row is easy to miss. Greyed out,
  // with the reason on hover, until this player may start a vote.
  const nhl::forfeit::State ff = nhl::forfeit::Get();
  if (!full_settings_ && ff.available && !confirm_exit_) {
    ImGui::BeginDisabled(!ff.allowed || ff.active);
    if (rinkside::Button("Forfeit", rinkside::Kind::Line)) nhl::forfeit::Start();
    ImGui::EndDisabled();
    const std::string why = ff.active ? std::string("A forfeit vote is going on: F8 accept, F9 decline.") : ff.why_not;
    if (!why.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", why.c_str());
    ImGui::SameLine(0, U(8));
    ImGui::SetCursorPosY(top + (slab - pill) * 0.5f);
  }
  if (!confirm_exit_) {
    if (rinkside::Button("Quit game", rinkside::Kind::Line)) confirm_exit_ = true;
  } else {
    ImGui::SetCursorPosY(top + (slab - ImGui::GetTextLineHeight()) * 0.5f);
    ImGui::PushFont(g_menu_semibold, 0.0f);
    ImGui::TextUnformatted("Quit to desktop?");
    ImGui::PopFont();
    ImGui::SameLine(0, U(12));
    ImGui::SetCursorPosY(top + (slab - pill) * 0.5f);
    if (rinkside::Button("Quit", rinkside::Kind::Danger) && on_exit_) {
      nhl::g_block_guest_input.store(false, std::memory_order_relaxed);
      on_exit_();
    }
    ImGui::SameLine();
    ImGui::SetCursorPosY(top + (slab - pill) * 0.5f);
    if (rinkside::Button("Cancel", rinkside::Kind::Ghost)) confirm_exit_ = false;
  }
  // How to close it, at the right.
  const char* hint = full_settings_ ? (ps_buttons::PlayStationPad() ? "Circle    Back"
                                      : ps_buttons::SwitchPad() ? "A    Back" : "B    Back") : "F1 or Guide closes the menu";
  ImGui::PushFont(nullptr, ImGui::GetFontSize() * 0.82f);
  const float hw = ImGui::CalcTextSize(hint).x;
  ImGui::SameLine(x0 + avail - hw);
  ImGui::SetCursorPosY(top + (slab - ImGui::GetTextLineHeight()) * 0.5f);
  ImGui::TextColored(p.ink3, "%s", hint);
  ImGui::PopFont();
}

namespace {
// A dimmed "(?)" that shows `text` on hover. Used by the curated panels.
void HelpMarker(const char* text) {
  ImGui::SameLine();
  ImGui::TextDisabled("(?)");
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", text);
}

// Sort a tunable-tree node's children by segment (and recurse) so the browser
// renders categories alphabetically.
void SortTunNode(TunTreeNode& n) {
  std::sort(n.children.begin(), n.children.end(),
            [](const TunTreeNode& a, const TunTreeNode& b) { return a.seg < b.seg; });
  for (TunTreeNode& c : n.children) SortTunNode(c);
}

// Case-insensitive substring test (needle assumed already lowercased).
bool ContainsCi(const char* hay, const char* needle_lower) {
  if (!needle_lower[0]) return true;
  for (; *hay; ++hay) {
    const char* h = hay;
    const char* n = needle_lower;
    while (*h && *n &&
           static_cast<char>(std::tolower(static_cast<unsigned char>(*h))) == *n) {
      ++h;
      ++n;
    }
    if (!*n) return true;
  }
  return false;
}
}  // namespace

void NhlEnhancementsDialog::RefreshTunableFilter() {
  tun_filtered_.clear();
  if (!tunables_) return;
  char needle[sizeof(tun_filter_)];
  for (size_t i = 0; i < sizeof(needle); ++i)
    needle[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(tun_filter_[i])));
  const size_t count = tunables_->Count();
  for (size_t i = 0; i < count; ++i) {
    const TunableEntry e = tunables_->Info(i);
    if (tun_only_overridden_ && !tunables_->IsOverridden(i)) continue;
    // Match the gXxx name OR the human label (so a search for "injury" finds
    // both gInjury* and "Injury Occurrence Level").
    if (!ContainsCi(e.name, needle) && !(e.label[0] && ContainsCi(e.label, needle)))
      continue;
    tun_filtered_.push_back(static_cast<int>(i));
  }
  RebuildTunableTree();
}

void NhlEnhancementsDialog::EnsureTunableIndex() {
  if (tun_index_built_ || !tunables_) return;
  const size_t count = tunables_->Count();
  tun_by_name_.reserve(count * 2);
  for (size_t i = 0; i < count; ++i)
    tun_by_name_.emplace(tunables_->Info(i).name, static_cast<int>(i));
  tun_index_built_ = true;
}

int NhlEnhancementsDialog::FindTunable(const char* name) const {
  auto it = tun_by_name_.find(name);
  return it == tun_by_name_.end() ? -1 : it->second;
}

void NhlEnhancementsDialog::DrawTunables() {
  if (!tunables_) return;
  if (!ImGui::CollapsingHeader("Engine Tunables")) return;

  using State = ITunableStore::State;
  const State st = tunables_->GetState();
  if (st == State::kUnavailable) {
    ImGui::TextDisabled("No guest memory to scan on this path.");
    return;
  }
  if (st == State::kIdle) {
    ImGui::TextWrapped(
        "Live editor for the engine's 12,000+ gXxx constants (physics, AI, "
        "animation, rules). Friendly panels below; full list under Advanced. "
        "Building the index scans guest memory once.");
    if (ImGui::Button("Build tunable index")) tunables_->RequestBuild();
    return;
  }
  if (st == State::kBuilding) {
    ImGui::TextDisabled("Building tunable index\xE2\x80\xA6 (one-time scan)");
    return;
  }

  // Ready.
  EnsureTunableIndex();
  EnsureSchemaLoaded();
  ImGui::TextDisabled("%zu tunables, %zu overridden", tunables_->Count(),
                      tunables_->OverrideCount());
  if (ImGui::Button("Save")) tunables_->Save();
  ImGui::SameLine();
  if (ImGui::Button("Revert all")) {
    tunables_->ClearAll();
    tun_dirty_filter_ = true;
  }
  ImGui::SameLine();
  ImGui::TextDisabled("(saved values apply in every game against a friend)");

  // Schema-driven friendly panels (primary view).
  if (schema_state_ == 1) {
    DrawSchemaPanels();
  } else {
    ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f),
                       "tunables_schema.tsv not found next to the exe \xE2\x80\x94 "
                       "raw list only.");
  }

  // The full raw browser (every gXxx by category) stays as a fallback.
  if (ImGui::CollapsingHeader("Advanced \xE2\x80\x94 raw list")) {
    DrawTunableAdvanced();
  }
}

// --- Schema-driven panels -------------------------------------------------

void NhlEnhancementsDialog::EnsureSchemaLoaded() {
  if (schema_state_ != 0) return;
  const std::filesystem::path path =
      rex::filesystem::GetExecutableFolder() / "tunables_schema.tsv";
  std::ifstream f(path);
  if (!f) {
    schema_state_ = 2;  // missing
    return;
  }
  auto to_f = [](const std::string& s, bool& has) -> float {
    if (s.empty()) { has = false; return 0.0f; }
    has = true;
    return std::strtof(s.c_str(), nullptr);
  };
  std::string line;
  while (std::getline(f, line)) {
    if (line.empty()) continue;
    // Split into 11 tab-separated fields.
    std::string col[11];
    size_t start = 0;
    int n = 0;
    for (; n < 11; ++n) {
      const size_t tab = line.find('\t', start);
      if (tab == std::string::npos || n == 10) {
        col[n] = line.substr(start);
        ++n;
        break;
      }
      col[n] = line.substr(start, tab - start);
      start = tab + 1;
    }
    if (n < 6 || col[0].empty()) continue;  // need at least name..widget
    SchemaEntry e;
    e.name = col[0];
    // col[1] = panel, col[2] = section
    e.section = col[2];
    e.label = col[3].empty() ? col[0] : col[3];
    e.type = col[4].empty() ? 'f' : col[4][0];
    e.widget = col[5].empty() ? 't' : col[5][0];
    e.vmin = to_f(col[6], e.has_min);
    e.vmax = to_f(col[7], e.has_max);
    e.vstep = to_f(col[8], e.has_step);
    e.unit = col[9];
    e.help = col[10];
    e.store_idx = FindTunable(e.name.c_str());

    const int sidx = static_cast<int>(schema_.size());
    schema_.push_back(std::move(e));
    // Group into panels (first-seen order).
    const std::string& panel = col[1].empty() ? std::string("Misc") : col[1];
    SchemaPanel* p = nullptr;
    for (SchemaPanel& cand : panels_)
      if (cand.name == panel) { p = &cand; break; }
    if (!p) {
      panels_.push_back(SchemaPanel{panel, {}});
      p = &panels_.back();
    }
    p->entries.push_back(sidx);
  }
  // Sort panels alphabetically, "Misc" last; entries within a panel by section.
  std::sort(panels_.begin(), panels_.end(),
            [](const SchemaPanel& a, const SchemaPanel& b) {
              if ((a.name == "Misc") != (b.name == "Misc"))
                return b.name == "Misc";
              return a.name < b.name;
            });
  for (SchemaPanel& p : panels_)
    std::sort(p.entries.begin(), p.entries.end(), [this](int a, int b) {
      if (schema_[a].section != schema_[b].section)
        return schema_[a].section < schema_[b].section;
      return schema_[a].label < schema_[b].label;
    });
  schema_state_ = 1;
}

void NhlEnhancementsDialog::DrawSchemaRow(const SchemaEntry& e) {
  if (e.store_idx < 0) {
    ImGui::TextDisabled("%s \xE2\x80\x94 (n/a)", e.label.c_str());
    return;
  }
  const size_t idx = static_cast<size_t>(e.store_idx);
  const uint32_t bits = tunables_->Get(idx);
  const bool over = tunables_->IsOverridden(idx);

  ImGui::PushID(e.name.c_str());
  ImGui::SetNextItemWidth(U(180.0));
  bool changed = false;
  uint32_t new_bits = bits;
  if (e.widget == 'c' || e.type == 'b') {
    bool b = bits != 0;
    if (ImGui::Checkbox("##v", &b)) { new_bits = b ? 1u : 0u; changed = true; }
  } else if (e.type == 'i') {
    int v = static_cast<int>(bits);
    const bool sl = e.widget == 's' && e.has_min && e.has_max;
    if (sl ? ImGui::SliderInt("##v", &v, static_cast<int>(e.vmin),
                              static_cast<int>(e.vmax))
           : ImGui::InputInt("##v", &v, 1, 10)) {
      if (sl) v = v < e.vmin ? static_cast<int>(e.vmin)
                             : (v > e.vmax ? static_cast<int>(e.vmax) : v);
      new_bits = static_cast<uint32_t>(v);
      changed = true;
    }
  } else {  // float
    float v;
    std::memcpy(&v, &bits, 4);
    const bool sl = e.widget == 's' && e.has_min && e.has_max;
    if (sl ? ImGui::SliderFloat("##v", &v, e.vmin, e.vmax, "%.3f")
           : ImGui::InputFloat("##v", &v, 0.0f, 0.0f, "%.4f",
                               ImGuiInputTextFlags_EnterReturnsTrue)) {
      std::memcpy(&new_bits, &v, 4);
      changed = true;
    }
  }
  if (changed) tunables_->Set(idx, new_bits);

  ImGui::SameLine();
  if (over) {
    if (ImGui::SmallButton("\xE2\x86\xBA")) tunables_->Reset(idx);
    ImGui::SameLine();
  }
  // Label (+ unit), orange when overridden.
  const char* lbl = e.label.c_str();
  if (over)
    ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.25f, 1.0f), "%s", lbl);
  else
    ImGui::TextUnformatted(lbl);
  if (!e.unit.empty()) {
    ImGui::SameLine();
    ImGui::TextDisabled("(%s)", e.unit.c_str());
  }
  if (!e.help.empty()) HelpMarker(e.help.c_str());
  ImGui::PopID();
}

void NhlEnhancementsDialog::DrawSchemaPanels() {
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::InputTextWithHint("##schema_filter", "search all settings (name or label)",
                           schema_filter_, sizeof(schema_filter_));
  char needle[sizeof(schema_filter_)];
  for (size_t i = 0; i < sizeof(needle); ++i)
    needle[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(schema_filter_[i])));
  const bool filtering = needle[0] != '\0';

  for (const SchemaPanel& p : panels_) {
    // Gather entries that pass the filter.
    int matches = 0;
    for (int si : p.entries) {
      const SchemaEntry& e = schema_[si];
      if (!filtering || ContainsCi(e.label.c_str(), needle) ||
          ContainsCi(e.name.c_str(), needle))
        ++matches;
    }
    if (matches == 0) continue;

    if (filtering) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
    char header[128];
    std::snprintf(header, sizeof(header), "%s (%d)##panel_%s", p.name.c_str(),
                  matches, p.name.c_str());
    if (!ImGui::CollapsingHeader(header)) continue;

    ImGui::Indent();
    std::string cur_section = "\x01";  // sentinel so the first section emits
    for (int si : p.entries) {
      const SchemaEntry& e = schema_[si];
      if (filtering && !ContainsCi(e.label.c_str(), needle) &&
          !ContainsCi(e.name.c_str(), needle))
        continue;
      if (e.section != cur_section) {
        cur_section = e.section;
        if (!cur_section.empty()) ImGui::SeparatorText(cur_section.c_str());
      }
      DrawSchemaRow(e);
    }
    ImGui::Unindent();
  }
}

// --- Advanced raw browser (nested category tree) --------------------------

void NhlEnhancementsDialog::RebuildTunableTree() {
  tun_tree_root_ = TunTreeNode{};
  if (!tunables_) return;
  for (int idx : tun_filtered_) {
    const TunableEntry e = tunables_->Info(static_cast<size_t>(idx));
    TunTreeNode* node = &tun_tree_root_;
    const char* s = e.group;
    while (*s) {
      const char* slash = std::strchr(s, '/');
      const std::string seg = slash ? std::string(s, slash - s) : std::string(s);
      TunTreeNode* child = nullptr;
      for (TunTreeNode& c : node->children)
        if (c.seg == seg) { child = &c; break; }
      if (!child) {
        node->children.push_back(TunTreeNode{seg, {}, {}});
        child = &node->children.back();
      }
      node = child;
      if (!slash) break;
      s = slash + 1;
    }
    node->leaves.push_back(idx);
  }
  SortTunNode(tun_tree_root_);
}

void NhlEnhancementsDialog::RenderTunableTreeNode(const TunTreeNode& node) {
  for (const TunTreeNode& c : node.children) {
    if (ImGui::TreeNode(c.seg.c_str())) {
      RenderTunableTreeNode(c);
      ImGui::TreePop();
    }
  }
  for (int idx : node.leaves) RenderTunableRow(idx);
}

void NhlEnhancementsDialog::RenderTunableRow(int idx) {
  const TunableEntry e = tunables_->Info(static_cast<size_t>(idx));
  const uint32_t bits = tunables_->Get(static_cast<size_t>(idx));
  const bool over = tunables_->IsOverridden(static_cast<size_t>(idx));

  ImGui::PushID(idx);
  ImGui::SetNextItemWidth(U(150.0));
  bool changed = false;
  uint32_t new_bits = bits;
  if (tun_hex_) {
    int hv = static_cast<int>(bits);
    if (ImGui::InputInt("##v", &hv, 0, 0,
                        ImGuiInputTextFlags_CharsHexadecimal |
                            ImGuiInputTextFlags_EnterReturnsTrue)) {
      new_bits = static_cast<uint32_t>(hv);
      changed = true;
    }
  } else if (e.type == TunableType::kBool) {
    bool b = bits != 0;
    if (ImGui::Checkbox("##v", &b)) {
      new_bits = b ? 1u : 0u;
      changed = true;
    }
  } else if (e.type == TunableType::kInt) {
    int iv = static_cast<int>(bits);
    if (ImGui::InputInt("##v", &iv, 1, 10,
                        ImGuiInputTextFlags_EnterReturnsTrue)) {
      new_bits = static_cast<uint32_t>(iv);
      changed = true;
    }
  } else {  // float (and unknown — edited as float)
    float fv;
    std::memcpy(&fv, &bits, 4);
    if (ImGui::InputFloat("##v", &fv, 0.0f, 0.0f, "%.4f",
                          ImGuiInputTextFlags_EnterReturnsTrue)) {
      std::memcpy(&new_bits, &fv, 4);
      changed = true;
    }
  }
  if (changed) tunables_->Set(static_cast<size_t>(idx), new_bits);

  ImGui::SameLine();
  if (over) {
    if (ImGui::SmallButton("\xE2\x86\xBA")) tunables_->Reset(static_cast<size_t>(idx));
    ImGui::SameLine();
  }
  // Prefer the human label as the row text; fall back to the gXxx name.
  const char* shown = e.label[0] ? e.label : e.name;
  if (over)
    ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.25f, 1.0f), "%s", shown);
  else
    ImGui::TextUnformatted(shown);
  if (ImGui::IsItemHovered()) {
    const char* tn = e.type == TunableType::kBool   ? "bool"
                     : e.type == TunableType::kInt   ? "int"
                     : e.type == TunableType::kFloat ? "float"
                                                     : "unknown";
    float cf;
    std::memcpy(&cf, &e.captured_bits, 4);
    ImGui::SetTooltip("%s\ngroup: %s\ntype: %s%s\nstock: %.4f (0x%08X)", e.name,
                      e.group, tn, e.scalar ? "" : " (non-scalar)", cf,
                      e.captured_bits);
  }
  ImGui::PopID();
}

void NhlEnhancementsDialog::DrawTunableAdvanced() {
  // Filters. Any change marks the filtered list + tree dirty.
  if (ImGui::InputTextWithHint("##tun_filter", "filter by name or label",
                               tun_filter_, sizeof(tun_filter_)))
    tun_dirty_filter_ = true;
  ImGui::Checkbox("Raw hex", &tun_hex_);
  ImGui::SameLine();
  if (ImGui::Checkbox("Only overridden", &tun_only_overridden_))
    tun_dirty_filter_ = true;

  // Rebuild the filtered index + tree when text/flags change.
  if (tun_dirty_filter_ || tun_last_filter_ != tun_filter_) {
    RefreshTunableFilter();  // also rebuilds the tree
    tun_last_filter_ = tun_filter_;
    tun_dirty_filter_ = false;
  }

  ImGui::TextDisabled("%zu shown", tun_filtered_.size());
  if (ImGui::BeginChild("##tun_tree", ImVec2(0, U(360)), true)) {
    RenderTunableTreeNode(tun_tree_root_);
  }
  ImGui::EndChild();
}

void NhlEnhancementsDialog::DrawDevTools() {
  if (!ImGui::CollapsingHeader("Developer Tools")) return;

  ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.2f, 1.0f),
                     "\xE2\x9A\xA0 RE diagnostics \xE2\x80\x94 for development.");

  // Stick-picker list scan. The create-player stick picker shows a fixed subset
  // of the on-disk sticks; the list isn't a static data array, so we scan live
  // guest memory for it. Must be run WHILE the stick picker is on-screen.
  ImGui::TextWrapped(
      "Scan stick list: open Create/Edit Player \xE2\x86\x92 the stick picker "
      "FIRST, then click. Walks guest memory for the picker's item list and "
      "writes stick_list_scan.txt next to the exe.");
  if (!dev_scan_stick_list_) {
    ImGui::TextDisabled("(unavailable on this path)");
    return;
  }
  if (ImGui::Button("Scan stick list")) {
    dev_scan_stick_list_();
    dev_stick_scan_fired_ = true;
  }
  if (dev_stick_scan_fired_) {
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.5f, 0.85f, 1.0f, 1.0f),
                       "scan dispatched \xE2\x86\x92 stick_list_scan.txt");
  }
}

}  // namespace nhl::ui
