// Current NHL regular-season overtime: 5 minutes of 3 on 3, then the shootout.
// A penalty does not take a skater off the 3: the other team adds one (4 on 3,
// 5 on 3 with a second); a penalty that ends puts its player back (4 on 4, ...)
// until the next stoppage, which brings the teams back to 3 on 3 plus whatever
// advantage the penalties still give.
//
// The game plays the 2014-15 rule, 4 on 4. How it does it (traced with NHL_WATCH,
// shared/diagnostics/dev_watch.cpp, on the skaters-on-ice counts):
//   game state 0x83C87508: +444/+448 skaters on ice per team (sub_83381AE8 get,
//   sub_83381B00 set); +432 an overtime phase the callers below test (2 as it
//   starts, 3 once under way)
//   sub_83311140(team)  a penalty: one skater fewer, never below 3 (a further one waits)
//   sub_8330BEA0(team)  a penalty over: one skater more, at most 5
//   sub_8331B508()      the overtime strength, at its start and at stoppages in
//                       overtime: 5 on 5 -> 4 on 4, 5 on 4 -> 4 on 3. Only the 4 on 4
//                       tie breaks call it ("5 Min then Shootout", the NHL's, and
//                       single OT 4 on 4)
//   sub_83311BA8 / sub_8331E470  back to 5 on 5 (reset, a new game)
// sub_8331B508 sets the 3 on 3 strength instead, and from then until the next reset
// a penalty at 3 skaters gives the other team a skater. 5 on 5 overtime (the
// playoffs' continuous overtime, single OT 5 on 5) never calls it: unchanged.
//
// EASHL 3 on 3 (a lobby session made with Skaters 3) plays every penalty the other way: the
// penalized team plays a skater short (3 on 2, 3 on 1, 3 on 0), so no CPU skater joins the ice;
// see SetBoxStrength below.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/diagnostics/probe.h"
#include "online/client/network/online.h"
#include "online/client/netplay/sim_pass.h"
#include "online/client/match/match_rules.h"
#include "online/client/match/team_play_lines.h"
#include "shared/gameplay/arcade_threes.h"
#include "shared/gameplay/skater_state.h"
#include "offline/threes/lineup.h"
#include "offline/pwhl/pwhl.h"

using nhl::skaters::kPenaltyBox;
using nhl::skaters::Penalty;
using nhl::skaters::Trace;
using nhl::team_play::TeamPlayLines;

namespace {

bool g_three_on_three = false;  // overtime is being played the NHL's way

int Skaters(PPCContext& ctx, uint8_t* base, int team) {
  ctx.r3.u64 = uint64_t(team);
  sub_83381AE8(ctx, base);
  return int(ctx.r3.s32);
}

void SetSkaters(PPCContext& ctx, uint8_t* base, int team, int count) {
  ctx.r3.u64 = uint64_t(team);
  ctx.r4.u64 = uint64_t(count);
  sub_83381B00(ctx, base);
}

// EASHL 3 on 3's penalties (online/client/match/three_on_three.cpp, a lobby session made with Skaters 3).
// No CPU joins the ice: a team plays its 3 skaters minus the ones in the penalty box (3 on 2,
// 3 on 1, 3 on 0, 2 on 2, ...), and a skater comes back as each penalty ends. A further
// penalty when a team has none left waits until one of its penalties ends, as the game's own
// stacked penalties do.
//
constexpr int kTeamSkaters = 3;

// The players on the ice now, per team by position (the game state + 216, 6 a team: 0 G, 1 LD, 2 RD,
// 3 LW, 4 C, 5 RW, as a line's slots; 0 none). sub_833FF810 puts a player back from the box in the
// first empty one. The trace and InBox read it.
uint32_t OnIce(uint8_t* base, int team, int position) {
  return REX_LOAD_U32(0x83C87508 + 216 + 4 * uint32_t(team * 6 + position));
}

// Penalties a team serves now that take a skater off.
int Serving(uint8_t* base, int team) {
  int n = 0;
  for (int slot = 0; slot < 20; ++slot) {
    const uint32_t p = Penalty(team, slot);
    if (REX_LOAD_U8(p + 2) && REX_LOAD_U8(p + 1) && !REX_LOAD_U8(p + 3)) ++n;
  }
  return n;
}

bool WholeGame() { return nhl::online::ThreeOnThree(); }

// The team's lines again from its roster, trimmed to its strength (sub_833D9E00 -> sub_833CC3E0
// below), so the next faceoff or line change puts on the skaters it has now.
void RebuildLines(PPCContext& ctx, uint8_t* base, int team) {
  const PPCContext saved = ctx;
  ctx.r3.u64 = uint64_t(team);
  sub_833D9E00(ctx, base);
  ctx = saved;
}

// The strength the box gives: 3 minus the penalties served, never below none. Set at every
// faceoff and line change and whenever the game would set its own (a new period's 5 on 5,
// overtime's strength), so nothing else can leave a CPU skater on.
bool g_releasing = false;  // inside sub_8330BEA0: the box still holds the penalty that ended

void SetBoxStrength(PPCContext& ctx, uint8_t* base, const char* why) {
  if (g_releasing) return;
  int now[2], want[2];
  for (int t = 0; t < 2; ++t) {
    now[t] = Skaters(ctx, base, t);
    want[t] = std::clamp(kTeamSkaters - Serving(base, t), 0, kTeamSkaters);
  }
  if (now[0] == want[0] && now[1] == want[1]) return;
  static int logged = 0;
  if ((now[0] <= kTeamSkaters && now[1] <= kTeamSkaters) || logged++ < 8)
    REXLOG_INFO("[3v3] {}: {} on {} -> {} on {}", why, now[0], now[1], want[0], want[1]);
  for (int t = 0; t < 2; ++t) SetSkaters(ctx, base, t, want[t]);
  for (int t = 0; t < 2; ++t)
    if (now[t] != want[t]) RebuildLines(ctx, base, t);
}

}  // namespace

// The overtime strength: 3 on 3, and the team with fewer players in the penalty
// box gets the difference on top (at most 5).
extern "C" REX_FUNC(sub_8331B508) {
  if (WholeGame()) {
    SetBoxStrength(ctx, base, "overtime");
    return;
  }
  const int home = Skaters(ctx, base, 0), away = Skaters(ctx, base, 1);
  const int edge = home - away;  // the power play's size, as the counts show it now
  const int new_home = edge > 0 ? std::min(3 + edge, 5) : 3;
  const int new_away = edge < 0 ? std::min(3 - edge, 5) : 3;
  if (!g_three_on_three || new_home != home || new_away != away)
    REXLOG_INFO("[overtime] {} on {} -> {} on {}", home, away, new_home, new_away);
  const bool starting = !g_three_on_three;
  g_three_on_three = true;
  SetSkaters(ctx, base, 0, new_home);
  SetSkaters(ctx, base, 1, new_away);
  // Test: NHL_OT_TEST_PENALTY=1 starts overtime as if the away team took a penalty.
  static const bool test_penalty = std::getenv("NHL_OT_TEST_PENALTY") != nullptr;
  if (starting && test_penalty) {
    ctx.r3.u64 = 1;
    sub_83311140(ctx, base);
  }
}

// A penalty in 3 on 3 overtime: a team that has the extra skater loses it; a team at
// 3 stays at 3 and the other team adds one (up to 5; beyond that the game's own
// rule, a penalty that waits for another to end).
REX_EXTERN(__imp__sub_83311140);
extern "C" REX_FUNC(sub_83311140) {
  const int team = ctx.r3.s32;
  if (WholeGame() && (team == 0 || team == 1)) {
    // EASHL 3 on 3: the penalized team plays a skater short; with none left the penalty is
    // stacked (the latest one: the most time to serve) and starts when another one ends.
    const int mine = std::min(Skaters(ctx, base, team), kTeamSkaters);
    if (mine > 0) {
      SetSkaters(ctx, base, team, mine - 1);
    } else {
      int latest = -1;
      uint32_t most = 0;
      for (int slot = 0; slot < 20; ++slot) {
        const uint32_t p = Penalty(team, slot);
        if (!REX_LOAD_U8(p + 2) || !REX_LOAD_U8(p + 1) || REX_LOAD_U8(p + 3)) continue;
        const uint32_t left = REX_LOAD_U32(p + 4);
        if (latest < 0 || left >= most) latest = slot, most = left;
      }
      if (latest >= 0) {
        const uint32_t stacked = kPenaltyBox + 2171 + uint32_t(team);
        const uint8_t place = uint8_t(REX_LOAD_U8(stacked) + 1);
        REX_STORE_U8(stacked, place);
        REX_STORE_U8(Penalty(team, latest) + 3, place);
      }
      SetSkaters(ctx, base, team, 0);
    }
    REXLOG_INFO("[3v3] penalty (team {}): {} on {}, {} stacked", team, Skaters(ctx, base, 0),
                Skaters(ctx, base, 1), int(REX_LOAD_U8(kPenaltyBox + 2171 + uint32_t(team))));
    RebuildLines(ctx, base, team);
    return;
  }
  if (!g_three_on_three || (team != 0 && team != 1))
    return __imp__sub_83311140(ctx, base);
  const int mine = Skaters(ctx, base, team), theirs = Skaters(ctx, base, 1 - team);
  if (mine > 3) {
    SetSkaters(ctx, base, team, mine - 1);
  } else if (theirs < 5) {
    SetSkaters(ctx, base, 1 - team, theirs + 1);
  } else {
    ctx.r3.u64 = uint64_t(team);
    return __imp__sub_83311140(ctx, base);
  }
  REXLOG_INFO("[overtime] penalty: {} on {}", Skaters(ctx, base, 0), Skaters(ctx, base, 1));
}

// A penalty over (sub_8330BEA0, the box's clock or a power-play goal): its skater comes back.
// In EASHL 3 on 3 never past 3.
REX_EXTERN(__imp__sub_8330BEA0);
extern "C" REX_FUNC(sub_8330BEA0) {
  const int team = ctx.r3.s32;
  if (!WholeGame() || (team != 0 && team != 1)) return __imp__sub_8330BEA0(ctx, base);
  const int now = Skaters(ctx, base, team);
  const int back = std::min(now + 1, kTeamSkaters);
  SetSkaters(ctx, base, team, back);
  REXLOG_INFO("[3v3] penalty over (team {}): {} on {}", team, Skaters(ctx, base, 0), Skaters(ctx, base, 1));
  // A power-play goal (sub_8331AB60) clears the penalty after this: the box would still count it.
  g_releasing = true;
  if (back != now) RebuildLines(ctx, base, team);
  g_releasing = false;
}

// The box clock (sub_8331A180) holds the local pro in the box after his time has run out. Each tick
// it asks sub_834DCC90(&hold_any): 1 = the pro (sub_834DC8A8: game state +460, the local user's player
// (inferred), so each copy has its own) has a penalty in the box, not stacked, with at most 1 tick left, and
// sub_8335ED20(n) says "too soon". That check returns 0 ("go") only when the elapsed game time
// (sub_83475E08) is at least a tick the presentation recorded (object *0x83B6DCC0, vf+80) plus a
// tunable n (u32 at 0x83CB7BE8 + 40). While it answers 1 an expired penalty stays at time 0, unserved.
// If that recorded tick is ahead of the game clock, the wait never ends: in EASHL 3 on 3 a human C
// sat out the rest of the game, his team stayed 3 on 2 and nobody took its faceoffs (a public lobby
// session, 2026-11-14). Because the hold depends on the local pro, copies also disagree about when
// the penalty ends. In EASHL 3 on 3 there is no hold: a human's penalty ends when its time runs out,
// as a CPU's does, on every copy alike.
REX_EXTERN(__imp__sub_834DCC90);
extern "C" REX_FUNC(sub_834DCC90) {
  if (!WholeGame()) return __imp__sub_834DCC90(ctx, base);
  if (const uint32_t hold_any = ctx.r3.u32) REX_STORE_U8(hold_any, 0);
  ctx.r3.u64 = 0;
}

// "The team is down to 3" (sub_83384D08, asked only when a penalty goes in the box: then the
// game stacks it, or in its 4 on 4 overtime gives the other team a skater). In EASHL 3 on 3 a
// penalty always reaches sub_83311140 above, which decides.
REX_EXTERN(__imp__sub_83384D08);
extern "C" REX_FUNC(sub_83384D08) {
  if (!WholeGame()) return __imp__sub_83384D08(ctx, base);
  ctx.r3.u64 = 0;
}

// A penalty goes in the box through sub_83322870(team, roster slot, counts toward the strength,
// time, ...): sub_83324440 calls it with the game-clock seconds, 120 a minor, 300 a major, 600 a
// misconduct, 99999 a game misconduct (an ejection, served the whole game). In EASHL 3 on 3 every
// timed penalty is 1 minute; an ejection stays one.
// Test: NHL_3V3_TEST_SECONDS=<n> makes them n seconds, so penalties called at stoppages minutes apart
// overlap (2 on 2, 2 on 1, 1 on 0 ...).
REX_EXTERN(pwhl_sub_83322870);  // the game's, with the PWHL No Escape change (offline/pwhl/pwhl_patched.gen.cpp)
extern "C" REX_FUNC(sub_83322870) {
  static const int seconds = [] {
    const char* e = std::getenv("NHL_3V3_TEST_SECONDS");
    return e ? std::atoi(e) : 60;
  }();
  if (WholeGame() && ctx.r6.s32 > 60 && ctx.r6.s32 <= 600) {
    REXLOG_INFO("[3v3] penalty on team {} roster slot {}: {} s -> {} s", ctx.r3.s32, ctx.r4.s32, ctx.r6.s32, seconds);
    ctx.r6.u64 = uint64_t(seconds);
  }
  pwhl_sub_83322870(ctx, base);
}

// Who is on the ice. At a faceoff or line change the game puts out the line sub_833C25B8 picks
// (above: in EASHL 3 on 3 always an even-strength line). It rebuilds each team's lines from its roster when the strength changes
// (sub_833D9E00: per line 7 slots, 0 the goalie, 1 and 2 the defence pair LD, RD, 3 to 5 the
// forwards LW, C, RW; sub_833B8EE0 reads a slot's player, sub_833B8D30 sets it, -1 none) and then
// trims a line to the strength (sub_833CC3E0): at 4 it drops a forward, at 3 two (LD, RD and its
// best forward), at any other count nothing, so 2 on 3 played a full line less the boxed player and
// a bench player went on for him. In EASHL 3 on 3 the line is the team's 3 positions, C, LD and the
// wing a human holds (the lineup, game data +0x68 + 4 team: 6 entries of 48 bytes C, RW, LW, RD, LD,
// G, 0xFFFFFFFF none), less the ones in the box; every other slot is empty, so no CPU fills in.
// Test: NHL_3V3_TRACE=1 logs each line it sets.
namespace {

// The global player (team * 20 + roster index) sits in the box. A power-play goal (sub_8331AB60) puts its
// player back on the ice (sub_833FF810) and calls the release (sub_8330BEA0, which rebuilds the lines)
// before it empties his box entry: during the release a boxed player already back on the ice is out.
// Counted in, he was left off every stored line and a CPU (or nobody) kept his place until the strength
// next changed, while he stood wherever he was at the next faceoffs.
bool InBox(uint8_t* base, int team, int player) {
  if (player < 0 || player >= 40) return false;
  const uint32_t p = REX_LOAD_U32(0x83C1D278 + uint32_t(player) * 4);
  const uint32_t entry = p ? Penalty(team, int8_t(REX_LOAD_U8(p + 57)) % 20) : 0;
  if (!entry || !REX_LOAD_U8(entry + 2)) return false;
  // The box clock's release (an expired penalty, time left 0) also comes before the entry clears,
  // and before he is back on the ice: counted in, a human whose penalty ran out was left off every
  // line (a human RD sat while the CPU LD played; his team lined up a skater short).
  if (g_releasing && REX_LOAD_U32(entry + 4) == 0) return false;
  if (g_releasing)
    for (int position = 1; position < 6; ++position)
      if (OnIce(base, team, position) == p) return false;
  return true;
}

// Which of a line's skater slots (1 LD, 2 RD, 3 LW, 4 C, 5 RW) play in EASHL 3 on 3, at most the
// team's strength: first the positions humans play, then C, a D and a wing (the ones humans play,
// else LD and LW), the other D, the other wing. A slot whose player is in the box is skipped, and a
// human's position while that human is in the box counts as a CPU's, after the team's other humans,
// so they stay on (3 on 2 with the two of them, never a CPU in their place).
// A human's position comes from the roster player the lineup holds them to (+0x28, the team's
// roster index; the first line: LW 0, C 1, RW 2, LD 12, RD 13), else from their lineup entry. With
// OTP Club Rules on the game's own lobby exchange leaves humans in join-order entries (a LW in
// the RW entry) and holds them to their player, so the entry alone named the wrong wing: the
// human LW's slot was dropped from every line and a penalty benched him for the CPU RW.
void KeepSlots(PPCContext& ctx, uint8_t* base, int team, const int (&players)[6], bool (&keep)[6]) {
  auto boxed = [&](int player) { return InBox(base, team, player); };
  constexpr int kEntrySlot[5] = {4, 5, 3, 2, 1};  // lineup entries C, RW, LW, RD, LD
  const uint32_t gd = REX_LOAD_U32(0x83BFE99C);
  const uint32_t lineup = gd ? REX_LOAD_U32(gd + 0x68 + 4 * uint32_t(team)) : 0;
  bool human[6] = {}, human_boxed[6] = {};
  int human_player[6] = {-1, -1, -1, -1, -1, -1};  // by position: the player its human is held to
  for (uint32_t entry = 0; lineup && entry < 5; ++entry) {
    const uint32_t at = lineup + 48 * entry;
    if (REX_LOAD_U32(at) == 0xFFFFFFFFu) continue;
    const int held = int32_t(REX_LOAD_U32(at + 0x28));
    int slot = kEntrySlot[entry];
    if (held >= 0 && held < 20) {
      const int player = team * 20 + held;
      // The first line's player for each position, else wherever this line has them.
      int found = held == 0 ? 3 : held == 1 ? 4 : held == 2 ? 5 : held == 12 ? 1 : held == 13 ? 2 : 0;
      // A stored line already trimmed may have him at C (CenterFrom, his own slot emptied): that slot
      // is his there, or the trim dropped him and the team lined up a skater short with nobody at C.
      if (found && players[found] < 0)
        for (int s = 1; s <= 5; ++s)
          if (players[s] == player) found = s;
      for (int s = 1; s <= 5 && !found; ++s)
        if (players[s] == player) found = s;
      if (!found) continue;  // a goalie or a player off this line
      slot = found;
      human_player[slot] = player;
      if (boxed(player)) human_boxed[slot] = true;
    }
    human[slot] = true;
  }
  // A human's player in another position's slot (the game's 4th line has the first-line C at LD).
  auto elsewhere = [&](int slot) {
    for (int s = 1; s <= 5; ++s)
      if (s != slot && human_player[s] >= 0 && players[slot] == human_player[s]) return true;
    return false;
  };
  const bool right_wing = human[5] && !human[3], right_d = human[2] && !human[1];
  const int order[5] = {4, right_d ? 2 : 1, right_wing ? 5 : 3, right_d ? 1 : 2, right_wing ? 3 : 5};
  const int strength = std::clamp(Skaters(ctx, base, team), 0, kTeamSkaters);
  for (bool& k : keep) k = false;
  int kept = 0;
  auto take = [&](int slot) {
    if (kept < strength && !keep[slot] && players[slot] >= 0 && !boxed(players[slot]) && !elsewhere(slot))
      keep[slot] = true, ++kept;
  };
  // A boxed human's position is an ordinary slot, after every other human's: barred outright, the
  // trimmed line lost the CPU that CenterFrom had put at C for a boxed human C, and his team lined
  // up a skater short with nobody at C.
  for (int slot = 1; slot <= 5; ++slot)
    if (human[slot] && !human_boxed[slot]) take(slot);
  for (const int slot : order)
    if (!human[slot] || human_boxed[slot]) take(slot);
}

// The kept slot whose player plays C when C is not kept, else 0: a wing, else LD, else RD.
int CenterFrom(const bool (&keep)[6]) {
  if (keep[4]) return 0;
  for (const int slot : {3, 5, 1, 2})
    if (keep[slot]) return slot;
  return 0;
}

}  // namespace

REX_EXTERN(__imp__sub_833CCE18);

namespace {

// Once per change of a line: the game asks for its lines many times a second, which rotated the
// rig's logs away from their first-faceoff lineup lines.
void TraceLine(const char* what, int team, int line, int strength, const int (&p)[6], const bool (&k)[6]) {
  const std::string text = fmt::format("strength {}: LD {}{} RD {}{} LW {}{} C {}{} RW {}{}", strength, p[1],
                                       k[1] ? "" : "-", p[2], k[2] ? "" : "-", p[3], k[3] ? "" : "-", p[4],
                                       k[4] ? "" : "-", p[5], k[5] ? "" : "-");
  static std::string last[2][2][4];  // unit / stored, team, line
  if (line < 0 || line > 3 || (team != 0 && team != 1)) return;
  std::string& seen = last[what[0] == 's'][team][line];
  if (text == seen) return;
  seen = text;
  REXLOG_INFO("[3v3] {} team {} line {} {}", what, team, line, text);
}

// 5 on 5 Team Play (Club Rules on): the game's lineup line (sub_833FAE30, below) puts the humans on
// first, but from the lobby's list, which a mid-match joiner is not in, and its penalty kill units
// have no right wing. A joiner outside them watched from the bench until the penalty ended, whistles
// included, while a CPU skater played (player report and run u3, 2026-12-20: a human RW behind CPU
// forwards 0 and 4 for a 4:00 penalty). So a human who is not in the box takes a CPU's slot: his own,
// else one at his end of the rink (a wing before C), else any. `players` by slot (1 LD, 2 RD, 3 LW,
// 4 C, 5 RW; -1 none).
bool HumansFirst(PPCContext& ctx, uint8_t* base, int team, int (&players)[6]) {
  constexpr int kEntrySlot[5] = {4, 5, 3, 2, 1};  // lineup entries C, RW, LW, RD, LD
  if (WholeGame() || g_three_on_three || nhl::online::LobbySessionClubRules() != 1) return false;
  const uint32_t gd = REX_LOAD_U32(0x83BFE99C);
  const uint32_t lineup = gd ? REX_LOAD_U32(gd + 0x68 + 4 * uint32_t(team)) : 0;
  int held[5] = {-1, -1, -1, -1, -1};
  for (uint32_t entry = 0; lineup && entry < 5; ++entry) {
    if (REX_LOAD_U32(lineup + 48 * entry) == 0xFFFFFFFFu) continue;
    const int roster = int32_t(REX_LOAD_U32(lineup + 48 * entry + 0x28));
    if (roster >= 0 && roster < 18 && !InBox(base, team, team * 20 + roster)) held[entry] = team * 20 + roster;
  }
  bool changed = false;
  for (int entry = 0; entry < 5; ++entry) {
    if (held[entry] < 0 || std::find(players + 1, players + 6, held[entry]) != players + 6) continue;
    const int own = kEntrySlot[entry];
    const int forward[6] = {own, 3, 5, 4, 1, 2}, defence[6] = {own, 1, 2, 3, 5, 4};
    for (const int slot : own <= 2 ? defence : forward)
      if (players[slot] >= 0 && std::find(held, held + 5, players[slot]) == held + 5) {
        players[slot] = held[entry];
        changed = true;
        break;
      }
  }
  return changed;
}

}  // namespace

// The lines again for a team short a skater, once a human took a position mid-match (midjoin.cpp Give).
void LinesForNewHuman(PPCContext& ctx, uint8_t* base, int team) {
  if (WholeGame() || nhl::online::LobbySessionClubRules() != 1 || Skaters(ctx, base, team) >= 5) return;
  RebuildLines(ctx, base, team);
}

// The player for a line's slot (sub_833CCE18(team, line, slot, flag), from the roster's lines by the
// unit sub_833C25B8 picks): what a faceoff and a line change put on the ice, and what the stored
// lines are built from. In EASHL 3 on 3 a slot outside KeepSlots is empty (-1).
extern "C" REX_FUNC(sub_833CCE18) {
  const int team = ctx.r3.s32, line = ctx.r4.s32, slot = ctx.r5.s32;
  if ((team != 0 && team != 1) || slot < 1 || slot > 5) return __imp__sub_833CCE18(ctx, base);
  if (nhl::threes::Active()) {
    const int player = nhl::threes::Skater(base, team, slot);
    ctx.r3.u64 = uint64_t(int64_t(player < 0 ? -1 : player + team * 20));
    return;
  }
  if (!WholeGame() && (nhl::online::LobbySessionClubRules() != 1 || Skaters(ctx, base, team) >= 5))
    return __imp__sub_833CCE18(ctx, base);
  const PPCContext saved = ctx;
  int players[6] = {-1, -1, -1, -1, -1, -1};
  for (int s = 1; s <= 5; ++s) {
    ctx = saved;
    ctx.r5.u64 = uint64_t(s);
    __imp__sub_833CCE18(ctx, base);
    players[s] = ctx.r3.s32;
  }
  if (!WholeGame()) {
    ctx = saved;
    HumansFirst(ctx, base, team, players);
    ctx = saved;
    ctx.r3.u64 = uint64_t(int64_t(players[slot]));
    return;
  }
  bool keep[6];
  KeepSlots(ctx, base, team, players, keep);
  ctx = saved;
  if (Trace() && slot == 1) TraceLine("unit", team, line, std::clamp(Skaters(ctx, base, team), 0, 3), players, keep);
  // With C not kept (only below 3 skaters, where the game trims nothing: the stored line is this) the
  // CenterFrom skater plays C, so someone takes the faceoff. The strength changes back only through a
  // rebuild, which reads the roster's lines again.
  if (const int from = CenterFrom(keep)) {
    // Once per change: the game asks for every slot of every line many times a second.
    static std::string last[2][4];
    const std::string text = fmt::format("{} plays C (from slot {})", players[from], from);
    if (slot == 1 && line >= 0 && line < 4 && text != last[team][line]) {
      REXLOG_INFO("[3v3] team {} line {}: C off, {}", team, line, text);
      last[team][line] = text;
    }
    players[4] = players[from], keep[4] = true;
    keep[from] = false;
  }
  ctx.r3.u64 = uint64_t(int64_t(keep[slot] ? players[slot] : -1));
}

// The stored lines (sub_833D9E00 builds them, then sub_833CC3E0 trims a line to the strength: at 4
// it drops a forward, at 3 two, at any other count nothing). In EASHL 3 on 3 the same KeepSlots.
REX_EXTERN(__imp__sub_833CC3E0);
extern "C" REX_FUNC(sub_833CC3E0) {
  const int team = ctx.r3.s32, line = ctx.r4.s32;
  if (team != 0 && team != 1) return __imp__sub_833CC3E0(ctx, base);
  const PPCContext saved = ctx;
  int players[6] = {-1, -1, -1, -1, -1, -1};
  auto read = [&] {
    for (int s = 1; s <= 5; ++s) {
      ctx.r3.u64 = uint64_t(team);
      ctx.r4.u64 = uint64_t(int64_t(line));
      ctx.r5.u64 = uint64_t(s);
      sub_833B8EE0(ctx, base);
      players[s] = ctx.r3.s32;
    }
  };
  if (!WholeGame()) {
    __imp__sub_833CC3E0(ctx, base);
    ctx = saved;
    if (nhl::online::LobbySessionClubRules() != 1 || Skaters(ctx, base, team) >= 5) return;
    read();
    int before[6];
    std::copy(players, players + 6, before);
    if (HumansFirst(ctx, base, team, players))
      for (int s = 1; s <= 5; ++s) {
        if (players[s] == before[s]) continue;
        ctx.r3.u64 = uint64_t(team);
        ctx.r4.u64 = uint64_t(int64_t(line));
        ctx.r5.u64 = uint64_t(s);
        ctx.r6.u64 = uint64_t(int64_t(players[s]));
        sub_833B8D30(ctx, base);
        REXLOG_INFO("[lines] short-handed: team {} line {} slot {}: human's roster {} for CPU {}", team, line, s,
                    players[s] % 20, before[s] % 20);
      }
    ctx = saved;
    return;
  }
  read();
  bool keep[6];
  KeepSlots(ctx, base, team, players, keep);
  for (int s = 1; s <= 5; ++s) {
    if (keep[s]) continue;
    ctx.r3.u64 = uint64_t(team);
    ctx.r4.u64 = uint64_t(int64_t(line));
    ctx.r5.u64 = uint64_t(s);
    ctx.r6.u64 = uint64_t(int64_t(-1));
    sub_833B8D30(ctx, base);
  }
  if (Trace()) TraceLine("stored", team, line, std::clamp(Skaters(ctx, base, team), 0, 3), players, keep);
  ctx = saved;
}

// Who goes on at a faceoff is the game's own EASHL lineup line, written from the lobby's lineup before
// players go on (sub_833FAE30(team, line, LW, C, RW, LD, RD, ...), roster indices, -1 none); the faceoff
// man is whoever it has at C (sub_833DC6A8). It holds the lobby's players as they joined, not the box
// or the strength, so in EASHL 3 on 3 it put boxed players out (a team lined up 1 of its 2, or nobody
// at all when its C was boxed: after an intermission at 1 on 1 every faceoff had an empty ice and
// play never went on), benched a human for a CPU on the penalty kill (a human LD sat while a CPU C
// played) and left a player back from the box off the faceoff. Here it is the team's line as KeepSlots
// picks it, like the stored lines: each human's player at his own position, the box strength, then
// C, a D and a wing, and CenterFrom at C when C is out. A slot it leaves empty or gives a boxed player
// takes that position's player from the next line of the roster (LW 0, C 1, RW 2 a line apart by 3;
// LD 12, RD 13 by 2), never a game line read (extra sub_833B8EE0 reads split copies).
namespace {

// The first-line roster player the lineup holds each human to, by slot (-1 none).
void HeldBySlot(uint8_t* base, int team, int (&held)[6]) {
  for (int& h : held) h = -1;
  const uint32_t gd = REX_LOAD_U32(0x83BFE99C);
  const uint32_t lineup = gd ? REX_LOAD_U32(gd + 0x68 + 4 * uint32_t(team)) : 0;
  for (uint32_t entry = 0; lineup && entry < 5; ++entry) {
    const uint32_t at = lineup + 48 * entry;
    if (REX_LOAD_U32(at) == 0xFFFFFFFFu) continue;
    const int index = int32_t(REX_LOAD_U32(at + 0x28));
    const int slot = index == 0 ? 3 : index == 1 ? 4 : index == 2 ? 5 : index == 12 ? 1 : index == 13 ? 2 : 0;
    if (slot) held[slot] = team * 20 + index;
  }
}

}  // namespace

// How many skaters the lineup line gets: sub_8314D5B0 writes one of 5, 4 or 3. The game counts the first
// stored line's players, which it overwrites itself, and a lobby roster's power-play units have no RW:
// the team on the power play came out with 4 (a human RW sat, runs p2, s1, s2 2026-12-21), and a team
// whose player was boxed as a period ended with 5. The team's strength is the number.
REX_EXTERN(__imp__sub_833849E8);
extern "C" REX_FUNC(sub_833849E8) {
  const int team = ctx.r3.s32;
  if (WholeGame() || (team != 0 && team != 1)) return __imp__sub_833849E8(ctx, base);
  ctx.r3.u64 = uint64_t(std::clamp(Skaters(ctx, base, team), 3, 5));
}

REX_EXTERN(__imp__sub_833FAE30);
extern "C" REX_FUNC(sub_833FAE30) {
  const int team = ctx.r3.s32;
  if (Trace() && !WholeGame()) {
    static std::string last[2];
    const std::string text = fmt::format("LW {} C {} RW {} LD {} RD {}", ctx.r5.s32, ctx.r6.s32, ctx.r7.s32, ctx.r8.s32, ctx.r9.s32);
    if (std::exchange(last[team & 1], text) != text) REXLOG_INFO("[lines] asked: team {} line {}: {}", team, ctx.r4.s32, text);
  }
  if (WholeGame() && (team == 0 || team == 1)) {
    PPCContext scratch = ctx;
    SetBoxStrength(scratch, base, "lineup line");
    PPCRegister* const reg[6] = {nullptr, &ctx.r8, &ctx.r9, &ctx.r5, &ctx.r6, &ctx.r7};  // by slot
    if (nhl::threes::Active()) {
      for (int s = 1; s <= 5; ++s) reg[s]->s64 = nhl::threes::Skater(base, team, s);
      return __imp__sub_833FAE30(ctx, base);
    }
    int asked[6] = {-1, -1, -1, -1, -1, -1}, players[6] = {-1, -1, -1, -1, -1, -1};
    for (int s = 1; s <= 5; ++s) {
      const int index = int8_t(reg[s]->u8);
      asked[s] = index >= 0 && index < 20 ? index : -1;
      players[s] = asked[s] >= 0 ? team * 20 + asked[s] : -1;
    }
    int held[6];
    HeldBySlot(base, team, held);
    for (int s = 1; s <= 5; ++s) {  // each human's player at his position, the one there in his old place
      if (held[s] < 0 || players[s] == held[s]) continue;
      for (int o = 1; o <= 5; ++o)
        if (o != s && players[o] == held[s]) players[o] = players[s];
      players[s] = held[s];
    }
    auto used = [&](int player) { return std::find(players + 1, players + 6, player) != players + 6; };
    for (int s = 1; s <= 5; ++s) {
      if (players[s] >= 0 && !InBox(base, team, players[s])) continue;
      const bool d = s <= 2;
      for (int line = 0; line < (d ? 3 : 4); ++line) {
        const int index = d ? 12 + 2 * line + (s - 1) : 3 * line + (s - 3);
        const int player = team * 20 + index;
        if (!used(player) && !InBox(base, team, player)) {
          players[s] = player;
          break;
        }
      }
    }
    bool keep[6];
    KeepSlots(scratch, base, team, players, keep);
    if (const int from = CenterFrom(keep)) players[4] = players[from], keep[4] = true, keep[from] = false;
    std::string text;
    static constexpr const char* kSlot[6] = {"G", "LD", "RD", "LW", "C", "RW"};
    for (int s = 1; s <= 5; ++s) {
      const int index = keep[s] ? players[s] - team * 20 : -1;
      reg[s]->u64 = uint64_t(int64_t(index));
      text += fmt::format(" {} {}{}", kSlot[s], index, index == asked[s] ? "" : fmt::format(" (was {})", asked[s]));
    }
    static std::string last[2];
    if (text != last[team]) REXLOG_INFO("[3v3] team {} lineup line {}:{}", team, ctx.r4.s32, text);
    last[team] = text;
  } else if (team == 0 || team == 1) {
    PPCContext scratch = ctx;
    PPCRegister* const reg[6] = {nullptr, &ctx.r8, &ctx.r9, &ctx.r5, &ctx.r6, &ctx.r7};  // by slot
    int asked[6] = {-1, -1, -1, -1, -1, -1}, players[6];
    for (int s = 1; s <= 5; ++s)
      if (const int index = int8_t(reg[s]->u8); index >= 0 && index < 20) asked[s] = team * 20 + index;
    std::copy(asked, asked + 6, players);
    if (HumansFirst(scratch, base, team, players))
      for (int s = 1; s <= 5; ++s) {
        if (players[s] == asked[s]) continue;
        reg[s]->u64 = uint64_t(players[s] % 20);
        static int last[2][6] = {};  // the game asks many times a second
        if (std::exchange(last[team][s], players[s] * 100 + asked[s] + 1) != players[s] * 100 + asked[s] + 1) REXLOG_INFO("[lines] lineup line: team {} slot {}: human's roster {} for CPU {}", team, s, players[s] % 20,
                    asked[s] % 20);
      }
  }
  __imp__sub_833FAE30(ctx, base);
}

// The scorebug's power-play banner. sub_829B6178 picks it (the HUD's penalty object: +252 the team
// on the power play or -1, +248 the banner: 1 5On3PP, 2 4On4PP, 3 4On3PP, 4 3On3PP, the texts
// "5-ON-3 PP" ...; any power play that is not 5 on 4 or 5 on 3 is 4On3PP) and sub_829B3BB8(hud,
// text, size) writes its text, so 3 on 2 showed "4-ON-3 PP". In EASHL 3 on 3 the text's numbers are
// the skaters on the ice: 3-ON-2, 3-ON-1, 3-ON-0, 2-ON-1 ...
REX_EXTERN(__imp__sub_829B3BB8);
extern "C" REX_FUNC(sub_829B3BB8) {
  const uint32_t out = ctx.r4.u32, size = ctx.r5.u32;
  __imp__sub_829B3BB8(ctx, base);
  if (!WholeGame() || !out || size < 8) return;
  char* text = reinterpret_cast<char*>(REX_RAW_ADDR(out));
  const size_t n = strnlen(text, size);
  // The first "<digit>-ON-<digit>" (any case) gets the counts, the larger first.
  for (size_t i = 0; i + 5 < n; ++i) {
    if (!(text[i] >= '0' && text[i] <= '9' && text[i + 1] == '-' && (text[i + 2] | 0x20) == 'o' &&
          (text[i + 3] | 0x20) == 'n' && text[i + 4] == '-' && text[i + 5] >= '0' && text[i + 5] <= '9'))
      continue;
    const PPCContext saved = ctx;
    const int home = Skaters(ctx, base, 0), away = Skaters(ctx, base, 1);
    ctx = saved;
    text[i] = char('0' + std::clamp(std::max(home, away), 0, 9));
    text[i + 5] = char('0' + std::clamp(std::min(home, away), 0, 9));
    if (Trace()) REXLOG_INFO("[3v3] banner '{}'", std::string(text, n));
    break;
  }
}

// Back to 5 on 5 (a reset, a new game): regulation rules again.
REX_EXTERN(__imp__sub_83311BA8);
extern "C" REX_FUNC(sub_83311BA8) {
  g_three_on_three = false;
#ifndef NHL_OFFLINE_ONLY
  nhl::pwhl::EndJailbreak();
#endif
  __imp__sub_83311BA8(ctx, base);
}

REX_EXTERN(__imp__sub_8331E470);
extern "C" REX_FUNC(sub_8331E470) {
  g_three_on_three = false;
#ifndef NHL_OFFLINE_ONLY
  nhl::pwhl::EndJailbreak();
#endif
  // The in-place rematch reset (8341CA80) skips the rink builder.
  const bool rematch = ctx.lr == 0x8341CC50 && nhl::threes::Active();
  __imp__sub_8331E470(ctx, base);
  if (rematch) nhl::arcade::BeginMatch(base);
}

// Lines are chosen (sub_833C25B8) at every faceoff and line change. In EASHL 3 on 3 the strength
// is set there from the penalty box (SetBoxStrength): three a side less the penalties served, so a
// new period's 5 on 5 (the reset) starts 3 on 3, or 3 on 2 while a penalty carries over.
// Test: NHL_OT_TEST_START=1 plays the game with the overtime strength from the first time lines
// are chosen.
REX_EXTERN(__imp__sub_833C25B8);
extern "C" REX_FUNC(sub_833C25B8) {
  static const bool test_start = std::getenv("NHL_OT_TEST_START") != nullptr;
  if (WholeGame()) {
    // The even-strength line asked for (sub_833C25B8(team, line, &line, &unit) picks a power-play
    // or penalty-kill unit of 4 or 5 by the strengths, which nothing trims): the lines are the
    // team's 3 less the boxed (sub_833CC3E0). A unit asked for (4 and up) is the first line.
    const PPCContext saved = ctx;
    SetBoxStrength(ctx, base, "lines");
    ctx = saved;
    const int32_t asked = ctx.r4.s32;
    // Arcade plays its opening unit for the whole game, even after a whistle.
    const int32_t line = !nhl::online::ArcadeThrees() && asked >= 0 && asked <= 3 ? asked : 0;
    REX_STORE_U32(ctx.r5.u32, uint32_t(line));
    REX_STORE_U32(ctx.r6.u32, uint32_t(line));
    ctx.r3.u64 = 1;
    return;
  } else if (test_start && !g_three_on_three) {
    const PPCContext saved = ctx;
    sub_8331B508(ctx, base);
    ctx = saved;
  }
  __imp__sub_833C25B8(ctx, base);
}

// Test: NHL_3V3_TEST_PENALTIES=<team><team>... (0 home, 1 away; any separators) calls a minor on that
// team at each of the next stoppages (sub_83324440 puts the called penalties in the box), on a
// skater it has on the ice and not in the box, at most one every 1200 ticks of the penalty clock
// (sub_8331A180; NHL_3V3_TEST_GAP=<ticks>) so every copy of an online match calls the same ones.
// NHL_3V3_TEST_ROSTER=<n> calls it on that roster skater (the team's index, LD 12) only, on the ice or
// not: the lineup line can put a human at C while the stored line's C is a CPU on the bench.
// <team>:<n> calls that one on roster skater n (a human's or a CPU's), and g<team> is a power-play
// goal by that team instead (sub_8331AB60(team, 1), as the goal's own call: the other team's
// shortest penalty ends and its skater comes back), from the box clock in live play.
namespace {
uint32_t g_box_ticks = 0;

// NHL_3V3_TRACE=1 also logs, when it changes, each team's skaters on the ice (OnIce: G LD RD LW C RW,
// roster index or "-", "*" in the box) and its box (roster index:time left, "q" stacked).
void TraceIce(uint8_t* base, const PPCContext& at) {
  if (!Trace()) return;
  static std::string last_key;
  std::string text, key;
  PPCContext ctx = at;
  for (int team = 0; team < 2; ++team) {
    std::string ice = "team " + std::to_string(team) + " (" + std::to_string(Skaters(ctx, base, team)) + "): ice";
    // EASHL 3 on 3: the game state's list by position (OnIce). Team Play: the team object's own 7
    // on-ice slots (+424: the goalie, then the skaters in no fixed order), which line changes rewrite;
    // the game state's list only follows the box there.
    const uint32_t t = WholeGame() ? 0 : REX_LOAD_U32(0x83C1D26C + 4 * uint32_t(team));
    for (int k = 0; k < (t ? 7 : 6); ++k) {
      const uint32_t p = t ? REX_LOAD_U32(t + 424 + 4 * uint32_t(k)) : OnIce(base, team, k);
      const int slot = p ? int8_t(REX_LOAD_U8(p + 57)) % 20 : -1;
      ice += slot < 0 ? " -" : " " + std::to_string(slot) + (REX_LOAD_U8(Penalty(team, slot) + 2) ? "*" : "");
    }
    ice += " box";
    std::string box = ice;
    for (int slot = 0; slot < 20; ++slot) {
      const uint32_t p = Penalty(team, slot);
      if (!REX_LOAD_U8(p + 2)) continue;
      const std::string queued = REX_LOAD_U8(p + 3) ? "q" : "";
      box += " " + std::to_string(slot) + ":" + std::to_string(REX_LOAD_U32(p + 4)) + queued;
      ice += " " + std::to_string(slot) + queued;  // the key: time left changes every tick
    }
    text += box + (team ? "" : "; ");
    key += ice;
  }
  // Also every 1200 calls (20 s of A ticks at 60 Hz) when nothing changed, so a quiet trace shows
  // whether nobody went on or off or the trace stopped being reached.
  static uint32_t calls = 0;
  if (key == last_key && ++calls % 1200 != 0) return;
  last_key = key;
  REXLOG_INFO("{} ice: {}", WholeGame() ? "[3v3]" : "[lines]", text);
}

// NHL_3V3_TEST_DELAYED=1 calls the test penalties in live play (from the box clock) instead of at
// stoppages: the game signals a delayed penalty and puts it in the box at its whistle, as in a match.
bool TestDelayed() {
  static const bool on = [] { const char* v = std::getenv("NHL_3V3_TEST_DELAYED"); return v && *v == '1'; }();
  return on;
}

struct TestEvent {
  int team;
  int roster;  // -1: NHL_3V3_TEST_ROSTER, else any skater on the ice
  bool goal;
};

std::vector<TestEvent> TestEvents() {
  std::vector<TestEvent> v;
  const char* e = std::getenv("NHL_3V3_TEST_PENALTIES");
  for (const char* c = e ? e : ""; *c; ++c) {
    const bool goal = (*c == 'g' || *c == 'G') && (c[1] == '0' || c[1] == '1');
    if (goal) ++c;
    if (*c != '0' && *c != '1') continue;
    TestEvent t{*c - '0', -1, goal};
    if (!goal && c[1] == ':') {
      char* end = nullptr;
      t.roster = int(std::strtol(c + 2, &end, 10));
      c = end - 1;
    }
    v.push_back(t);
  }
  return v;
}

// NHL_3V3_TEST_EVERY=<n>: event i (from 0) at the first stoppage from relay record (i + 1) * n on, instead
// of by the gap, so a copy that joins mid-match (its counters start later) skips the ones before its
// first live play and calls the rest on the same stoppages as the players.
uint32_t TestEvery() {
  static const uint32_t every = [] {
    const char* e = std::getenv("NHL_3V3_TEST_EVERY");
    return e ? uint32_t(std::atoi(e)) : 0u;
  }();
  return every;
}
uint32_t g_first_live_record = 0;

// The next test event (NHL_3V3_TEST_PENALTIES), once the last is out of the way: none being called
// (+2168) and NHL_3V3_TEST_GAP box-clock ticks since. `live`: from the box clock in play, where a
// goal is called (a penalty only with NHL_3V3_TEST_DELAYED).
void TestPenalty(PPCContext& ctx, uint8_t* base, bool live) {
  static const std::vector<TestEvent> events = TestEvents();
  static const uint32_t gap = [] {
    const char* e = std::getenv("NHL_3V3_TEST_GAP");
    return e ? uint32_t(std::atoi(e)) : 1200u;
  }();
  static const int roster = [] {
    const char* e = std::getenv("NHL_3V3_TEST_ROSTER");
    return e ? std::atoi(e) : -1;
  }();
  static size_t next = 0;
  static uint32_t last = 0;
  const uint32_t every = TestEvery(), record = nhl::probe::StreamIndex();
  while (every && next < events.size() && (next + 1) * every <= g_first_live_record) ++next;
  const bool due = every ? g_first_live_record && record >= (next + 1) * every : g_box_ticks - last > gap;
  if (next < events.size() && REX_LOAD_U8(kPenaltyBox + 2168) == 0 && due) {
    const TestEvent& event = events[next];
    const int team = event.team;
    if (event.goal) {
      if (!live) return;
      const PPCContext saved = ctx;
      ctx.r3.u64 = uint64_t(team);
      ctx.r4.u64 = 1;
      sub_8331AB60(ctx, base);
      ctx = saved;
      REXLOG_INFO("[3v3] test: power-play goal by team {}", team);
      ++next;
      last = g_box_ticks;
      return;
    }
    if (live != TestDelayed()) return;
    const int pick = event.roster >= 0 ? event.roster : roster;
    const uint32_t t = REX_LOAD_U32(0x83C1D26C + 4 * uint32_t(team));  // the team: +424 its 7 on-ice slots
    for (uint32_t k = 1; t && k < 7; ++k) {
      const uint32_t p = REX_LOAD_U32(t + 424 + 4 * k);
      if (!p && pick < 0) continue;
      const int slot = pick >= 0 ? pick : int8_t(REX_LOAD_U8(p + 57)) % 20;
      if (slot < 0 || slot >= 18 || REX_LOAD_U8(Penalty(team, slot) + 2)) continue;  // 18, 19: goalies
      if (pick >= 0 && slot != pick) continue;
      const PPCContext saved = ctx;
      ctx.r3.u64 = uint64_t(team);
      ctx.r4.u64 = uint64_t(slot);
      ctx.r5.u64 = 1;  // the infraction
      ctx.r6.u64 = 1;  // a minor
      sub_83310128(ctx, base);
      ctx = saved;
      REXLOG_INFO("[3v3] test: minor on team {} roster slot {}", team, slot);
      ++next;
      last = g_box_ticks;
      break;
    }
  }
}

// NHL_TEST_EMPTY_NETS=1 (offline test rigs only, e.g. tools/e2e/scorer_banner_test.ps1 -EmptyNets):
// both goalies pulled 60 A ticks into every stretch of live play, so the CPUs score within a minute.
// The pull is the game's own (sub_833DCFD8(team, 1), what the CPU coach and the human pull call); the
// faceoff after each whistle puts the goalies back, so it repeats every stretch.
void TestEmptyNets(PPCContext& ctx, uint8_t* base) {
  static const bool on = [] {
    const char* v = std::getenv("NHL_TEST_EMPTY_NETS");
    const char* online = std::getenv("NHL_ONLINE");
    return v && *v == '1' && !(online && *online && std::strcmp(online, "0") != 0);
  }();
  if (!on) return;
  static uint32_t live_ticks = 0;
  static bool pulled = false;
  if (!ReadPlayState(base).live()) {
    live_ticks = 0;
    pulled = false;
    return;
  }
  if (pulled || ++live_ticks < 60) return;
  pulled = true;
  for (uint32_t team = 0; team < 2; ++team) {
    const PPCContext saved = ctx;
    ctx.r3.u64 = team;
    ctx.r4.u64 = 1;
    sub_833DCFD8(ctx, base);
    ctx = saved;
  }
  REXLOG_INFO("[test] empty nets: requested both goalie pulls");
}

}  // namespace

// After every A tick (online/client/netplay/sim_sync_jobs.cpp): the on-ice trace, which the box clock alone only reaches
// while someone serves a penalty; NHL_TEST_EMPTY_NETS.
void OvertimeAfterATick(PPCContext& ctx, uint8_t* base) {
  nhl::team_play::UpdateLines(ctx, base);
  if (TestEvery() && !g_first_live_record && ReadPlayState(base).live()) g_first_live_record = nhl::probe::StreamIndex();
  TraceIce(base, ctx);
  TestEmptyNets(ctx, base);
}

REX_EXTERN(pwhl_sub_83324440);  // the game's, with the PWHL No Escape change (offline/pwhl/pwhl_patched.gen.cpp)
extern "C" REX_FUNC(sub_83324440) {
  TestPenalty(ctx, base, false);
  pwhl_sub_83324440(ctx, base);
}

REX_EXTERN(__imp__sub_8331A180);
extern "C" REX_FUNC(sub_8331A180) {
  ++g_box_ticks;
  // Delayed test penalties (and test goals) also in Club Rules off Team Play (tools/e2e/three_humans.ps1
  // -ClubRulesOff): the whistle they bring is what makes the game pick new lines there.
  // NHL_3V3_TEST_LIVE=1 (offline rigs, e.g. tools/e2e/pwhl_check.ps1): the live test events in any match too.
  static const bool any_mode = [] {
    const char* v = std::getenv("NHL_3V3_TEST_LIVE");
    return v && *v == '1';
  }();
  if ((WholeGame() || TeamPlayLines() || (any_mode && !nhl::online::InOnlineGame())) && ReadPlayState(base).live()) TestPenalty(ctx, base, true);
  __imp__sub_8331A180(ctx, base);
  TraceIce(base, ctx);
}
