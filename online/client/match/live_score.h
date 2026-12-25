// The live score of an online game, for the website's and launcher's game lists. It is read
// from the game's own scorebug state, the values it hands the scorebug overlay (the hook of
// sub_829B3D70 in online/client/match/live_score.cpp), not from what the overlay draws:
// overlay packs and mods restyle that (Classic Broadcast, 0.33.12, silently broke the reader
// of the stock overlay's text boxes). While a signed-in player's game shows it, the board
// goes to the match server (POST /api/live) every few seconds; the server shows it on the
// game the player is in. With it goes the player's own side (home / away) from the match
// setup and their position from the match lineup, so the website and launcher can list who
// plays where on which team.
//
// NHL_LIVE_SCORE_LOG=1 logs each new score or period (offline too).

#pragma once

#include <optional>
#include <string>
#include <vector>

namespace nhl::live_score {

// Whether to read the scoreboard: a signed-in account (offline activity included),
// Discord presence, the rink feed, or the dev log.
bool Wanted();

// This copy's side in the match (0 home, 1 away; -1 unknown), from the match setup
// (online/client/spectating/observer.cpp), sent with the scoreboard.
void SetSide(int side);

// This copy's player's position ("C", "RW", "LW", "RD", "LD", "G"; a string literal), from the
// match lineup at a faceoff (online/client/lobby/lobby_positions.cpp). SetSide() forgets it.
void SetPosition(const char* position);
bool PositionKnown();

// The scorebug's state was updated: away team, its score, home team, its score, period, clock.
void OnScorebug(const std::vector<std::string>& row);

struct Board {
  std::string away, home;
  int away_score = 0, home_score = 0;
  std::string period, clock;  // clock "" when not shown
  bool operator==(const Board&) const = default;
};

// Those texts as the scoreboard (nothing when they aren't one; the clock may be missing).
std::optional<Board> Parse(const std::vector<std::string>& row);

// The scoreboard showing now, if one is (the live rink feed, online/client/spectating/rink_feed.cpp).
std::optional<Board> Shown();

}  // namespace nhl::live_score
