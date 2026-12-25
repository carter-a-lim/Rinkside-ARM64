// The front-end movies for spectating (online/client/spectating/spectate_ui_assets.inc, documentation/online/spectate-ui.md),
// built with shared/frontend/branding_assets.cpp's Apt machinery.
#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace nhl::branding {

// What fe/ion/game/rinkside/rsstate.big tells the menus (_global.rsSpec).
struct SpectateState {
  // go: load the match now (a spectator that joined it in progress skips the lobby screens).
  // leave: quit the match being watched, as the pause menu does.
  bool on = false, catching = false, pending = false, failed = false, go = false, leave = false;
  int watchers = 0, camera = 0;
  // Joining the match (online/client/spectating/midjoin.h SeatView): open[i] the position i (team * 6 + seat,
  // G LD RD LW C RW) may be asked for; seat the one asked for (-1 none); seat_state its
  // SeatView::State (0 none, 1 asked, 2 held for the faceoff, 3 joining, 4 refused).
  std::array<bool, 12> open{};
  int seat = -1, seat_state = 0;
  // The pause menu shows Join Match (an open position, and no claim held or under way) and
  // Cancel Join (a request asked or held).
  bool join_menu = false, join_cancel = false;
  // The controls line under the spectating tag: RS_LEGEND_<legend>, its <0> the position
  // RS_SEAT_<legend_arg> (0 the controls, 1 the controls with BACK Join Match, 2 choosing a
  // position, 3-6 a request asked, held, joining, refused).
  int legend = 0, legend_arg = -1;
  // Choosing (legend 2): the team of legend_arg (RS_TEAM_<n>, 0 home) and its humans now.
  int legend_team = 0, legend_humans = 0;
  // The update notice for the scorebug's drop-down message (title: text); notice_id grows
  // with each new text and is 0 while there is none.
  int notice_id = 0;
  std::string notice;
  // This player may start a forfeit vote now (online/client/match/forfeit.h): the pause menus show Forfeit.
  bool forfeit = false;
  bool operator==(const SpectateState &) const = default;
};

// Writes the patched game browser, scorebugs, pause menus and online zone, and the
// rinkside/ state and command movies, into the generated overlay (from PrepareAssets).
void PrepareSpectateAssets(const std::filesystem::path &compiled_root,
                           const std::filesystem::path &writable_cache);

// rsstate.big for `state`; nullptr before PrepareAssets has run or when it failed.
std::shared_ptr<const std::vector<uint8_t>> SpectateStateMovie(const SpectateState &state);

}  // namespace nhl::branding
