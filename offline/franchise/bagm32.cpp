// Offline leagues with 32 teams (documentation/game/bagm-32-teams.md): guards in the league simulation and Vegas as a
// saved league's human team.
//
// sub_829896A0(r3 = the simulation, r4) plays one event of a simulated game: it lists the positions
// (0 C, 1 LW, 2 RW, 3 LD, 4 RD) of the attacking side's players on the ice into five slots and
// sub_82A5C0E8 draws slots until it finds a filled one. A side with no skater at any of those
// positions has none filled and the draw never ends: the advance hangs on that day. Then the event
// is left out (as sub_8298A438's guard in gmc_fixes.cpp does for a side with nobody on the ice).

#include <algorithm>
#include <cstdint>
#include <vector>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "offline/franchise/career_roster.h"
#include "offline/franchise/live_start.h"
#include "online/client/gm-connected/gmc32.h"

namespace {
constexpr uint32_t kSide = 18092;       // the attacking side (0 / 1)
constexpr uint32_t kOnIce = 4509 * 4;   // players on the ice, a word per side
constexpr uint32_t kPlayers = 4491 * 4; // six player pointers per side; a player's position at +16
constexpr uint32_t kTeam = 200;         // a side's block (8740 bytes each) starts with its team key
}  // namespace

REX_EXTERN(__imp__sub_829896A0);
extern "C" REX_FUNC(sub_829896A0) {
  const uint32_t sim = ctx.r3.u32;
  const uint32_t side = REX_LOAD_U32(sim + kSide);
  if (side < 2) {
    const int32_t on_ice = int32_t(REX_LOAD_U32(sim + kOnIce + side * 4));
    bool any = false;
    for (int32_t i = 0; i < on_ice && i < 6 && !any; ++i) {
      const uint32_t player = REX_LOAD_U32(sim + kPlayers + (side * 6 + i) * 4);
      const int32_t position = player ? int32_t(REX_LOAD_U32(player + 16)) : -1;
      any = position >= 0 && position <= 4;
    }
    if (!any) {
      static int logged = 0;
      if (logged++ < 20)
        REXLOG_WARN("[bagm32] simulation: side {} (team {}) has no skater on the ice ({} players); event skipped",
                    side, REX_LOAD_U32(sim + kTeam + side * 8740), on_ice);
      ctx.r3.u64 = 0;
      return;
    }
  }
  __imp__sub_829896A0(ctx, base);
}

// sub_8298DF00(r3 = the simulation, ...) plays a round of a simulated shootout and answers whether it is
// still tied; sub_82997498 calls it again for as long as it is. The rounds are as many as the side with the
// fewer shooters has (a side's block +12, the shooters' numbers from +376), so a side with none ties every
// round and the advance never ends (seen with Coachella Valley, a farm club of the 32-team league, on 2
// October). Such a side gets the list the game itself gives a team without a shootout order
// (sub_82978D20): its players 0-17.
REX_EXTERN(__imp__sub_8298DF00);
extern "C" REX_FUNC(sub_8298DF00) {
  const uint32_t sim = ctx.r3.u32;
  for (uint32_t side = 0; side < 2; ++side) {
    const uint32_t block = sim + kTeam + side * 8740;
    if (int32_t(REX_LOAD_U32(block + 12)) > 0 || int32_t(REX_LOAD_U32(block + 4)) <= 0) continue;
    static int logged = 0;
    if (logged++ < 20)
      REXLOG_WARN("[bagm32] simulation: side {} (team {}) has no shootout shooters; it gets its players 0-17", side,
                  REX_LOAD_U32(block));
    for (uint32_t i = 0; i < 18; ++i) REX_STORE_U32(block + 376 + i * 4, i);
    REX_STORE_U32(block + 12, 18);
  }
  __imp__sub_8298DF00(ctx, base);
}

// sub_82A22190(r3 = the league states, r4 = id, r5 = out, r6, r7, r8) reads a league state. A league keeps its
// human teams as a bit per team key in state 3 (Puck Peak's notes: 0x2715c8 / 0x2718bc write it, 0x271ae4 reads it
// back when a saved league loads), and the state's field has 31 bits: Vegas, key 31, comes back as 0 and a saved
// Vegas league had no human team. The table's layout is how every saved league is read, so it stays; when the
// mask reads 0 and the player's team (state 4) is Vegas, its bit is put back.
REX_EXTERN(__imp__sub_82A22190);
extern "C" REX_FUNC(sub_82A22190) {
  const uint64_t states = ctx.r3.u64, id = ctx.r4.u64, out = ctx.r5.u64, a = ctx.r6.u64, b = ctx.r7.u64,
                 c = ctx.r8.u64;
  const uint32_t lr = uint32_t(ctx.lr);
  __imp__sub_82A22190(ctx, base);
  if ((id == 57 || id == 58) && nhl_gmc32 && nhl_gmc32_offline) {
    static int logged = 0;
    if (logged++ < 16)
      REXLOG_INFO("[bagm32] Top Prospects state {} read (from {:08X}): {}", id, lr,
                  (ctx.r3.u32 & 0xFF) && uint32_t(out) ? int32_t(REX_LOAD_U32(uint32_t(out))) : -999);
  }
  if (id != 3 || !nhl_gmc32 || !nhl_gmc32_offline || !uint32_t(out) || !(ctx.r3.u32 & 0xFF)) return;
  if (REX_LOAD_U32(uint32_t(out)) != 0) return;
  const uint64_t found = ctx.r3.u64;
  ctx.r3.u64 = states;
  ctx.r4.u64 = 4;
  ctx.r5.u64 = out;
  ctx.r6.u64 = a;
  ctx.r7.u64 = b;
  ctx.r8.u64 = c;
  __imp__sub_82A22190(ctx, base);
  const bool vegas = (ctx.r3.u32 & 0xFF) && int32_t(REX_LOAD_U32(uint32_t(out))) == 31;
  REX_STORE_U32(uint32_t(out), vegas ? 0x80000000u : 0u);
  if (vegas) REXLOG_INFO("[bagm32] Vegas is the human team: its bit of the human teams' mask put back");
  ctx.r3.u64 = found;
}

// sub_82B218E0 makes a league's next season's calendar: the roster's calendar of every later season is loaded
// (28 bytes a game, home key +8, away +12), then each team is moved to its place by a map of the league's teams.
// A game of a team past the league's count keeps its key. The 32-team roster's calendar has Seattle and Vegas
// (places 30 / 31; in the AHL's, Coachella Valley and Henderson): in a league saved with 30 teams those keys are
// other clubs (30 / 31 the first AHL clubs, and a home team past the count is read as the All-Star game). Such
// a league plays the rest of the 2026-27 calendar, the 30 teams' games.
extern "C" uint32_t nhl_bagm32_calendar(uint8_t* base, uint32_t games, uint32_t count, int32_t first) {
  if (nhl_gmc32 || !nhl_gmc32_roster_ready() || !games) return count;
  uint32_t kept = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t g = games + i * 28;
    const int32_t home = int32_t(REX_LOAD_U32(g + 8)) - first, away = int32_t(REX_LOAD_U32(g + 12)) - first;
    if (home == 30 || home == 31 || away == 30 || away == 31) continue;
    if (kept != i)
      for (uint32_t w = 0; w < 28; w += 4) REX_STORE_U32(games + kept * 28 + w, REX_LOAD_U32(g + w));
    ++kept;
  }
  if (kept != count)
    REXLOG_INFO("[bagm32] a 30-team league's next calendar: {} of {} games kept (the 30 teams')", kept, count);
  return kept;
}

// A 32-team career's Top Prospects teams (gmc32_sites stage Z; documentation/game/bagm-32-teams.md "Top Prospects
// teams"). sub_82AF8E80 adds both (sub_82AF0618 each: a row of the career's team table 0xC7BCD146, in the league
// database sub_82A07D88 gives, +8; the team's key is the table's row count before it) and writes their keys to
// league states 57 / 58. The NHL / AHL group's set-up only marks them due; they are added when the league set-up
// (sub_82B4A540) has set up every group, the CHL's leagues last: keys 124 / 125, so the CHL clubs keep 64-123.
// Both keys have to stay below 126 (126 is the game's own, 127 the seven-bit field's "no team").
//
// The Prospects Game's fixture is made from states 57 / 58: sub_82B1EC20 adds it to the league's games,
// sub_82B1ED28 puts it in a season's calendar (sub_82B3B028, also when a league loads). Both read the states into
// stack words they never set, so a career without the teams got two stray keys (16 and 0 in the report's save:
// Anaheim and Montreal on the side select, then the crash at sub_82BD23F0+0x8D5). A 32-team career made before the
// fix has neither team: when it loads (sub_82B1B9D8, gmc32.cpp), and before either builder reads the states, the
// teams are added the same way.
namespace {
constexpr uint32_t kLeagueStates = 0x83BD7914;  // the league states object (sub_82AF8E80's r28)
bool g_prospects_due = false;

uint32_t CareerTeams(PPCContext& ctx, uint8_t* base) {
  rex::CallFrame call(ctx);
  call.ctx.r1.u32 -= 0x70;
  sub_82A07D88(call.ctx, base);
  const uint32_t league_db = call.ctx.r3.u32 ? REX_LOAD_U32(call.ctx.r3.u32 + 8) : 0;
  if (!league_db) return 0xFFFF;
  call.ctx.r3.u64 = league_db;
  call.ctx.r4.u64 = 0xC7BCD146u;
  sub_827B5D40(call.ctx, base);
  if (!call.ctx.r3.u32) return 0xFFFF;
  sub_827B90D8(call.ctx, base);
  return call.ctx.r3.u32 & 0xFFFF;
}

// Adds the two teams when the career has none (state 57 unset) and both keys fit.
void EnsureProspectTeams(PPCContext& ctx, uint8_t* base, const char* why) {
  if (!(nhl_gmc32 && nhl_gmc32_offline)) return;
  const uint32_t states = REX_LOAD_U32(kLeagueStates);
  if (!states) return;
  rex::CallFrame call(ctx);
  call.ctx.r1.u32 -= 0x80;
  const uint32_t out = call.ctx.r1.u32 + 0x60;
  REX_STORE_U32(out, 0xFFFFFFFFu);
  call.ctx.r3.u64 = states;
  call.ctx.r4.u64 = 57;
  call.ctx.r5.u64 = out;
  call.ctx.r6.u64 = call.ctx.r7.u64 = call.ctx.r8.u64 = 0;
  __imp__sub_82A22190(call.ctx, base);
  if (call.ctx.r3.u32 & 0xFF) return;  // the career has them
  const uint32_t teams = CareerTeams(call.ctx, base);
  if (teams + 2 > 126) {
    REXLOG_WARN("[bagm32] {}: {} teams, no keys left for the Top Prospects teams", why, teams);
    return;
  }
  REXLOG_INFO("[bagm32] {}: {} teams; Top Prospects teams added on keys {} / {}", why, teams, teams, teams + 1);
  call.ctx.r3.u64 = 0;  // sub_82AF8E80 does not read it
  sub_82AF8E80(call.ctx, base);
}
}  // namespace

extern "C" void nhl_bagm32_prospects_due() { g_prospects_due = true; }

extern "C" void nhl_bagm32_prospects_now(PPCContext& ctx, uint8_t* base) {
  if (!g_prospects_due) return;
  g_prospects_due = false;
  nhl::career::NewLeague(ctx, base);
  nhl::live::NewLeague();
  EnsureProspectTeams(ctx, base, "career set-up");
}

extern "C" void nhl_bagm32_prospects_loaded(PPCContext& ctx, uint8_t* base) {
  EnsureProspectTeams(ctx, base, "a saved career loaded (made before the fix)");
}

REX_EXTERN(__imp__sub_82B1EC20);
extern "C" REX_FUNC(sub_82B1EC20) {
  EnsureProspectTeams(ctx, base, "the Prospects Game's fixture (a career made before the fix)");
  __imp__sub_82B1EC20(ctx, base);
}

REX_EXTERN(__imp__sub_82B1ED28);
extern "C" REX_FUNC(sub_82B1ED28) {
  EnsureProspectTeams(ctx, base, "a season calendar's Prospects Game (a career made before the fix)");
  __imp__sub_82B1ED28(ctx, base);
}

// sub_82B3B528(r3 = a league's farm set-up, r4, r5 = kind, r6 = &count, ...) adds `count` players to a farm club:
// free agents first, then new players it makes one at a time. sub_82B3EDC0 works the count out from its NHL
// club's roster numbers; in a 32-team Be a CHL Pro career one of those came back unset (a WHL junior's career:
// counts of about 1.4 billion), and making that many players never ended ("Loading Be A Pro" for ever). A
// farm club never needs more than a roster: a count past 40 is taken as none.
REX_EXTERN(__imp__sub_82B3B528);
extern "C" REX_FUNC(sub_82B3B528) {
  const uint32_t count = ctx.r6.u32;
  if (count) {
    const int32_t n = int32_t(REX_LOAD_U32(count));
    if (n > 40) {
      static int logged = 0;
      if (logged++ < 20) REXLOG_WARN("[bagm32] a farm club was to get {} new players; none made", n);
      REX_STORE_U32(count, 0);
    }
  }
  __imp__sub_82B3B528(ctx, base);
}

// sub_82B94808(r3 = a league game's set-up, the team's block at r3+12) copies the team's players (list one: count
// +2272, ids +2072; list two: count +2476, ids +2276; room for 50 each) into 49 556-byte records on its stack, then
// hands them and the set-up's other team (r3+20) to sub_82A38538. With more than 49 players the copy ran up the
// stack: from the 51st it overwrote the set-up in sub_82B297D0's frame (r3+20 is record 50), so sub_82A38538
// read a "team" made of player data (crash reports 2026-11-13..20: sub_82A38538+0x14A, reads of guest 001C0D7D
// and other small addresses, while a league sims its day's games; teams past 40 players, see sub_82B55168 below).
// The copy takes the first 49; the counts are put back afterwards.
REX_EXTERN(__imp__sub_82B94808);
extern "C" REX_FUNC(sub_82B94808) {
  constexpr int32_t kRoom = 49;
  const uint32_t team = REX_LOAD_U32(ctx.r3.u32 + 12);
  int32_t n1 = 0, n2 = 0, c1 = 0, c2 = 0;
  bool clamped = false;
  if (team) {
    n1 = int32_t(REX_LOAD_U32(team + 2272));
    n2 = int32_t(REX_LOAD_U32(team + 2476));
    c1 = std::clamp(n1, 0, kRoom);
    c2 = std::clamp(n2, 0, kRoom - c1);
    if (c1 != n1 || c2 != n2) {
      clamped = true;
      static int logged = 0;
      if (logged++ < 20)
        REXLOG_WARN("[bagm32] a league game's team has {} + {} players; its game check takes the first {}", n1, n2,
                    kRoom);
      REX_STORE_U32(team + 2272, uint32_t(c1));
      REX_STORE_U32(team + 2476, uint32_t(c2));
    }
  }
  __imp__sub_82B94808(ctx, base);
  if (clamped) {
    // Put the real counts back unless the game changed them meanwhile.
    if (int32_t(REX_LOAD_U32(team + 2272)) == c1) REX_STORE_U32(team + 2272, uint32_t(n1));
    if (int32_t(REX_LOAD_U32(team + 2476)) == c2) REX_STORE_U32(team + 2476, uint32_t(n2));
  }
}

// sub_82B55168(r3 = a team being set up for a game; the team's block at r3+12) sorts the team's players into the
// lists a game is played with: a 76-byte record per player at +3756, skaters at +6796, goalies at +9836, and
// pointers / 71-byte records before them, each with room for 40 players. The count (a signed byte at +21) is
// what sub_82A24D20 / sub_82A34610 read from the league for the team, with no limit. A Be a CHL Pro career in a
// 32-team league had a team past 40 after its Entry Draft, and every load of the league (autosaves too) wrote
// past the block and crashed. The lists keep the first 40.
REX_EXTERN(__imp__sub_82B55168);
extern "C" REX_FUNC(sub_82B55168) {
  constexpr int8_t kRoom = 40;
  const uint32_t team = REX_LOAD_U32(ctx.r3.u32 + 12);
  if (team) {
    const int8_t n = int8_t(REX_LOAD_U8(team + 21));
    if (n > kRoom) {
      static int logged = 0;
      if (logged++ < 20)
        REXLOG_WARN("[bagm32] team {} has {} players; its game lists keep the first {}", REX_LOAD_U32(ctx.r3.u32),
                    n, kRoom);
      REX_STORE_U8(team + 21, uint8_t(kRoom));
    }
  }
  __imp__sub_82B55168(ctx, base);
}

// A new league's free-agent pass (sub_82B40530) takes the roster's free-agent list (sub_82BEB5C8: the QEoV
// rows, a roster link each) and adds each player the clubs' set-ups did not, his NHL rights cleared and made a
// free agent (sub_82BEEAE0). A roster player with an NHL team's rights and no club (an unsigned prospect at a
// school, a signed player left off the rosters) is in neither, so the league had no such player (2026-27
// roster: 100), and one in the free-agent list lost his rights (9). While the pass reads the list, those
// players are added after its rows, by a link of theirs; the pass skips any already in the league. A player
// with an NHL team's rights keeps them and is not made a free agent: in the league he is on no club, with his
// team's rights and his contract (as GM Connected's template has them, tools/content/gmc_template32.py).
//   the roster's players: *0x83BD7188, records of 556 bytes at +8, a slot per player id at +16 (club +102,
//     rights +123); the links: *0x83BDC05C, 8 bytes a link (the player id in the first word), *0x83BDC060 of
//     them (sub_82B1A0D0 reads them, sub_82B1D698 turns a link into a player id).
namespace {
constexpr uint32_t kRosterPlayers = 0x83BD7188, kLinks = 0x83BDC05C, kLinkCount = 0x83BDC060;
constexpr uint32_t kRecord = 556, kClub = 102, kRights = 123, kIds = 32768;
int g_prospect_scope = 0;
uint32_t g_prospect_rows = 0;
std::vector<uint16_t> g_prospects;  // links
}  // namespace

extern "C" void nhl_league_prospects_scope(int on) { g_prospect_scope = on; }

extern "C" uint32_t nhl_league_prospects(uint8_t* base, uint32_t rows) {
  g_prospects.clear();
  g_prospect_rows = rows;
  if (!g_prospect_scope) return rows;
  const uint32_t players = REX_LOAD_U32(kRosterPlayers), links = REX_LOAD_U32(kLinks);
  const uint32_t link_count = std::min<uint32_t>(REX_LOAD_U32(kLinkCount), 0x10000);
  if (!players || !links || !link_count) return rows;
  const uint32_t records = REX_LOAD_U32(players + 8), slots = REX_LOAD_U32(players + 16);
  if (!records || !slots) return rows;
  std::vector<int32_t> link_of(kIds, -1);
  for (uint32_t l = link_count; l-- > 0;) {
    const uint32_t id = REX_LOAD_U32(links + l * 8) & 0xFFFF;
    if (id < kIds) link_of[id] = int32_t(l);  // the player's first link
  }
  const int teams = GMC32(30, 32);
  uint32_t no_link = 0;
  for (uint32_t id = 0; id < kIds; ++id) {
    const int16_t slot = int16_t(REX_LOAD_U16(slots + id * 2));
    if (slot < 0) continue;
    const uint32_t rec = records + uint32_t(slot) * kRecord;
    const int8_t rights = int8_t(REX_LOAD_U8(rec + kRights));
    if (int16_t(REX_LOAD_U16(rec + kClub)) != -1 || rights < 0 || rights >= teams) continue;
    if (link_of[id] < 0) {
      ++no_link;
      continue;
    }
    g_prospects.push_back(uint16_t(link_of[id]));
  }
  REXLOG_INFO("[bagm32] new league: {} free-agent rows, {} roster players with NHL rights and no club added "
              "({} without a link left out)", rows, g_prospects.size(), no_link);
  return rows + uint32_t(g_prospects.size());
}

extern "C" uint32_t nhl_league_prospect_row(uint32_t i) { return i < g_prospect_rows ? i : 0; }

extern "C" uint32_t nhl_league_prospect_id(uint32_t i, uint32_t id) {
  if (i < g_prospect_rows || i - g_prospect_rows >= g_prospects.size()) return id;
  return g_prospects[i - g_prospect_rows];
}

extern "C" int nhl_league_keeps_rights(uint8_t rights) {
  return int8_t(rights) >= 0 && int8_t(rights) < GMC32(30, 32);
}

// A career's tracker (*0x83BDC7B8, block pointer at +4) saves one block of 0x30000 + 11416 bytes with five arrays of 30
// bytes, a byte per NHL team, packed against other fields. Seattle's and Vegas's bytes are in the block's tail: the
// game's last field is the byte at +11398, and nothing reads or writes +11399..+11415 (every function that forms an
// address in the block was listed). The block is cleared when it is made (sub_82B8D6B0) and saved and loaded whole
// (sub_82BE94F0, sub_82BE9C58, sub_82BE9548), so the tail is 0 in every career saved before this.
//
// What can go wrong, and what is done about it:
// - A career saved before this: no mark in the tail. The two clubs get their bytes on first use: no playoff round, no
//   cup, and the interest of a club on nobody's list (level 2 and the middle of its range; 0 would mean the most
//   interested of all). The player's own club gets the -1 the game gives it.
// - A second new career on the same block: sub_82B9DEE8 clears the tail before it fills the arrays.
// - A 30-team career: nhl_gmc32 is 0, so the tail is neither read nor written and the save is the same as before.
// - A farm or junior club (keys 32 and up): the arrays never had a byte for it; a store is left out.
// - An older build loads the career: it does not look at the tail and saves it as it is.
namespace {
constexpr uint32_t kTracker = 0x83BDC7B8;
constexpr uint32_t kTail = 0x30000 + 11400;
constexpr uint16_t kTailMark = 0x3332;
constexpr uint32_t kTrackBest = 9744, kTrackCups = 11329, kTrackInterest = 11073, kTrackBestLevel = 11103,
                   kTrackLevel = 11133;
constexpr uint32_t kInterestTable = 16 + 4913;  // from the tracker: sub_82B81E58's table
constexpr uint8_t kNoListLevel = 2;             // its level for a club on nobody's list

uint32_t TrackTail(uint32_t field) {
  switch (field) {
    case kTrackBest: return kTail + 2;
    case kTrackCups: return kTail + 4;
    case kTrackInterest: return kTail + 6;
    case kTrackBestLevel: return kTail + 8;
    case kTrackLevel: return kTail + 10;
    default: return 0;
  }
}
}  // namespace

extern "C" void nhl_bagm32_track_reset(uint8_t* base, uint32_t block) {
  for (uint32_t i = 0; i < 12; ++i) REX_STORE_U8(block + kTail + i, 0);
}

extern "C" uint32_t nhl_bagm32_track(uint8_t* base, uint32_t block, uint32_t field, uint32_t team, int store) {
  const uint32_t tail = nhl_gmc32 && team >= 30 && team < 32 ? TrackTail(field) : 0;
  if (!tail) return store && nhl_gmc32 && team >= 30 ? 0 : block + 0x30000 + field + team;
  if (REX_LOAD_U16(block + kTail) != kTailMark) {
    nhl_bagm32_track_reset(base, block);
    REX_STORE_U16(block + kTail, kTailMark);
    const uint32_t tracker = REX_LOAD_U32(kTracker);
    int interest = 0;
    if (tracker && REX_LOAD_U32(tracker + 4) == block) {
      const uint32_t range = tracker + kInterestTable + 310 + kNoListLevel * 2;
      interest = (int8_t(REX_LOAD_U8(range)) + int8_t(REX_LOAD_U8(range + 1))) / 2;
    }
    const uint32_t own = REX_LOAD_U8(block + 5);
    for (uint32_t i = 0; i < 2; ++i) {
      const bool mine = own == 30 + i;
      REX_STORE_U8(block + TrackTail(kTrackInterest) + i, uint8_t(mine ? -1 : interest));
      REX_STORE_U8(block + TrackTail(kTrackBestLevel) + i, uint8_t(mine ? -1 : kNoListLevel));
      REX_STORE_U8(block + TrackTail(kTrackLevel) + i, uint8_t(mine ? -1 : kNoListLevel));
    }
    REXLOG_INFO("[bagm32] career: Seattle's and Vegas's bytes set (own club {}, interest {})", own, interest);
  }
  return block + tail + (team - 30);
}
