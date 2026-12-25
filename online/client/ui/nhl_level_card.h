// EASHL post-match level card (online/client/profile/level_card.h): a full screen over the game's own progress screen. The
// level badge (nhl_level_badge.h) stands on the left; on the right the match's XP comes in part by part and feeds the total
// and the level bar. A level gained takes the whole screen for a moment (a new tier for longer), then the card settles back.
// Built from the kit it shares with the rank card (nhl_progress_kit.h). Drawn from the scorer banner's dialog.
#pragma once

#include <imgui.h>

#include "online/client/profile/level_card.h"

namespace nhl::ui {

// Draws the post-match level card when online/client/profile/level_card.h has one.
void DrawLevelCard(ImGuiIO& io);

// The card as it is at `now` (seconds on the card's clock: shown_at, counted_at, closed_at). Pure ImGui draw-list code with no
// state of its own, so tools/content/card_previews draws any moment of it; there level_card::Current and Now need stand-ins.
void DrawLevelCardAt(ImDrawList* draw, const level_card::Card& card, double now, ImVec2 display);

// Where the card's story is at `now`, for the logs and the previews.
struct LevelCardState {
  int level = 1;             // the level it shows
  float fill = 0;            // the bar, 0..1
  bool level_up = false;     // the last level gained has been stamped
  bool done = false;         // everything has come to rest
  double level_up_at = 0;    // on the card's clock; 0: no level gained (or not counted yet)
  double done_at = 0;        // 0: still waiting
};
LevelCardState LevelCardStateAt(const level_card::Card& card, double now);

}  // namespace nhl::ui
