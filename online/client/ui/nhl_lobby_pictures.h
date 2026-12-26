// Players' pictures beside their gamertags on the menus: draws what
// online/client/lobby/lobby_pictures.h found (a round Discord picture, or the first letter) in
// the gap the game left before each name. Under every other overlay window and
// never takes input.
#pragma once

#include <memory>
#include <string>
#include <unordered_map>

#include <rex/ui/imgui_dialog.h>
#include <rex/ui/immediate_drawer.h>

#include <imgui.h>

struct ImDrawList;

namespace nhl::ui {

// A person's Discord picture (its address from the match server) as a circle of
// `diameter` around `center`; false while it isn't downloaded, or with no address:
// draw their initial instead. `drawer` makes its texture the first time.
bool DrawPicture(ImDrawList* draw, rex::ui::ImGuiDrawer* drawer, const std::string& url, ImVec2 center,
                 float diameter, float alpha = 1.0f);

// A player as a circle: their Discord picture by username (online players), or their
// initial in `ink` on `disc` until there is one.
void DrawPerson(ImDrawList* draw, rex::ui::ImGuiDrawer* drawer, const std::string& name, ImVec2 center,
                float diameter, float alpha, ImU32 disc, ImU32 ink, ImFont* font);

// The halo of a leader's name (lobby_pictures.h LeaderColor), drawn before the text itself:
// faint copies around it in `rgb`.
void DrawNameHalo(ImDrawList* draw, ImFont* font, float size, ImVec2 at, uint32_t rgb, float alpha, const char* text);

// The verified badge (a blue seal with a white check), `diameter` across.
void DrawVerifiedBadge(ImDrawList* draw, ImVec2 center, float diameter, float alpha = 1.0f);

class NhlLobbyPictures : public rex::ui::ImGuiDialog {
 public:
  explicit NhlLobbyPictures(rex::ui::ImGuiDrawer* drawer);

 protected:
  void OnDraw(ImGuiIO& io) override;

 private:
  rex::ui::ImGuiDrawer* drawer_;
};

}  // namespace nhl::ui
