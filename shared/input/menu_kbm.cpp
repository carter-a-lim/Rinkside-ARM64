// The overlay publishes one keyboard sample per frame. The guest and lockstep's local
// input sampler merge it into controller 1. Menu and match samples are kept distinct.
//
// Mouse wheel notches become d-pad up/down presses, one press (kPressMs down, kGapMs up) a notch,
// queued so a fast spin isn't lost.

#include "shared/input/menu_kbm.h"
#include "shared/frontend/branding.h"
#include "shared/app/fast_boot.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <mutex>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include <rex/logging.h>

#include "shared/renderer/core/nhl_settings.h"
#include "shared/performance/frame_pacing.h"

namespace nhl::menu_kbm {
namespace {
constexpr uint32_t kErrorSuccess = 0;
constexpr int kPressMs = 70, kGapMs = 50, kMaxQueued = 8;

std::atomic<uint16_t> g_reserved{0};
std::atomic<bool> g_tiles{false};
// The LOBBY tile the overlay draws beside a mode strip (shared/renderer/core/nhl_frontend.inc): the
// game's own list does not contain it (Y opens the lobby), so its focus lives here.
std::atomic<int> g_lobby_picked{-1};
std::atomic<bool> g_lobby_focus{false};
// A wheel or hover step is being held: its direction never moves onto the LOBBY tile.
std::atomic<bool> g_pulsing{false};
// Steps the input thread asks the next Feed to queue (+ up / previous), the item they lead to (the
// strip draws it as selected until the game gets there; -1 none), the number of items on the strip,
// and whether a real controller was used since the overlay last asked.
std::atomic<int> g_step_request{0}, g_nav_target{-1}, g_lobby_count{0}, g_select_request{-1};
std::atomic<bool> g_pad_activity{false};
std::atomic<long long> g_nav_since{0};   // when g_nav_target was set (steady ms)
long long NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}
std::atomic<int> g_menu_direction{0}, g_menu_steps{0};
std::atomic<int> g_enabled{-1};         // -1: not read from the settings yet
// A single load keeps both sticks, actions and the menu/match flag on the same frame.
static_assert(std::atomic<Keys>::is_always_lock_free);
std::atomic<Keys> g_keys{};
std::atomic<uint32_t> g_changes{0};  // advance the packet on presses, movement and release

// Wheel pulses, UI thread only.
int g_queued = 0;      // notches waiting: + up, - down
int g_pulse_dir = 0;   // the notch being pressed or released now
bool g_pulse_down = false;
std::chrono::steady_clock::time_point g_pulse_at{};
float g_wheel_rest = 0.0f;  // fractional notches (touchpads)
}  // namespace

#ifndef __APPLE__
bool MatchKeysActive() { return nhl::frame_pacing::InGameplay() && !ControllerSettings(); }
#endif

bool Enabled() {
  int v = g_enabled.load(std::memory_order_relaxed);
  if (v < 0) {
    v = nhl::LoadBool("menu_kbm", true) ? 1 : 0;
    g_enabled.store(v, std::memory_order_relaxed);
  }
  return v == 1;
}

void SetEnabled(bool on) {
  g_enabled.store(on ? 1 : 0, std::memory_order_relaxed);
  nhl::SaveSetting("menu_kbm", on ? "1" : "0");
}

static uint16_t WheelButtons(float wheel) {
  using clock = std::chrono::steady_clock;
  const auto now = clock::now();
  g_wheel_rest += wheel;
  if (const int steps = g_step_request.exchange(0))
    g_queued = std::clamp(g_queued + steps, -kMaxQueued, kMaxQueued);
  while (g_wheel_rest >= 1.0f) { g_wheel_rest -= 1.0f; g_queued = std::min(g_queued + 1, kMaxQueued); }
  while (g_wheel_rest <= -1.0f) { g_wheel_rest += 1.0f; g_queued = std::max(g_queued - 1, -kMaxQueued); }
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_pulse_at).count();
  if (g_pulse_dir == 0 && g_queued != 0) {
    g_pulse_dir = g_queued > 0 ? 1 : -1;
    g_queued -= g_pulse_dir;
    g_pulse_down = true;
    g_pulse_at = now;
  } else if (g_pulse_dir != 0 && g_pulse_down && ms >= kPressMs) {
    g_pulse_down = false;
    g_pulse_at = now;
  } else if (g_pulse_dir != 0 && !g_pulse_down && ms >= kGapMs) {
    g_pulse_dir = 0;
  }
  g_pulsing.store(g_pulse_dir != 0, std::memory_order_relaxed);
  if (!g_pulse_down) return 0;
  return g_pulse_dir > 0 ? rex::input::X_INPUT_GAMEPAD_DPAD_UP : rex::input::X_INPUT_GAMEPAD_DPAD_DOWN;
}

void Feed(Keys keys, float wheel, bool blocked) {
  blocked = blocked || !Enabled();
  if (blocked) keys = Keys{.gameplay = keys.gameplay};
  if (keys.gameplay || blocked) {
    // Nothing queued by a menu should fire on the ice or when the menu returns.
    g_queued = g_pulse_dir = 0;
    g_pulse_down = false;
    g_wheel_rest = 0;
    g_pulsing.store(false, std::memory_order_relaxed);
    g_step_request.store(0, std::memory_order_relaxed);
  } else {
    keys.buttons |= WheelButtons(wheel);
  }
  if (g_keys.load(std::memory_order_relaxed) == keys) return;
  g_keys.store(keys, std::memory_order_relaxed);
  g_changes.fetch_add(1, std::memory_order_release);
  static const bool log = [] { const char* v = std::getenv("NHL_MENU_KBM_LOG"); return v && *v == '1'; }();
  if (log) REXLOG_INFO("[menu-kbm] keys/mouse now {:04X} (wheel {:.2f})", keys.buttons, wheel);
}

int TakeMenuSteps() { return g_menu_steps.exchange(0); }

bool PulseIdle() { return g_pulse_dir == 0 && g_queued == 0; }

std::atomic<long long> g_choice_seen{0};
std::atomic<int> g_choice_focus{0};
static bool ChoicePairActive() { return NowMs() - g_choice_seen.load(std::memory_order_relaxed) < 250; }
void MarkChoicePair() {
  if (!ChoicePairActive()) g_choice_focus.store(0, std::memory_order_relaxed);   // new visit: first card
  g_choice_seen.store(NowMs(), std::memory_order_relaxed);
}
int ChoicePairFocus() { return g_choice_focus.load(std::memory_order_relaxed); }
void SetChoicePairFocus(int card) { g_choice_focus.store(card ? 1 : 0, std::memory_order_relaxed); }

void SetLobbyTile(int picked, int count) {
  g_lobby_picked.store(picked, std::memory_order_relaxed);
  g_lobby_count.store(count, std::memory_order_relaxed);
  if (picked < 0) g_lobby_focus.store(false, std::memory_order_relaxed);
  // The target is drawn until the game's selection gets there (or it never does: 900 ms).
  if (picked < 0 || picked == g_nav_target.load(std::memory_order_relaxed) ||
      NowMs() - g_nav_since.load(std::memory_order_relaxed) > 900)
    g_nav_target.store(-1, std::memory_order_relaxed);
}
int NavTarget() { return g_nav_target.load(std::memory_order_relaxed); }
int TakeSelectRequest() { return g_select_request.exchange(-1, std::memory_order_relaxed); }
bool TakePadActivity() { return g_pad_activity.exchange(false, std::memory_order_relaxed); }
bool LobbyFocus() { return g_lobby_focus.load(std::memory_order_relaxed); }
void SetLobbyFocus(bool on) {
  if (g_lobby_picked.load(std::memory_order_relaxed) >= 0) g_lobby_focus.store(on, std::memory_order_relaxed);
}

void ReserveButtons(uint16_t mask) { g_reserved.store(mask, std::memory_order_relaxed); }
void FilterButtons(rex::input::X_INPUT_STATE* state) {
  // Called on the real controller's read, before the keyboard and mouse are added (Apply).
  const auto& pad = state->gamepad;
  if ((uint16_t(pad.buttons) & ~rex::input::X_INPUT_GAMEPAD_GUIDE) || std::abs(int(int16_t(pad.thumb_lx))) > 12000 ||
      std::abs(int(int16_t(pad.thumb_ly))) > 12000)
    g_pad_activity.store(true, std::memory_order_relaxed);
  state->gamepad.buttons = uint16_t(state->gamepad.buttons) & ~g_reserved.load(std::memory_order_relaxed);
}

void SetTileNavigation(bool active) {
  if (g_tiles.exchange(active, std::memory_order_relaxed) != active)
    g_changes.fetch_add(1, std::memory_order_relaxed);
}

void Apply(uint32_t user, uint32_t* result, rex::input::X_INPUT_STATE* state) {
  if (user != 0 || !state || !result) return;
  // No controller: the keyboard is controller 1, connected from the start (the game only listens
  // to pads it was told are there; see StandsIn and the capabilities hook in online/client/netplay/netplay_hooks.cpp).
  if (*result != kErrorSuccess) {
    if (!Enabled()) return;
    std::memset(state, 0, sizeof(*state));
    *result = kErrorSuccess;
  }
  state->packet_number = uint32_t(state->packet_number) + g_changes.load(std::memory_order_acquire);
  const Keys keys = g_keys.load(std::memory_order_relaxed);
  // The guest can switch presentation interval before the overlay's next frame.
  if (keys.gameplay != MatchKeysActive()) return;
  auto& pad = state->gamepad;
  if (keys.triggers & 1) pad.left_trigger = 255;
  if (keys.triggers & 2) pad.right_trigger = 255;
  if (keys.buttons) pad.buttons = uint16_t(uint16_t(pad.buttons) | keys.buttons);
  auto stick = [](int x, int y, auto& axis_x, auto& axis_y) {
    if (!x && !y) return;
    const int magnitude = x && y ? 23170 : 32767;  // same radius on diagonals
    axis_x = int16_t(x * magnitude);
    axis_y = int16_t(y * magnitude);
  };
  stick(keys.lx, keys.ly, pad.thumb_lx, pad.thumb_ly);
  stick(keys.rx, keys.ry, pad.thumb_rx, pad.thumb_ry);

  // NHL_MENU_KBM_LOG=1 (tools/e2e/menu_kbm_test.ps1).
  static const bool log = [] { const char* v = std::getenv("NHL_MENU_KBM_LOG"); return v && *v == '1'; }();
  static std::atomic<Keys> logged{};
  if (log && logged.exchange(keys, std::memory_order_relaxed) != keys) {
    if (keys.gameplay) {
      REXLOG_INFO("[menu-kbm] player 1 in play buttons={:04X} lt={} rt={} ls=({},{}) rs=({},{})",
                  uint16_t(pad.buttons), uint8_t(pad.left_trigger), uint8_t(pad.right_trigger),
                  int16_t(pad.thumb_lx), int16_t(pad.thumb_ly), int16_t(pad.thumb_rx), int16_t(pad.thumb_ry));
    } else if (keys.buttons) {
      REXLOG_INFO("[menu-kbm] controller 1 gets buttons={:04X} from the keyboard/mouse", keys.buttons);
    }
  }
}

// --- PRESS START takes any button ---
namespace {
std::mutex g_jersey_mutex;
std::array<std::string, 32> g_jerseys;
std::atomic<BootScreen> g_boot{BootScreen::Loading};
std::atomic<MatchPhase> g_match_phase{MatchPhase::None};
std::atomic<bool> g_request_arena{false}, g_present_arena{false};
std::atomic<bool> g_title_overlay{false};
std::atomic<int> g_start_user{-1};
// Separate from the overlay, whose queue is cleared every native frame.
std::atomic<int> g_native_start_user{-1};
std::atomic<uint16_t> g_hidden[4];  // held when the title left: hidden until released
std::atomic<uint16_t> g_on_title_held[4];
}  // namespace

MatchPhase MatchLoading() { return g_match_phase.load(); }
void RequestArena(bool enable) { g_request_arena.store(enable, std::memory_order_relaxed); }
namespace { std::atomic<int> g_menu_repeat{1}; }
void SetMenuRepeat(int n) { g_menu_repeat.store(n < 1 ? 1 : n, std::memory_order_relaxed); }
int MenuRepeat() { return g_menu_repeat.load(std::memory_order_relaxed); }
bool ArenaRequested() { return g_request_arena.load(std::memory_order_relaxed) && MatchLoading()==MatchPhase::Intro; }
void PresentArena(bool ready) { g_present_arena.store(ready, std::memory_order_relaxed); }
bool ArenaVisible() { return g_present_arena.load(std::memory_order_relaxed) && ArenaRequested(); }
BootScreen Boot() { return g_boot.load(std::memory_order_relaxed); }
bool OnTitle() { return Boot() == BootScreen::Title; }
void SetTitleOverlay(bool show) {
  g_title_overlay.store(show);
  if (!show) g_start_user.store(-1);
}
bool TitleOverlay() { return g_title_overlay.load(); }
bool StartQueued() { return g_start_user.load() >= 0; }
// Preload: the title takes START for controller 1 by itself, so the save, profile and main
// menu load behind the RinkSide title. The menu shows on the player's first press, which
// the game never sees (held hidden until released). NHL_TITLE_PRELOAD=0 turns it off.
namespace {
std::atomic<bool> g_await_press{false};
bool PreloadOn() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_TITLE_PRELOAD");
    return !(v && std::string_view(v) == "0");
  }();
  return on;
}
}  // namespace
bool AwaitingPress() { return g_await_press.load(std::memory_order_relaxed); }

std::string Jersey(int team) {
  std::lock_guard lock(g_jersey_mutex);
  return unsigned(team) < g_jerseys.size() ? g_jerseys[team] : std::string{};
}

namespace {
std::atomic<bool> g_controller_settings{false};
std::atomic<bool> g_hub_ready{false};
std::atomic<int64_t> g_hub_ready_ms{0};
std::atomic<bool> g_hub_left{false};
}
bool LoadingHubReady() { return g_hub_ready.load(std::memory_order_relaxed); }
bool LoadingHubLeft() { return g_hub_left.load(std::memory_order_relaxed); }

bool ControllerSettings() { return g_controller_settings.load(std::memory_order_relaxed); }

void OnMenuTrace(std::string_view text) {
  // Customize uses ControllerSettingsScreen. Pause uses the older ControllerSettings
  // movie, which registers the same list but has no trace in its own exit callback.
  if (text == "ControllerSettingsScreen::_AnimateInComplete" ||
      (text.starts_with("[ScreenTransitionManager] addItem()") &&
       text.find(".mcControllerSettings,") != text.npos)) {
    g_controller_settings = true;
  } else if (text == "ControllerSettingsScreen::_OnExitScreen" ||
             text.starts_with("[ScreenTransitionManager] animateGoBackScreen()") ||
             text.find("changeMainScreen() [sScreenId, objContextData]") != text.npos ||
             text.find("Notification.eSubState.INGAME") != text.npos) {
    g_controller_settings = false;
  }

  if (text.find("loadingScreenHub::showToggles") != text.npos && !g_hub_ready.exchange(true)) {
    g_hub_ready_ms = NowMs();
    REXLOG_INFO("[menu-kbm] loading hub waits for START: pressing it for controller 1");
  }
  if (text.find("Notification.eSubState.INGAME") != text.npos) {
    g_hub_left = true;
    if (g_hub_ready.exchange(false)) REXLOG_INFO("[menu-kbm] loading hub left: in game");
  }
  constexpr std::string_view key = "INIT TRANSITION: artAssets/jerseys/jersey_";
  const auto at = text.find(key);
  if (at == text.npos) return;
  auto part = text.substr(at + key.size());
  if (!part.ends_with(".swf")) return;
  part.remove_suffix(4);
  unsigned team = 0;
  const auto split = part.find('_');
  if (split == part.npos || part.find_first_not_of("0123456789_") != part.npos) return;
  const auto end = part.data() + part.size();
  auto [next, ec] = std::from_chars(part.data() + split + 1, end, team);
  if (ec != std::errc{} || next >= end || *next != '_' || team >= g_jerseys.size()) return;
  std::lock_guard lock(g_jersey_mutex);
  g_jerseys[team] = "artassets/jerseys/jersey_" + std::string(part) + ".big";
}

// Boot, match-loading and jersey state from the title's asset opens: the
// full-screen front end reads it on every platform (macOS/iOS feed it from
// shared/app/macos/main.cpp ResourceOverlay).
void OnAssetOpen(const char* path, size_t size) {
  const std::string_view p(path, size);
  constexpr std::string_view prefix = "fe\\ion\\artassets\\jerseys\\jersey_";
  if (p.starts_with(prefix) && p.ends_with(".big")) {
    const auto part = p.substr(prefix.size());
    const size_t split = part.find('_');
    unsigned team = 0;
    if (split != part.npos && part.find_first_not_of("0123456789_") == part.size() - 4) {
      const auto end = part.data() + part.size();
      auto [next, ec] = std::from_chars(part.data() + split + 1, end, team);
      if (ec == std::errc{} && next < end && *next == '_' && team < g_jerseys.size()) {
        std::lock_guard lock(g_jersey_mutex);
        g_jerseys[team] = "artassets/jerseys/jersey_" + std::string(part);
      }
    }
  }
  auto has = [&](std::string_view s) {
    return std::search(p.begin(), p.end(), s.begin(), s.end(), [](char a, char b) {
             return std::tolower((unsigned char)a) == std::tolower((unsigned char)b);
           }) != p.end();
  };
  // The game changes presentation rate several times during the intro.
  // The first scoreboard is a later and more reliable handoff than vsync.
  if (has("loadingscreenhub.big") || (has("loadingscreen") && has("modeentry.big")))
    g_match_phase = MatchPhase::Loading, g_hub_ready = false, g_hub_left = false;
  else if (MatchLoading() != MatchPhase::None) {
    if (has("matchupintro") && has(".vp6")) g_match_phase = MatchPhase::Intro;
    else if (has("overlay_0.big")) g_match_phase = MatchPhase::Scoreboard;
    else if (has("modeentry.big") || has("nhlmainmenubackground.big") ||
             has("nhlsideselectscreen.big") || has("roomlistscreen.big") || has("onlinepostgame.big"))
      g_match_phase = MatchPhase::None;
  }
  if (Boot() != BootScreen::Finished) {
    if (has("languageselect.big")) g_boot = BootScreen::Language;
    if (has("01_legal.big")) g_boot = BootScreen::Legal;
    if (!OnTitle() && has("nhlmainmenubackground.big")) g_boot = BootScreen::Finished;
  }
  if (has("03_pressstart.big")) {
    if (!OnTitle()) g_native_start_user.store(-1);
    if (g_boot.exchange(BootScreen::Title) != BootScreen::Title) REXLOG_INFO("[menu-kbm] PRESS START: any button starts");
    return;
  }
  // The title's own files, then the first front-end file after it: START was taken.
  if (!OnTitle() || !(has("fe\\") || has("fe/")) || has("pressstart") ||
      has("titlebackground"))
    return;
  if (g_boot.exchange(BootScreen::Finished) == BootScreen::Title) {
    for (int i = 0; i < 4; ++i) g_hidden[i].store(g_on_title_held[i].load(std::memory_order_relaxed));
#ifndef __APPLE__
    nhl::fast_boot::SetTitleLoading(false);
#endif
    REXLOG_INFO("[menu-kbm] PRESS START left");
  }
}

// The replacement front end and its clock overrides are Vulkan only.
#ifndef __APPLE__
// The strip as drawn: item 0 (the featured tile) above the LOBBY tile and item 1 side by side,
// item 2 the full-height panel right of them. The game's list is a line (Down and Right are both
// "next"), so the directions are mapped to the picture here: from item 0 Down is the LOBBY tile,
// Right is item 2 (selected in one move), Up and Left nothing; from item 1 Left is the LOBBY tile. From the
// LOBBY tile Right is item 1 and Up is item 0. While it has focus A is Y, and no direction
// reaches the game.
static void LobbyTile(uint32_t user, rex::input::X_INPUT_STATE* state) {
  using namespace rex::input;
  static std::array<uint16_t, 4> previous{}, eat{};
  const int picked = g_lobby_picked.load(std::memory_order_relaxed);
  auto& pad = state->gamepad;
  const uint16_t buttons = uint16_t(pad.buttons);
  const int x = int16_t(pad.thumb_lx), y = int16_t(pad.thumb_ly);
  enum : uint16_t { kLeft = 1, kRight = 2, kUp = 4, kDown = 8, kAll = 15 };
  const uint16_t held = ((buttons & X_INPUT_GAMEPAD_DPAD_LEFT) || x < -16000 ? kLeft : 0) |
                        ((buttons & X_INPUT_GAMEPAD_DPAD_RIGHT) || x > 16000 ? kRight : 0) |
                        ((buttons & X_INPUT_GAMEPAD_DPAD_UP) || y > 16000 ? kUp : 0) |
                        ((buttons & X_INPUT_GAMEPAD_DPAD_DOWN) || y < -16000 ? kDown : 0);
  const uint16_t pressed = held & ~previous[user];
  previous[user] = held;
  // A press this code answered is kept from the game until it is let go. Only that direction:
  // the steps it asked for (wheel pulses, Down) must still reach the game meanwhile.
  eat[user] &= held;
  const auto go = [](int target, int steps) {
    g_nav_since.store(NowMs(), std::memory_order_relaxed);
    g_nav_target.store(target, std::memory_order_relaxed);
    if (steps) g_step_request.fetch_add(steps, std::memory_order_relaxed);
  };
  if (ChoicePairActive()) {
    // Two cards side by side: the directions only move the focus; A on the second card is Y.
    if (pressed & kLeft) g_choice_focus.store(0, std::memory_order_relaxed);
    if (pressed & kRight) g_choice_focus.store(1, std::memory_order_relaxed);
    eat[user] |= held & (kLeft | kRight);
    if (g_choice_focus.load(std::memory_order_relaxed) == 1 && (buttons & X_INPUT_GAMEPAD_A))
      pad.buttons = uint16_t((uint16_t(pad.buttons) & ~X_INPUT_GAMEPAD_A) | X_INPUT_GAMEPAD_Y);
  } else if (picked == 0 || picked == 1) {
    bool focus = g_lobby_focus.load(std::memory_order_relaxed);
    const bool busy = g_pulsing.load(std::memory_order_relaxed) || g_nav_target.load() >= 0;
    if (!focus && !busy && ((picked == 1 && (pressed & kLeft)) || (picked == 0 && (pressed & kDown)))) {
      focus = true;
      eat[user] |= pressed;
    } else if (!focus && !busy && picked == 0 && (pressed & kRight) && g_lobby_count.load() > 2) {
      eat[user] |= kRight;
      go(2, 0);   // selected in one move by the overlay (TakeSelectRequest), not stepped
      g_select_request.store(2, std::memory_order_relaxed);
    } else if (!focus && picked == 0 && (pressed & (kUp | kLeft))) {
      eat[user] |= pressed & (kUp | kLeft);   // nothing above or left of the featured tile
    } else if (focus && (pressed & (kRight | kUp))) {
      focus = false;
      eat[user] |= pressed;
      // Right is item 1, Up is item 0: drawn there at once, the game stepped there if not already.
      const int target = (pressed & kRight) ? 1 : 0;
      go(target, 0);
      if (target != picked) g_select_request.store(target, std::memory_order_relaxed);
    }
    g_lobby_focus.store(focus, std::memory_order_relaxed);
    if (focus) eat[user] |= held;
    if (focus && (buttons & X_INPUT_GAMEPAD_A))
      pad.buttons = uint16_t((uint16_t(pad.buttons) & ~X_INPUT_GAMEPAD_A) | X_INPUT_GAMEPAD_Y);
  }
  const uint16_t drop = eat[user] & kAll;
  if (drop & kLeft) { pad.buttons = uint16_t(uint16_t(pad.buttons) & ~X_INPUT_GAMEPAD_DPAD_LEFT); if (x < 0) pad.thumb_lx = 0; }
  if (drop & kRight) { pad.buttons = uint16_t(uint16_t(pad.buttons) & ~X_INPUT_GAMEPAD_DPAD_RIGHT); if (x > 0) pad.thumb_lx = 0; }
  if (drop & kUp) { pad.buttons = uint16_t(uint16_t(pad.buttons) & ~X_INPUT_GAMEPAD_DPAD_UP); if (y > 0) pad.thumb_ly = 0; }
  if (drop & kDown) { pad.buttons = uint16_t(uint16_t(pad.buttons) & ~X_INPUT_GAMEPAD_DPAD_DOWN); if (y < 0) pad.thumb_ly = 0; }
}

// Shared by real, keyboard and scripted controller reads after title filtering.
static void TileDirection(rex::input::X_INPUT_STATE* state) {
  auto& pad = state->gamepad;
  uint16_t combined = uint16_t(pad.buttons);
  {
    using namespace rex::input;
    // Keep up/down and the wheel working. Emit only one direction per
    // press so diagonal input cannot skip a tile.
    if (!(combined & (X_INPUT_GAMEPAD_DPAD_UP | X_INPUT_GAMEPAD_DPAD_DOWN))) {
      if (combined & X_INPUT_GAMEPAD_DPAD_LEFT) combined |= X_INPUT_GAMEPAD_DPAD_UP;
      else if (combined & X_INPUT_GAMEPAD_DPAD_RIGHT) combined |= X_INPUT_GAMEPAD_DPAD_DOWN;
    }
    combined &= ~(X_INPUT_GAMEPAD_DPAD_LEFT | X_INPUT_GAMEPAD_DPAD_RIGHT);
    const int x = int16_t(pad.thumb_lx), y = int16_t(pad.thumb_ly);
    if (std::abs(x) > std::abs(y)) pad.thumb_ly = int16_t(std::clamp(-x, -32767, 32767));
    pad.thumb_lx = 0;
  }
  pad.buttons = combined;
}

void TitleAnyButton(uint32_t user, uint32_t result, rex::input::X_INPUT_STATE* state) {
  if (user >= 4 || !state || result != kErrorSuccess) return;
  using namespace rex::input;
  const uint16_t real = uint16_t(state->gamepad.buttons);
  const auto phase = Boot();
  const bool early = TitleOverlay() && (phase == BootScreen::Loading || phase == BootScreen::Legal);
  if (early || phase == BootScreen::Title) {
    const bool any = (real & ~X_INPUT_GAMEPAD_GUIDE) != 0 || uint8_t(state->gamepad.left_trigger) > 128 ||
                     uint8_t(state->gamepad.right_trigger) > 128;
    g_on_title_held[user].store(real, std::memory_order_relaxed);
    // Hold a single early press for the guest's title. Pulse START because
    // the underlying menu ignores edges until its opening animation ends.
    if (any && g_await_press.exchange(false)) {
      // Pressed while the title still pulses the preload's START: that was the first press.
      REXLOG_INFO("[menu-kbm] title preload: first press on the title");
    }
    if (TitleOverlay() && any) {
      int none = -1;
      g_start_user.compare_exchange_strong(none, int(user));
    } else if (TitleOverlay() && phase == BootScreen::Title && user == 0 && PreloadOn()) {
      int none = -1;
      if (g_start_user.compare_exchange_strong(none, 0)) {
        g_await_press.store(true);
        REXLOG_INFO("[menu-kbm] title preload: START for controller 1, menu shows on the first press");
      }
    }
    // The native title opens several seconds before it accepts Start.
    // Retry a real press from the same controller until the title exits.
    const bool native = phase == BootScreen::Title && !TitleOverlay() &&
                        nhl::branding::NativeMenuThemeEnabled();
    if (native && any) {
      int none = -1;
      if (g_native_start_user.compare_exchange_strong(none, int(user)))
        nhl::fast_boot::SetTitleLoading(true);
    }
    if (early || g_start_user.load() == int(user) ||
        (native && g_native_start_user.load() == int(user))) {
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now().time_since_epoch()).count();
      state->gamepad.buttons = uint16_t(!early && ms % 350 < 145 ? X_INPUT_GAMEPAD_START : 0);
      state->gamepad.left_trigger = state->gamepad.right_trigger = 0;
    } else if (any) {
      state->gamepad.buttons = uint16_t(X_INPUT_GAMEPAD_START);
      state->gamepad.left_trigger = 0;
      state->gamepad.right_trigger = 0;
    }
    return;
  }
  if (g_await_press.load(std::memory_order_relaxed)) {
    const bool any = (real & ~X_INPUT_GAMEPAD_GUIDE) != 0 || uint8_t(state->gamepad.left_trigger) > 128 ||
                     uint8_t(state->gamepad.right_trigger) > 128;
    if (any && g_await_press.exchange(false)) {
      g_hidden[user].store(real, std::memory_order_relaxed);
      REXLOG_INFO("[menu-kbm] title preload: first press, menu shown");
    }
    state->gamepad.buttons = 0;
    state->gamepad.left_trigger = state->gamepad.right_trigger = 0;
    state->gamepad.thumb_lx = state->gamepad.thumb_ly = state->gamepad.thumb_rx = state->gamepad.thumb_ry = 0;
    return;
  }
  uint16_t hidden = g_hidden[user].load(std::memory_order_relaxed);
  if (hidden) {
    hidden &= real;
    g_hidden[user].store(hidden, std::memory_order_relaxed);
    state->gamepad.buttons = uint16_t(real & ~hidden);
  }
  // Offline modes (Play Now) stop on the loaded match's hub until START ("Press START"). Online
  // matches go straight on: do the same, pulsing START on controller 1 until the game reports
  // it is in game (up to 30 s).
  if (user == 0 && g_hub_ready.load(std::memory_order_relaxed)) {
    const int64_t since = NowMs() - g_hub_ready_ms.load(std::memory_order_relaxed);
    if (since < 30000) state->gamepad.buttons = uint16_t(since % 350 < 145 ? X_INPUT_GAMEPAD_START : 0);
  }
  if (nhl::frame_pacing::InGameplay()) return;
  LobbyTile(user, state);
  if (user != 0) return;
  const int axis = int16_t(state->gamepad.thumb_ly);
  const int direction = (real & X_INPUT_GAMEPAD_DPAD_DOWN) || axis < -16000 ? 1 :
                        (real & X_INPUT_GAMEPAD_DPAD_UP) || axis > 16000 ? -1 : 0;
  if (g_menu_direction.exchange(direction) != direction && direction) g_menu_steps.fetch_add(direction);
  if (g_tiles.load(std::memory_order_relaxed)) {
    TileDirection(state);
  }
}

#endif
}  // namespace nhl::menu_kbm
