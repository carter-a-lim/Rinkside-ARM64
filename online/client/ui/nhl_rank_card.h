// The ranked result card's picture (nhl_rating_card.cpp shows it and gets the result): apart from it so
// tools/content/card_previews can draw it without the game. Pure ImGui draw-list code.
#pragma once

#include <imgui.h>

#include "online/client/profile/name_tags.h"

namespace nhl::ui {

// How long the card is up, its way in and out included: longer for a promotion.
float RankCardSeconds(const name_tags::RankedResult& result);
// The end of that: its way out.
inline constexpr float kRankCardExit = 0.45f;

// Draws it `t` seconds after it came up on a screen of size `display`. The rank icons come from DrawRankIcon
// (nhl_rating_card.h; the previews have their own).
void DrawRankCard(ImDrawList* draw, const name_tags::RankedResult& result, float t, ImVec2 display);

// What the card is about ("result", "promoted", "revealed", "placement", "demoted"), for the logs.
const char* RankCardKind(const name_tags::RankedResult& result);

// A made-up result for the previews, "rating,change[,placement played,placement required[,forfeit 0|1]]": the ranks
// follow from the ratings; played < required is still placing, played = required is the game that ended it.
name_tags::RankedResult TestRankedResult(const char* line);

}  // namespace nhl::ui
