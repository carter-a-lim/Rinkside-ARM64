// nhllegacy — in-game enhancements / settings overlay (Vulkan-fsi path).
//
// An ImGui dialog that surfaces the "cheap win" enhancement knobs (internal-res
// supersampling, perf HUD) over the live game. It is ALWAYS registered with the
// SDK ImGui drawer so its per-frame OnDraw can poll the controller Guide/PS
// button and toggle visibility even while the window itself is hidden — that
// per-present tick is the only reliable host-side hook for the pad button.
//
// Backend-agnostic by design: it takes the controller poll and the perf source
// as std::function hooks (the app wires them to the Vulkan fps tap +
// rex::input::InputSystem), so this TU pulls in no backend headers. Toggled by
// the Guide/PS button or the F1 keybind (rebindable, shows in the SDK settings
// overlay); adjusted with the mouse.

#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <rex/ui/imgui_dialog.h>

#include "shared/renderer/core/nhl_tunable_store.h"
#include "online/client/network/online.h"

namespace nhl::ui {

// Plain snapshot the overlay displays; the app fills it from the Vulkan
// IssueSwap fps/draws tap (nhl::graphics::ReadVkPerf).
struct PerfSnapshot {
  double fps = 0.0;
  double frame_ms = 0.0;
  double draws_per_frame = 0.0;
  uint64_t frames_total = 0;
  bool valid = false;
  uint64_t swaps_live = 0;  // guest swaps so far, current (not the 1 Hz window)
};

// Aggregated controller state the overlay needs for the Guide-button toggle and
// ImGui gamepad navigation. The app fills it from rex::input::InputSystem
// (OR-ing buttons across all pads; left stick from the most-deflected pad), so
// this TU stays free of any backend/input header. `buttons` uses the standard
// XInput bit layout (== rex::input::X_INPUT_GAMEPAD_* values).
struct PadState {
  bool connected = false;
  uint16_t buttons = 0;
  float lx = 0.0f;  // left stick X, normalized -1..1 (+ = right)
  float ly = 0.0f;  // left stick Y, normalized -1..1 (+ = up)
};

// One node of the Advanced tunable browser's category tree. Built from each
// entry's '/'-separated group path (e.g. "AI/Injuries/Fighting"); `leaves` holds
// the entry indices whose category terminates exactly at this node.
struct TunTreeNode {
  std::string seg;                    // this segment's display label
  std::vector<int> leaves;            // entry indices at this exact path
  std::vector<TunTreeNode> children;  // sub-categories (sorted by seg)
};

// Display metadata for one tunable, loaded from tunables_schema.tsv (the refined
// schema). Drives the friendly schema panels; bound to the live store by name.
struct SchemaEntry {
  std::string name, label, section, unit, help;
  char type = 'f';     // 'f' float | 'i' int | 'b' bool
  char widget = 't';   // 'c' checkbox | 's' slider | 't' stepper
  float vmin = 0.0f, vmax = 0.0f, vstep = 0.0f;
  bool has_min = false, has_max = false, has_step = false;
  int store_idx = -1;  // resolved live-store index (or -1 if not present)
};

// A friendly panel (e.g. "Goalie", "Injuries") = the schema entries grouped by
// their top-level panel name.
struct SchemaPanel {
  std::string name;
  std::vector<int> entries;  // indices into schema_
};

class NhlEnhancementsDialog : public rex::ui::ImGuiDialog {
 public:
  // poll_pad:       returns the aggregated controller state (Guide button rising
  //                 edge toggles the overlay; buttons + stick drive ImGui nav).
  // perf:           returns the latest perf snapshot for the HUD section.
  // on_exit:        invoked when the user confirms "Exit Game" (clean quit).
  // set_fullscreen: requests borderless-fullscreen vs windowed (must marshal to
  //                 the UI thread — the app wires that). Null on non-VK paths.
  // is_fullscreen:  returns the live fullscreen state for the toggle's display.
  // set_window_size: applies the selected windowed output resolution live and
  //                  persists it for the next launch.
  // tunables:       live engine-tunable store for the "Engine Tunables" section
  //                 (null disables the section). Owned by the app.
  // dev_scan_stick_list: fire-and-forget dev hook — scans live guest memory for
  //                 the create-player stick picker's item list, writing a report
  //                 next to the exe. Surfaced under "Developer Tools"; null hides
  //                 the button. Invoke it WHILE the stick picker is on-screen.
  NhlEnhancementsDialog(rex::ui::ImGuiDrawer* drawer,
                        std::function<PadState()> poll_pad,
                        std::function<PerfSnapshot()> perf,
                        std::function<void()> on_exit,
                        std::function<void(int)> set_display_mode = {},
                        std::function<int()> display_mode = {},
                        std::function<void(int, int)> set_window_size = {},
                        ITunableStore* tunables = nullptr,
                        std::function<void()> dev_scan_stick_list = {});
  ~NhlEnhancementsDialog();

 protected:
  void OnDraw(ImGuiIO& io) override;

 public:
  static void AddFonts(ImFontAtlas* atlas);

 private:
  // Feed the current pad state into ImGui's gamepad-nav input queue.
  void FeedGamepadNav(ImGuiIO& io, const PadState& pad);
  // F1 menu pages (the launcher's and the website's look, rinkside_style.h).
  void ApplyTheme();                          // light or dark, from theme_
  // The F1 menu's pages (tab_ holds one).
  enum Page { kPageGraphics = 0, kPageFriends = 1, kPageProfile = 2, kPageVoice = 3, kPageDeveloper = 4, kPageMatch = 5, kPageGeneral = 6, kPageLobbies = 7, kPageHut = 8 };
  void DrawHeader(const std::vector<int>& pages, bool invite);  // logo, page tabs, theme picker
  void TrackMenuPlace(const ImGuiIO& io, float bar_bottom);  // top-bar drag, keep on screen, save
  int chat_theme_ = 0;    // nhl::ChatTheme, the Chat section's choice
  int chat_scale_ = 100;  // the chat box's size, percent
  int chat_opacity_ = 30;  // its glass, percent
  void DrawThemePicker();                     // Light / Dark / System
  // Your picture or initial (Discord picture address; header and Profile).
  void DrawFace(const std::string& name, const std::string& picture, float size);
  void DrawGeneralTab();
  void DrawGraphicsTab();
  void DrawFriendsTab();
  void DrawLobbiesTab();  // the games going on, to join (nhl_overlay_lobbies.cpp)
  void DrawHutTab();  // Hockey Ultimate Team, as on the website (nhl_overlay_hut.cpp)
  void DrawVoiceTab();
  void DrawMatchTab();  // in a match: its players, to mute (voice and chat)
  // Prompts shown while the menu is closed; true while they hold the controller.
  bool DrawInvitePrompt(ImGuiIO& io, const PadState& pad);
  static bool InMatch();
  void FeedKeys(ImGuiIO& io, bool ours);
  void DrawInviteCard(ImGuiIO& io, const std::string& from, const std::string& what, bool league);
  bool DrawInvitePicker(ImGuiIO& io, const PadState& pad);
  void DrawGamePopupList(ImGuiIO& io, const std::vector<nhl::online::InviteFriend>& friends,
                         bool loaded, int selected, int first);
  void DrawProfileTab();
  void DrawDeveloperTab(bool friend_game);  // NHL_DEV_OVERLAYS only
  void DrawFooter();

  // On-screen FPS counter. OnDraw runs once per frame actually presented to the
  // window, so counting its calls measures what reaches the screen - unlike the
  // [nhl-vk-fps] tap, which counts guest swaps before presentation.
  void UpdatePresentStats();
  void DrawFpsCounter(ImGuiIO& io);
  void DrawCounterSettings();  // the Graphics tab's ON-SCREEN COUNTER section

  // "Engine Tunables" section (live World-B constant editor).
  void DrawTunables();
  // Recompute filtered_ from the current search text + group selection.
  void RefreshTunableFilter();

  // Schema-driven friendly panels: load tunables_schema.tsv (refined label / type
  // / widget / range / unit / help per gXxx) and auto-render every panel, each
  // control bound to the live store by name.
  void EnsureSchemaLoaded();
  void DrawSchemaPanels();
  void DrawSchemaRow(const SchemaEntry& e);

  // Advanced raw browser: name filter + nested category tree over all tunables.
  void DrawTunableAdvanced();
  void RebuildTunableTree();          // rebuild tun_tree_root_ from tun_filtered_
  void RenderTunableTreeNode(const TunTreeNode& node);
  void RenderTunableRow(int idx);     // one value-editor row for entry `idx`

  // Lazily build the name -> entry-index map once the store is kReady.
  void EnsureTunableIndex();
  int FindTunable(const char* name) const;  // -1 if absent

  std::function<PadState()> poll_pad_;
  std::function<PerfSnapshot()> perf_;
  std::function<void()> on_exit_;
  // nhl::DisplayMode (shared/renderer/core/nhl_settings.h): live, and remembered.
  std::function<void(int)> set_display_mode_;
  std::function<int()> display_mode_;
  std::function<void(int, int)> set_window_size_;
  ITunableStore* tunables_ = nullptr;
  std::function<void()> dev_scan_stick_list_;

  // "Developer Tools" section (RE diagnostics over the live guest).
  void DrawDevTools();

  bool visible_ = false;
  bool show_fps_ = true;
  bool show_ping_ = true;    // the counter's options (nhl_settings.h)
  int hud_corner_ = 1;       // nhl::HudCorner
  bool hud_box_ = false;
  bool hud_details_ = false;
  // Presented-frame stats for the FPS counter (1 s windows).
  std::chrono::steady_clock::time_point present_window_start_{};
  std::chrono::steady_clock::time_point last_present_{};
  uint32_t present_window_frames_ = 0;
  double present_window_max_ms_ = 0.0;
  double presented_fps_ = 0.0;     // last completed window
  double presented_max_ms_ = 0.0;  // slowest frame of the last completed window
  uint64_t last_present_swaps_ = 0; // swap count at the previous counted frame
  double repaint_fps_ = 0.0;        // all presents incl. repaints, last window
  uint32_t present_window_paints_ = 0;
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
  bool DrawFrontEnd(ImGuiIO& io, bool paint);
  bool tile_navigation_ = false;
  bool full_menu_ = false;
  bool full_settings_ = false;
  bool wait_for_release_ = false;
  bool setup_open_ = false;
  int setup_choice_ = 5;
  int setup_axis_ = 0, slide_dir_ = 0;
  double slide_at_ = 0;
  uint16_t previous_buttons_ = 0;
  bool prev_guide_ = false;
  bool confirm_exit_ = false;
  int tab_ = 0;                  // page: Graphics, Friends, Profile, Voice, Developer
  int shown_tab_ = -1;           // the page last drawn (a new one fades in)
  float tab_anim_ = 1.0f;        // 0..1 since the page changed
  float open_anim_ = 1.0f;       // 0..1 since the menu opened
  int theme_ = 0;                // nhl::MenuTheme
  int menu_scale_ = 100;         // percent of the menu's normal size (nhl::LoadMenuScale)
  float menu_place_[4] = {-1, -1, -1, -1};  // centre x/y, width/height as screen fractions (nhl::LoadMenuPlace)
  float menu_rect_[4] = {0, 0, 0, 0};       // the panel now, in pixels: x, y, width, height
  float menu_display_[2] = {0, 0};          // the screen size menu_rect_ was worked out for
  bool menu_dragging_ = false;              // the top bar is being dragged
  bool menu_place_dirty_ = false;           // moved or resized: save once the mouse is let go
  bool theme_in_header_ = true;  // else the picker is on the Graphics page (four tabs)
  bool system_dark_ = false;     // Windows' app theme, for kMenuSystem
  double system_checked_ = -1e9;
  bool was_spectating_ = false;    // the last frame's: the menu closes when it starts
  bool was_visible_ = false;       // opened this frame: refresh the account tabs
  double friends_polled_at_ = -1e9;  // ImGui time of the last friends refresh
  double lobbies_polled_at_ = -1e9;  // and of the Lobbies page's list
  char add_friend_[32] = {};
  bool dev_stick_scan_fired_ = false;  // latches the one-shot scan trigger
  bool tunables_live_ = false;         // overrides written live (friend games only)

  // Tunable browser state.
  char tun_filter_[96] = {0};   // case-insensitive name/label substring
  bool tun_hex_ = false;        // edit every row as raw hex
  bool tun_only_overridden_ = false;
  bool tun_dirty_filter_ = true;        // filtered_ + tree need a rebuild
  std::string tun_last_filter_;         // detects filter-text changes
  std::vector<int> tun_filtered_;       // entry indices passing the filter
  TunTreeNode tun_tree_root_;           // nested category tree over tun_filtered_

  // Curated-panel support: name -> entry index, built once at kReady.
  std::unordered_map<std::string, int> tun_by_name_;
  bool tun_index_built_ = false;

  // Schema-driven view (loaded from tunables_schema.tsv next to the exe).
  std::vector<SchemaEntry> schema_;
  std::vector<SchemaPanel> panels_;
  int schema_state_ = 0;        // 0 = unloaded, 1 = loaded, 2 = file missing
  char schema_filter_[96] = {0};
};

}  // namespace nhl::ui
