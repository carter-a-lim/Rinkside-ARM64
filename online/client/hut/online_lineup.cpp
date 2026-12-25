#include <cstring>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>
#include "generated/default/nhllegacy_init.h"

#include "online/client/match/match_rules.h"
#include "online/client/match/session_state.h"
#include "online/client/spectating/observer.h"

// --- HUT online: the club's share both consoles agree on ----------------------------------
// sub_82F7A7E8(&stadium, &flag, &share, local) hands out a club's stadium and a share (0..1,
// a club percentage over 100) for the game: the local club's computed (sub_82FDCB58), the
// online opponent's as its console sent it (+60 / +64 / +68 of its record). The sender
// (sub_82F7B0E0) sends the share as int(share * 100), truncated, so a share that isn't exact
// in floats arrives one lower (30% is 0.29999998 here, sent as 29): the consoles set up the
// game with different shares. (The opening faceoff desync was the clubs' line chemistry,
// below; this is one difference less.) Online the game's local club's share (the call
// without `local`, which
// sub_82F76A38 sends to the local club) is now the one its opponent gets; the sender's own
// call (`local` set) keeps the computed share, or it would send one lower again.
REX_EXTERN(__imp__sub_82F7A7E8);
extern "C" REX_FUNC(sub_82F7A7E8) {
  const uint32_t share = ctx.r5.u32;
  bool game_local = false;
  if ((ctx.r6.u32 & 0xFF) == 0) {
    PPCContext c = ctx;
    sub_82F76A38(c, base);
    game_local = c.r3.u32 == 0;
  }
  __imp__sub_82F7A7E8(ctx, base);
  if (!game_local || !nhl::online::detail::MatchActive()) return;
  const uint32_t bits = REX_LOAD_U32(share);
  float value;
  std::memcpy(&value, &bits, sizeof(value));
  const float sent = float(int32_t(value * 100.0f)) * 0.01f;  // as sub_82F7B0E0 sends it
  uint32_t sent_bits;
  std::memcpy(&sent_bits, &sent, sizeof(sent_bits));
  REX_STORE_U32(share, sent_bits);
  REXLOG_INFO("[hut] the club's share {} is {} as its opponent has it", value, sent);
}

// --- HUT online: the clubs' line chemistry both consoles agree on ---------------------------
// A team's game record (38520 bytes) holds its lines twice: the lineup's (+38036) and the
// game's (+38268), 232 bytes each, the lines' chemistry at +72 (a count, then (line, value)
// pairs and their mean, 160 bytes). sub_82F82470(service, &chemistry, ..., team) works the
// game's out from the players again whenever the lines are looked at. For the online
// opponent's club it can only use what the pre-game packet (sub_82F7B0E0) carries, which is
// not all its owner's console uses: the defence pairs' and goalie's chemistry come out
// different (0.77 against its owner's 0.62), so do the goalies' ratings (sub_83502318: +1
// against -2), and the game falls out of sync at the opening faceoff. Any difference between
// the clubs, even a backup goalie, does it; two identical clubs don't. The packet does carry
// the club's lineup lines with its owner's chemistry (+132, the receiver's record +100, put
// into the club's +38036), so online the game's chemistry is the lineup's for both clubs:
// the same numbers on both consoles.
REX_EXTERN(__imp__sub_82F82470);
extern "C" REX_FUNC(sub_82F82470) {
  constexpr uint32_t kLineupLines = 38036, kGameLines = 38268, kChemistry = 72, kChemistrySize = 160;
  constexpr uint32_t kClub = 130000, kOnlineOpponent = 130001;
  const uint32_t chemistry = ctx.r4.u32, team = ctx.r6.u32;
  __imp__sub_82F82470(ctx, base);
  if (!team || chemistry != team + kGameLines + kChemistry) return;
  // A spectator of a HUT match has neither club: the lineup's in the players' records (team_records.cpp) too.
  if (nhl::observer::On() && nhl::online::OnlineGameMode() == 6) {
    std::memmove(base + chemistry, base + team + kLineupLines + kChemistry, kChemistrySize);
    return;
  }
  if (!nhl::online::detail::MatchActive()) return;
  PPCContext c = ctx;
  sub_82FC9240(c, base);  // the HUT game's manager: its sides' teams at +48 / +52
  const uint32_t manager = c.r3.u32;
  if (!manager) return;
  const uint32_t home = REX_LOAD_U32(manager + 48), away = REX_LOAD_U32(manager + 52);
  if (!((home == kClub && away == kOnlineOpponent) || (home == kOnlineOpponent && away == kClub))) return;
  std::memmove(base + chemistry, base + team + kLineupLines + kChemistry, kChemistrySize);
}
