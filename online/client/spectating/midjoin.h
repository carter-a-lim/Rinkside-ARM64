// Joining an EASHL match in progress, the game's side (documentation/online/mid-match-join.md; midjoin.cpp).
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "online/client/spectating/c1.h"

struct PPCContext;

namespace nhl::midjoin {

// Who takes which position next: the game attribute RSJOIN ("<team>:<lineup entry>:<gamertag>",
// Blaze's MidMatch; "" when nobody), from the network pump. The game thread takes it up between
// joins (a join under way finishes first); NHL_TEST_JOIN (rigs) overrides it.
void Announce(const std::string& rsjoin);
// The spectator feeder's pump: `live` once this copy plays within a second of the relay's
// newest tick at x1. The joiner's copy then sends the relay its own player and that it is ready
// (SendOwnPro, SendJoinReady).
void OnFeed(PPCContext& ctx, uint8_t* base, bool live);
// This copy asked for a position: the relay wants its player and its ready again. Any thread.
void SeatAsked();
// `join` is still the join announced (RSJOIN). Any thread.
bool Announced(const std::string& join);
// The humans' positions now, "<team>:<lineup entry>:<gamertag>,..." (team 0 home; entries C, RW,
// LW, RD, LD, G as the side select lists them; online/blazeserver/MidMatch.cs). Sent to the relay
// with each faceoff checkpoint (c1_capture.cpp), which passes it to Blaze.
std::string LineupText(uint8_t* base);
// The humans' lineup entries now, for the faceoff checkpoint (c1.h HumanEntry).
std::vector<nhl::c1::HumanEntry> HumanEntries(uint8_t* base);
// A spectator's copy at the restore of its starting checkpoint (observer_join.cpp): each human the
// checkpoint's lineup has and this copy's has not (a mid-match joiner seated before that faceoff)
// is handed its position here as the players' copies did, before the restore loads the controllers.
// Also at a later faceoff's restore, for an earlier joiner's entry replayed during the catch-up.
// Returns the game indices handed over.
std::vector<uint8_t> RepeatHandOvers(PPCContext& ctx, uint8_t* base, const std::vector<nhl::c1::HumanEntry>& humans);

// The joiner's copy, once the relay made it a player: the observer role lets its input driver
// and comm receive run (observer.cpp), and its own flag tests are a player's.
bool Playing();
// On such a copy, its team (0 home, 1 away), else -1.
int OwnTeam();
// A joiner entered this match (on any copy: the players' too). Reset with the match.
bool AnyJoined();
// The stock drop handler is running (midjoin_leave.cpp).
void Dropping(bool on);
// The joiner's copy, just after the hand-over, still has a timed EASHL screen up (an intermission's
// Coach Feedback, left open while it spectated): its pad gets A taps until it closes (input_block.cpp).
bool CloseLeftoverScreen();
// An intermission or pause screen covers this copy.
bool ScreenUp();
// Every line the game's menu scripts trace: which screen is up.
void OnAptTrace(std::string_view text);
// The menus take a join: no change of theirs (into a match, out of one) is under way, and the last one is
// a moment ago. Any thread.
bool MenusReady();
bool MenusUp();  // the menus came up once since the game started
uint32_t MenusShown();  // how many times a menu came up: more than before = back from a match
// A match in progress sends this copy to its loading screen (RSGO), but not before the side select screen has
// checked rosters and tuners. Sent while it did, the screen said "The game timed out before you were ready", left
// the match, and opened the loading page all the same with an empty box over it (runs h2, m1 2026-12-21).
void GoComes();
bool SetupChecked();  // true 8 s after GoComes at the latest
// A new match (StartMatch prep).
void Reset();
// The multi comm's receive is about to run (r3 the comm): a player's copy gives the relay slot
// the joiner will get its row.
void BeforeReceive(uint8_t* base, uint32_t comm);
uint32_t Comm();
// The QueueManager's input handler sub_8313E540 (its hook in probe.cpp calls this, which calls
// the original): a joiner's first input makes its slot live.
void QmInput(PPCContext& ctx, uint8_t* base);

// The spectator feeder (observer_feed.cpp).
// The slots its merge waits for, from the QueueManager's count.
bool FeedSkips(uint32_t index);
// Changes when a slot opens or the joiner's own starts to count: the merge starts over with it.
uint32_t FeedEpoch();
// A relay tick lists a relay slot the feeder has no game index for: on the joiner's copy, its own.
// `reuse`: the game index a leaver had in that relay slot, -1 for a slot nobody had.
void JoinerStart(PPCContext& ctx, uint8_t* base, int32_t reuse);
// The first input from such a slot: its game index (the slot is live from this tick), or -1.
int32_t FeedAdmit(PPCContext& ctx, uint8_t* base, uint8_t relay_slot, int32_t reuse);
// Whose a relay slot is ("<team>:<lineup entry>:<gamertag>"), from the relay's stream, ahead of the
// slot's first input. Any thread. Cleared when a stream opens.
void NoteOwner(uint8_t relay_slot, const std::string& join);
void ClearOwners();
// A Team Play match ended here within the last minute because the other side has no humans left (midjoin_leave.cpp).
bool OpponentsLeft();
// A game index dropped (its human left).
void FeedForget(int32_t index);

// A spectator's choice of position (seat_request.cpp). Positions are indexed team * 6 + seat,
// seats G, LD, RD, LW, C, RW (online/blazeserver/MidMatch.cs), team 0 home.
struct SeatView {
  enum State { kNone, kAsked, kHeld, kJoining, kRefused };
  std::array<bool, 12> open{};  // RSOPEN
  int asked = -1;               // the position this player asked for, -1 none
  State state = kNone;          // kHeld: Blaze holds it until the next faceoff (RSWAIT)
  int pick = -1;                // the position shown while the spectator chooses, -1 not choosing
  bool full = false;            // the match takes joins, and every position is a human's (RSOPEN "-")
};
// The spectator's pad while it chooses (observer_camera.cpp): BACK starts choosing or withdraws
// a request, LEFT/RIGHT pick the away / home team, UP/DOWN the position on it, A asks for it, B stops.
enum class PickInput { kBack, kLeft, kRight, kConfirm, kCancel, kUp, kDown };
// The humans each team has in the match now (this copy's lineups), home first.
std::array<int, 2> TeamHumans();
// Who plays where in it, by position as in SeatView ("" nobody).
std::array<std::string, 12> SeatNames();
void PickButton(PickInput input);
// The game attributes RSOPEN, RSWAIT and RSJOIN, from the network pump (match_rules.cpp).
void OnSeats(const std::string& rsopen, const std::string& rswait, const std::string& rsjoin);
// Asks Blaze for position `index`, or withdraws the request (-1). False when nothing was sent.
bool AskSeat(int index);
SeatView Seats();
// Opens the chooser on the first open position, once a match (a join from the game browser).
void OfferChooser();
// A join from the launcher or the in-game lobby list: ask for `seat` ("H:LW") once it is open,
// or ("*", or taken meanwhile) open the chooser.
void WantSeat(const std::string& seat);
bool WantsSeat();
// The human in a team's lineup slot as a record of the setup's users table (208 bytes at `user`, zeroed by the caller):
// names, team, slot, owner, position, held skater. False when a CPU has the slot (midjoin_report.cpp).
bool LineupUser(uint8_t* base, uint32_t user, uint32_t team, uint32_t slot);
// While this thread makes the club scouting list: its record of a lineup slot, 0 for none (midjoin_scouting.cpp).
bool Scouting();
uint32_t ScoutedUser(uint8_t* base, uint32_t slot);
// A website Watch: only watching (BACK opens the chooser).
void WatchOnly();
std::string SeatText(int index);  // 11 -> "H:RW"
void ResetSeats();     // the spectator role starts: nothing of the last match's choice stays
void ForgetHumans();   // nor of its teams (TeamHumans, SeatNames), until this copy has loaded the match

// The gamertags over the humans, once somebody joined (midjoin_tags.cpp). Render thread.
void RefreshTags(PPCContext& ctx, uint8_t* base);
// The indicator arrows' draw (sub_83665BC0, `draw` the original): on a joined copy, the other
// humans' arrows get a player's colours for the draw (teammates' colour, opponents grey).
void DrawArrows(PPCContext& ctx, uint8_t* base, void (*draw)(PPCContext&, uint8_t*));

// NHL_MIDJOIN_PROBE=1: logs the slot, input, lineup and controller state (midjoin_probe.cpp).
void Dump(uint8_t* base, const char* why);
// FACEOFF enter (c1_capture.cpp): the dump, and the rig tests.
void OnFaceoff(PPCContext& ctx, uint8_t* base);

}  // namespace nhl::midjoin
