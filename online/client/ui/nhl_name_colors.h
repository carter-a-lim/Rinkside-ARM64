// The F1 menu's Profile tab: the colour of your name in games, of the ones you unlocked. The match
// server keeps the pick and decides what's unlocked (GET/POST /api/name-colors).
#pragma once
#include <string>

struct ImFont;

namespace nhl::ui::name_colors {
// The section, as wide as the window: a tile a colour, your name on the ice in it; pressing an
// unlocked one picks it. Nothing until the server has answered.
void Draw(const std::string& user, ImFont* bold);
}  // namespace nhl::ui::name_colors
