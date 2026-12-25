// Post-game ranked result: after a ranked game is counted, a broadcast plate opens at the top of the screen with the
// rank icon, the rating counting to its new value and the way to the next rank; a promotion or the end of placement
// grows into the new rank's own moment (the picture: online/client/ui/nhl_rank_card.h). It leaves by itself and never
// takes input. It never comes up during play or over the level card (online/client/profile/level_card.h): a result
// waits until they are over, and a card that play starts under leaves at once.
//
// The result comes from the match server (online/client/profile/name_tags.h LastRanked), polled
// every few seconds while in an online game and for a while after it; only a
// game counted after the game started shows a card.
//
//   NHL_RATING_CARD_TEST=1   show the latest counted game right away (preview)
//   NHL_RATING_CARD_TEST_LINE=rating,change[,placement played,placement required[,forfeit 0|1]][;...]
//                            made-up results in turn, no server (TestRankedResult), one every NHL_RATING_CARD_TEST
//                            seconds (at least 10)
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <imgui.h>

#include <rex/ui/imgui_dialog.h>

#include "online/client/profile/name_tags.h"

struct ImFontAtlas;

namespace nhl::ui {

// A PNG from the exe's resources (shared/assets/branding/branding.rc.in), scaled to
// size x size straight RGBA; empty if missing. COM must be initialized.
std::vector<uint8_t> DecodePngResource(int resource, int size);

// A rank's icon (0 Rookie .. 4 Hall of Fame) from the UI atlas, once AddIcons ran.
void DrawRankIcon(ImDrawList* draw, int rank, ImVec2 center, float size, float alpha = 1.0f);

class NhlRatingCard : public rex::ui::ImGuiDialog {
 public:
  explicit NhlRatingCard(rex::ui::ImGuiDrawer* drawer);
  ~NhlRatingCard();

  // From the app's OnConfigureFonts, after every font: puts the rank icons in
  // the ImGui atlas (they upload with it) and builds the atlas.
  static void AddIcons(ImFontAtlas* atlas);

 protected:
  void OnDraw(ImGuiIO& io) override;

 private:
  // Shared with the poller, which is not waited for: it may be in a request of up
  // to 6 s, and finishes it after the card is gone.
  struct Shared {
    std::atomic<bool> stop{false};
    std::mutex mutex;
    std::optional<nhl::name_tags::RankedResult> pending;  // set by the poller
  };
  static void Poll(std::shared_ptr<Shared> shared);
  static void PlayTestLines(std::shared_ptr<Shared> shared, std::string lines);

  std::shared_ptr<Shared> shared_ = std::make_shared<Shared>();
  std::optional<nhl::name_tags::RankedResult> shown_;
  double shown_at_ = 0;
  double played_at_ = -1e9;  // the last frame of play
  bool held_ = false;         // logged that a result waits
};

}  // namespace nhl::ui
