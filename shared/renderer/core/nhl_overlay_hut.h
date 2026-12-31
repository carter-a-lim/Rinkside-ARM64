// What the F1 menu's HUT page (nhl_overlay_hut.cpp) and its lineup editor (nhl_overlay_hut_lineup.cpp) share: cards and presses.
#pragma once

#include <imgui.h>

#include <string>

#include "online/client/hut/hut_site.h"

namespace rex::ui {
class ImGuiDrawer;
}

namespace nhl::ui::hut {

constexpr float kCardShape = 1.42f;  // a wide card's width / height

// A place to press: takes the mouse, the keyboard and the controller. `lit`: the pointer or the controller is on it.
bool Hit(const char* id, ImVec2 min, ImVec2 max, bool* lit = nullptr, bool* held = nullptr);

// A card as the lines of the game's My Team show it. `type`: a player's type ("PWF"), or "".
void DrawWide(ImDrawList* draw, rex::ui::ImGuiDrawer* drawer, const hut_site::Card& card, const char* type, ImVec2 min, float width,
              float alpha = 1.0f);
// A team's logo, or its letters on its colour.
void DrawMark(ImDrawList* draw, rex::ui::ImGuiDrawer* drawer, const std::string& picture, const std::string& letters, uint32_t color,
              ImVec2 min, ImVec2 max, float alpha = 1.0f);
// Text in a box, cut with "..." when it's longer; align 0 left, 0.5 centre, 1 right.
void DrawFitted(ImDrawList* draw, ImFont* font, float size, ImVec2 min, float width, float align, ImU32 color, const std::string& text);

const char* PositionOf(const hut_site::Card& card);  // "C" to "G", "HC", or ""
std::string Num(int n);  // 12,000
std::string Many(int n, const char* one);  // "1 card", "2 cards"

// The player's lineup on the ice, to change. The id of a card they want to see, else 0.
int DrawLineup(rex::ui::ImGuiDrawer* drawer, const hut_site::Site& site);

}  // namespace nhl::ui::hut
