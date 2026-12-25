// EASHL scorer card overlay: shows online/client/match/scorer_banner.h's latest goal as a card (nhl_scorer_card.h) right
// above the scorer, followed through the game's indicator table. Pops up, holds a few seconds, fades; never takes input.
#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include <imgui.h>

#include <rex/ui/imgui_dialog.h>
#include <rex/ui/immediate_drawer.h>

#include "online/client/match/scorer_banner.h"
#include "online/client/ui/nhl_scorer_card.h"

namespace nhl::ui {

// F1 > Graphics > Goal cards (saved as goal_cards): off draws no card on this screen. UI thread.
bool GoalCardsShown();
void ShowGoalCards(bool shown);

class NhlScorerBanner : public rex::ui::ImGuiDialog {
 public:
  explicit NhlScorerBanner(rex::ui::ImGuiDrawer* drawer);

 protected:
  void OnDraw(ImGuiIO& io) override;

 private:
  rex::ui::ImGuiDrawer* drawer_;
  std::optional<nhl::scorer_banner::Banner> shown_;
  uint64_t seen_serial_ = 0;
  double shown_at_ = 0;
  double cut_at_ = -1;     // card time of the last camera cut (b.cuts), -1 none
  uint32_t cuts_seen_ = 0;
  float visible_ = 1.0f;    // fades to 0 while the scorer is out of the shot
  float hidden_ = 0;        // seconds it spent faded out: the card stays that much longer
  ImVec2 last_off_{};       // where he was, out of the shot (for the log)
  ImVec2 anchor_{};          // the scorer's point on screen, followed smoothly
  bool have_anchor_ = false;
  bool logged_ = false;      // its place was logged
  std::string background_;   // its background id (online/client/ui/nhl_scorer_backgrounds.h)
  size_t cycle_ = 0;         // NHL_SCORER_BANNER_BG=cycle: the next background
  // A secret background just unlocked (online/client/profile/konami.h): its reveal card, from reveal_at_.
  uint32_t secret_seen_ = 0;
  double reveal_at_ = -1;
  std::string reveal_id_, reveal_error_;
  void DrawSecretReveal(ImGuiIO& io);
};

}  // namespace nhl::ui
