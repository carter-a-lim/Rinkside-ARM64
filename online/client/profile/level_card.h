// EASHL post-match level card: when a Team Play / EASHL match ends and the game opens its own
// progress screen (the pro's XP bar, "LEVELED UP!": kNativeScreen), our player-level card covers
// it (online/client/ui/nhl_level_card.cpp draws an opaque backdrop, so the native bar never shows): the
// level badge, the XP this match gave in parts (played, win, grade, stats) and the bar moving to the
// new total, a level up when there is one. The native screen still runs underneath: the player's A
// press advances it as before, the screen changes and our card fades out over the next one. So: the match ends,
// A, our card, A, on.
//
// Data: the player's Team Play line (online/client/profile/name_tags.h FetchOtpLine: level, XP, the latest game's XP)
// taken when the match starts, and asked for again (?fresh=1) every 2 s from the moment the card
// shows until the server has counted a newer game (last_game changes), at most kWaitFor.
//
// A match that ends because every opponent left has no progress screen, only a message box ("All opponents have left the
// game. You win!", spectating/midjoin_leave.cpp). The card covers that box and says so itself; A closes both.
//
// The screen changes come from the front end's ActionScript trace (shared/frontend/apt_trace.cpp hands every
// line to OnAptTrace): "changeMainScreen() [sScreenId, objContextData] <id>,...".
//
//   NHL_LEVEL_CARD=0               off: the game's own progress screen shows
//   NHL_LEVEL_CARD_TEST=<seconds>  a card every n seconds anywhere (previews), with
//                                  NHL_LEVEL_CARD_TEST_LINE=level,level_xp,level_next,xp,game,win,grade,stats
//                                  as the after line (default 7,380,520,...) and no server
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "online/client/profile/name_tags.h"

namespace nhl::level_card {

// The game's own EASHL post-match progress screen (fe/ion/game/screens/online/proprogressreportscreen.big).
inline constexpr std::string_view kNativeScreen = "ProProgressReport";

struct Card {
  uint64_t serial = 0;          // a new card has a new serial
  std::string gamertag;
  std::optional<name_tags::OtpLine> before;  // when the match started (nothing: not fetched)
  std::optional<name_tags::OtpLine> after;   // with this match counted (nothing: still waiting)
  bool walkover = false;        // every opponent left: over the game's message box, not its progress screen
  bool gave_up = false;         // the server never counted the match (kWaitFor passed)
  double shown_at = 0;          // seconds (steady clock) when it showed
  double counted_at = 0;        // when `after` came in (0: not yet)
  double closed_at = 0;         // when the game moved on (0: up): it stops where it is and fades out over kFadeOut
  bool no_start_line = false;   // `before` was not known until `after` came
};

bool Enabled();

// Every ActionScript trace line (shared/frontend/apt_trace.cpp).
void OnAptTrace(std::string_view text);

// How long a closed card takes to go: it keeps the screen covered at first, while the game's next screen comes up.
inline constexpr double kFadeOut = 0.75;

// Whether the card is on the screen, its fade out included. Cheap, any thread: the rank card waits for it.
bool Showing();

// The card to draw now, if any.
std::optional<Card> Current();

// The game gets no pad input yet: the card just came up over live play.
bool HoldsInput();

// Seconds on the steady clock (the card's shown_at).
double Now();

}  // namespace nhl::level_card
