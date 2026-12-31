// Faceoff checkpoints, C1 (documentation/online/spectating-live-join.md): what a player's copy is about to load
// at a faceoff restore (online/client/spectating/c1_capture.cpp), which a spectator that joins at that faceoff
// loads instead of simulating the match (online/client/spectating/observer_join.cpp).
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "shared/gameplay/arcade_threes.h"
#include "shared/gameplay/threes_score.h"
#include "online/client/netplay/sim_pass.h"
#include "online/client/spectating/midjoin_controls.h"
#include "online/client/spectating/midjoin_pro.h"
#include "online/client/spectating/midjoin_teams.h"
#include "online/client/spectating/team_lines.h"

struct PPCContext;

namespace nhl::c1 {

// One NHLInputSystem controller (list *(*0x83D18BE8), +4 next): +0x54 its lineup code, and
// +0x10..+0x5B (pad index, current pad +0x14, previous pad +0x34, heading +0x58).
struct Controller {
  uint32_t code = 0;
  std::array<uint8_t, 0x4C> bytes{};
};

// A human's lineup entry (game data +0x68 + 4 x team): the copy's game index of the slot that holds
// it, and +0x28, the roster index of the skater it controls.
struct HumanEntry {
  uint8_t team = 0, entry = 0, slot = 0, roster = 0;
  std::string name;
  // Their control settings (midjoin_controls.h), behind the tag "CTL1" at the very end of the checkpoint.
  std::optional<nhl::midjoin::Controls> controls = std::nullopt;
};
struct Checkpoint {
  uint32_t x = 0, r = 0;        // the capturing copy's record indices of X and R (NHL_PROBE's)
  uint32_t take_tick = 0;       // mgr+0xC
  uint32_t ordinal = 0;         // SitcomData+0x44 after FACEOFF enter
  uint32_t seq_x = 0;           // byte 2 of record X (the first present slot's sequence)
  uint32_t skip_counter = 0;    // the frame-skip counter (+0x1C of sub_828A0360's object) at X's first frame
  std::array<uint8_t, 96> staged{};  // NHLInputSystem+0x14 (12 x {u32 flags, u8 valid, pad}) at X's first frame
  std::vector<uint8_t> archive;      // the milestone archive, its used bytes
  std::array<uint8_t, 0x48> sitcom{};
  std::array<uint8_t, 2> line{};     // the two teams' +0x148
  std::array<uint8_t, 16> fight{};
  std::array<uint8_t, 2> sync_counter{};
  std::vector<Controller> controllers;
  // Each skater's faceoff-placement scale from his height, as {object index, float bits}. Sent after
  // the controllers behind the tag "HGT1": an older relay or game reads up to the controllers and
  // ignores it, and a checkpoint without it agrees on no scales.
  std::vector<std::pair<uint32_t, uint32_t>> scales;
  // The humans' lineup entries at X, behind the tag "LUP1" after the scales. The archive does not
  // hold the lineups: a spectator that starts after a mid-match hand-over repeats it from these
  // (midjoin.h RepeatHandOvers).
  std::vector<HumanEntry> humans;
  // RecordHash of the eight records up to X, X's last, behind the tag "TRL1" after the lineups. A
  // joiner starts only where its own last eight are these: one byte of X's is not enough to tell it
  // from its neighbours (runs r37, t1b, q1), nor to see one player's inputs a tick off (run e1).
  std::array<uint32_t, 8> trail{};
  // Each skater's ratings (speed, shooting, ...: kRatingWords words of his object), as {object
  // index, values}, behind the tag "ATR1" at the end. The archive does not hold them, the game
  // rewrites them mid-match from each copy's own tables (a player leaving), and one that differs
  // splits the copies a few ticks into the next play (run w4 2026-12-21).
  std::vector<std::pair<uint32_t, std::array<uint16_t, 32>>> ratings;
  // The players mid-match joiners brought (midjoin_pro.h), behind the tag "PRO1" at the very end: a copy
  // that starts here has not made those hand-overs, and a joiner's player stays when he leaves.
  std::vector<nhl::midjoin::SeatedPro> pros;
  // The skaters whose human left, behind the tag "LFT1" after the players (run k4 2026-12-21: a copy that
  // joined later kept the leaver's own ratings in the tables, and parted at his next collision).
  std::vector<nhl::midjoin::LeftSkater> left;
  // Each skater's part in the last penalty (whose, how long, whether a goal ends it, who was fouled:
  // 15 words from +0x170, and +0x5C8), as {object index, words}, behind the tag "PEN1" after those who
  // left. The archive holds only some of it: a newcomer's CPU skaters did not go after the player who
  // had fouled them, and parted from the others' (run ss3 2026-12-21).
  std::vector<std::pair<uint32_t, std::array<uint32_t, 16>>> penalties;
  // The AI's normal-deviate generator (sub_833FCFB0): it draws them in pairs and keeps the second, as {one is
  // kept, it}. Behind the tag "GAU1" after the penalties.
  std::array<uint32_t, 2> gauss{};
  bool has_gauss = false;
  // What the stoppages leave behind in globals the archive does not hold (kStoppage), behind the tag "STP1".
  std::array<uint32_t, 6> stoppage{};
  bool has_stoppage = false;
  // Ultimate Team: what each skater's line chemistry adds to his 29 ratings (-17 to 7), as {object index, values},
  // behind the tag "CHM1" at the very end. The game works it out only now and then, from the strength on the ice at
  // that moment, so a copy that starts here may not have what the others still play with.
  std::vector<std::pair<uint32_t, std::array<int8_t, 29>>> chemistry;
  // The match's teams and jerseys, behind the tag "TMS1" at the end (midjoin_teams.h).
  nhl::midjoin::MatchTeams teams;
  // EASHL and Team Play: both teams' lines and the lineup manager's rosters (team_lines.h), behind the tag "LNS1" at
  // the very end.
  nhl::midjoin::TeamLines lines;
  // The main RNG at R, behind the tag "RNG1" at the end (online/client/netplay/sim_rng.cpp).
  nhl::det::SimRngState rng;
  std::optional<nhl::arcade::ScoreCheckpoint> threes;
  std::optional<nhl::arcade::RestartCheckpoint> restart;
};

// This copy's main RNG becomes the checkpoint's. A difference is reported, except when joining.
void AgreeRng(uint8_t* base, const Checkpoint& first, bool joining);
// The skaters' ratings and height scales as the players' copies have them. A joiner's first start needs them after
// AgreePros: the game gives a leaver's skater the default ratings, not his own (run ch3).
void TakeRatings(PPCContext& ctx, uint8_t* base, const Checkpoint& c);

std::vector<uint8_t> Serialize(const Checkpoint& c);
std::optional<Checkpoint> Parse(const std::vector<uint8_t>& bytes);
// Who plays where now ("RSLU 1", online/client/spectating/midjoin.h LineupText) to the relay, as
// at each faceoff; the relay takes it from players only. After a mid-match hand-over, so Blaze
// sees the joiner seated and the next join can go out at the next faceoff, not the one after.
void SendLineup(uint8_t* base, const char* why);
// "RSTD 1": the match's two team records, packed (team_records.cpp), for its spectators.
void SendTeams(std::vector<uint8_t> packed);
// Tells the relay this copy knows who joins next (RSJOIN's text) and is ready for their slot: the
// relay lets them in once every player's copy has said so.
void SendJoinKnown(const std::string& join);

// The per-frame skip check sub_828A0360 (its hook is online/client/netplay/det_clock.cpp's), before it runs.
void OnSkipCheck(PPCContext& ctx, uint8_t* base);
// After it ran: r3 is its result (1 = this frame's gameplay modules are skipped).
void AfterSkipCheck(PPCContext& ctx, uint32_t object, uint8_t* base);

// Object `object` (0-39 of the table at 0x83C1D318)'s faceoff-placement scale from his height (the
// player's own height getter: who is behind the object), as float bits; false for a goalie or no
// skater. Sim thread (it calls guest code). The desync trace records it (online/client/diagnostics/desync_trace.cpp).
bool SkaterHeightScale(PPCContext& ctx, uint8_t* base, uint32_t object, uint32_t& bits);

}  // namespace nhl::c1
