// Vulkan and Metal both merge keyboard input into controller 1.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include <rex/input/input.h>

namespace nhl::menu_kbm {

// The setting (launcher > Settings > Controller, key menu_kbm): on by default.
bool Enabled();
// Use the requested present interval, including faceoffs and play before the first simulation tick.
bool MatchKeysActive();
#ifdef __APPLE__
inline std::atomic<bool> editing_keys{false};
#endif
void SetEnabled(bool on);

// One presented frame. Stick directions are -1, 0 or 1 in XInput coordinates.
struct Keys {
  uint16_t buttons = 0;
  uint8_t triggers = 0;  // 1 left, 2 right
  bool gameplay = false;
  int8_t lx = 0, ly = 0, rx = 0, ry = 0;

  bool Held() const { return buttons || triggers || lx || ly || rx || ry; }
  bool operator==(const Keys&) const = default;
};
void Feed(Keys keys, float wheel, bool blocked);

// Map horizontal navigation onto the game's list only on a recognized tile page.
void SetTileNavigation(bool active);
int TakeMenuSteps();
// The overlay's LOBBY tile beside a mode strip: the game's selected item there (-1: no such tile
// on screen, which also drops its focus), whether the tile has focus, and the mouse moving onto it.
void SetLobbyTile(int picked, int count);
// The item a mapped direction is stepping the game to (drawn as selected until it gets there; -1).
int NavTarget();
// An item a mapped direction asked the overlay to select in one move (online::PointAt with
// select, then a Y pulse into the main menu's handler); -1 none. Taken once.
int TakeSelectRequest();
// A real controller was used since the last call (the menus leave mouse mode).
bool TakePadActivity();
// No wheel or hover step queued or held (the overlay's thread, as Feed).
bool PulseIdle();
bool LobbyFocus();
// The overlay's two-card choice page (Team Play lobby or custom lobby): marked each painted
// frame. Left and Right move the focus between the cards; A on the second card is Y.
void MarkChoicePair();
int ChoicePairFocus();
void SetChoicePairFocus(int card);
void SetLobbyFocus(bool on);
void ReserveButtons(uint16_t mask);
void FilterButtons(rex::input::X_INPUT_STATE* state);

// With the setting on, an empty controller-1 slot is the keyboard's: reported connected.
inline bool StandsIn(uint32_t user) { return user == 0 && Enabled(); }

// Merge after tuning the real pad. A keyboard direction owns just that stick until
// released. With no physical pad the same slot stays connected from startup.
void Apply(uint32_t user, uint32_t* result, rex::input::X_INPUT_STATE* state);

// PRESS START takes any button: from the title screen's opening (03_pressstart.big) to the next
// front-end file the game opens (its START reply), any button, trigger or key is START.
void OnAssetOpen(const char* path, size_t size);
bool OnTitle();
void SetTitleOverlay(bool show);
bool TitleOverlay();
bool StartQueued();
// The title took START by itself (preload) and the player has not pressed anything yet:
// the overlay keeps the title up and the game gets no input.
bool AwaitingPress();
// Asset-driven boot sequence shared with the full-screen overlay.
enum class BootScreen { Loading, Language, Legal, Title, Finished };
BootScreen Boot();
enum class MatchPhase { None, Loading, Intro, Scoreboard };
MatchPhase MatchLoading();
// The overlay requests live video only while it owns the matchup screen.
// The renderer acknowledges a frame only when it replaced the movie draw.
void RequestArena(bool enable);
// Frontend steps per call while the RinkSide menu covers the native one (shared/diagnostics/menu_probe.cpp
// hooks): 1 = normal. Set by the overlay each frame.
void SetMenuRepeat(int n);
int MenuRepeat();
bool ArenaRequested();
void PresentArena(bool ready);
bool ArenaVisible();
// The exact uniform movie requested by the team picker, including alternates.
std::string Jersey(int team);
// The jersey pages' Apt trace ("INIT TRANSITION: artAssets/jerseys/jersey_<a>_<team>_<kit>.swf"),
// logged on every change: the file open is only seen the first time a kit is shown.
void OnMenuTrace(std::string_view text);
// Native Controller Settings from either Customize or the in-match pause menu.
bool ControllerSettings();
// The match loading hub has loaded the match and waits for START (offline modes such as Play
// Now; its trace "loadingScreenHub::showToggles"). Cleared in game or when a match loads.
bool LoadingHubReady();
// The match's loading hub has handed over to the game ("Notification.eSubState.INGAME").
bool LoadingHubLeft();
// The guest's pad read for `user`, last: on the title any button becomes START; buttons still held
// from it are hidden from the next screen until let go.
void TitleAnyButton(uint32_t user, uint32_t result, rex::input::X_INPUT_STATE* state);

}  // namespace nhl::menu_kbm
