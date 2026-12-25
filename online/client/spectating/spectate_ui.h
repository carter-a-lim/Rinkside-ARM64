// Spectating in the game's own menus (documentation/online/spectate-ui.md): the host end of the patched
// front-end movies (online/client/spectating/spectate_ui_assets.inc).
//
// The movies load fe/ion/game/rinkside/rsstate.big every second (scorebug in an online
// match, the online zone in the menus); it is served here, built for the current state
// of the spectator API (contract C9, online/client/spectating/observer.h). The spectator pause menu loads
// rscmd_<name>.big to ask for a camera preset (cam0..cam2), the next or previous followed
// player (next, prev) or to leave (leave); the open is the command.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace nhl::spectate_ui {

// Called for every guest open of a loose asset (shared/filesystem/loose_tree_device.cpp). The bytes to
// serve instead of the file, or nullptr to serve the file.
std::shared_ptr<const std::vector<uint8_t>> ServeAsset(std::string_view path);

// True while the match scorebug (overlay_0) is loaded and polling rshud.big: it shows the
// update notice in its own drop-down message, so the overlay card need not.
bool HudShowsNotices();

// A spectator joining the match (online/client/spectating/seat_request.cpp): what it is choosing or
// waiting for, for the chat overlay's card (render thread). `cover`: the copy is still replaying
// the match from the last faceoff to reach live play (x8, observer.h CatchingUp), which is hidden
// behind a full-screen card so the player first sees the match at the current time. False when
// there is nothing to show.
struct JoinCard {
  std::string title;
  std::vector<std::string> lines;
  bool cover = false;
  // While choosing a position: the chooser (away on the left, home on the right, each team's open
  // positions under its logo, the score above). Teams are the scorebug's abbreviations ("VAN"),
  // empty when it isn't read; then no logos and no score.
  struct Chooser {
    bool on = false;
    std::string away, home, period, clock;
    int away_score = -1, home_score = -1;
    std::array<bool, 12> open{};  // home 0..5, away 6..11: G, LD, RD, LW, C, RW
    int pick = -1;
    std::array<int, 2> humans{};  // home, away; -1 not known yet
    std::array<std::string, 12> names;  // who plays there, as `open`; "" nobody
    std::string self;                   // this player
  } chooser;
};
bool JoinCardNow(JoinCard* out);

}  // namespace nhl::spectate_ui
