// The pictures of the F1 menu's HUT page (players, team logos, pack wrappers), from the match server's /hut-picture. UI thread.
#pragma once

#include <imgui.h>

#include <string>

namespace rex::ui {
class ImGuiDrawer;
}

namespace nhl::hut_pictures {

enum class Fit { kCentre, kBottom };
// The picture at `path` as large as fits in the box, in its own shape. False while it isn't there: it is asked for, draw something else.
bool Draw(ImDrawList* draw, rex::ui::ImGuiDrawer* drawer, const std::string& path, ImVec2 min, ImVec2 max, Fit fit = Fit::kCentre,
          float alpha = 1.0f);

}  // namespace nhl::hut_pictures
