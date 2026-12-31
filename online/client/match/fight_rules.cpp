// EASHL fights: a fight starts only when both players want it (both press Y), never because
// of a big hit or a hit on a goalie alone.
//
// Every fight the game sets up goes through sub_833C7BA0(player, ?, ?, opponent, reason, ...),
// which offers it: the "Fight? Y" prompt in the top right corner, and one Y takes it. The game
// makes those offers by itself after some plays:
//
//   sub_83596948  a player was hit: the victim is offered a fight with the hitter (the reason
//                 comes from a table of hit types), or, when the hitter is a star player,
//                 sub_833D8DF0 looks for a teammate to offer it to instead;
//   sub_833D8DF0  after a hit, looks for a fighter near the player and offers him the fight
//                 (also the post-whistle shooter vs goalie case, reason 11, and a random one
//                 from sub_83589CF0);
//   sub_83477BA8  a hit event: reasons 13 / 15, to the victim or (sub_833D8DF0) a teammate;
//   sub_83478358, sub_834784D8  a goalie contact event: reason 21.
//
// A player who wants a fight goes at his opponent with Y (the fight button, input action 30,
// read for a human's player by sub_83522198): the shove is a hit, its offer is the prompt the
// other player answers with his own Y. After a big hit nobody pressed Y, and the hit player's
// side took the prompt alone with one Y. So in an EASHL game (online/client/match/match_rules.cpp
// EashlFights: a club game or Team Play with OTP Club Rules on) such an offer is made only
// when one of the players in it (the player, the opponent, or the hit player a teammate steps
// in for) pressed Y in the last ~2 seconds (kYWindow input records); the other one still has
// to answer it with Y. The game's other offers (reasons 0, 5, 12, 20: the faceoff
// fight both centres press Y for, scrums) are left alone. The callers ignore the result
// (sub_833D8DF0 reports a fighter found either way, so its callers make no offer of their own).
//
// Every copy in a match decides the same way (fights are simulated in lockstep): the mode
// comes from the Blaze game's attributes, which all players share, and the Y presses and the
// record index they are stamped with (online/client/diagnostics/probe.cpp, the records the sim consumed this
// match) are part of the shared simulation. The window used to be counted in the player's own
// input updates, which stop with him: a player who quit within 2 s of a Y kept it for the match.

#include <cstdint>
#include <cstdlib>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/network/online.h"
#include "online/client/diagnostics/probe.h"

REX_EXTERN(__imp__sub_833C7BA0);
REX_EXTERN(__imp__sub_8330EAB0);

namespace {

// Return addresses of the automatic offers' calls to sub_833C7BA0 (bl + 4).
struct Source {
  uint32_t lr;
  const char *what;
};
constexpr Source kAutomatic[] = {
    {0x83596B30, "hit"},                  // sub_83596948
    {0x833D8F8C, "fighter search"},       // sub_833D8DF0 (big hits, shooter vs goalie)
    {0x83477DFC, "hit event"},            // sub_83477BA8
    {0x83478460, "goalie contact"},       // sub_83478358
    {0x8347863C, "goalie contact"},       // sub_834784D8
};

const char *Automatic(uint32_t lr) {
  for (const Source &s : kAutomatic)
    if (s.lr == lr) return s.what;
  return nullptr;
}

// Each human player's last Y, by record index.
constexpr uint32_t kYWindow = 60;  // ~2 s: a record is two 60 Hz frames
struct YPlayer {
  uint32_t player = 0, last_y = 0;
  bool pressed = false;
};
YPlayer g_y[32];
uint32_t g_next = 0;

YPlayer *FindY(uint32_t player, bool add) {
  for (YPlayer &p : g_y)
    if (p.player == player) return &p;
  if (!add || !player) return nullptr;
  YPlayer &p = g_y[g_next++ % (sizeof(g_y) / sizeof(g_y[0]))];
  p = YPlayer{};
  p.player = player;
  return &p;
}

bool PressedY(uint32_t player) {
  const YPlayer *p = player ? FindY(player, false) : nullptr;
  return p && p->pressed && nhl::probe::StreamIndex() - p->last_y <= kYWindow;
}

bool FightTrace() {
  static const bool on = [] {
    const char *v = std::getenv("NHL_FIGHT_TRACE");
    return v && *v == '1';
  }();
  return on;
}

}  // namespace

// Netcode StartMatch (online/client/spectating/observer.cpp, every copy): the Y history starts empty. Kept
// from the last match, a Y pressed in its final seconds could still count on copies that
// played it and not on one that joined fresh, so they would disagree about a fight offer.
void FightRulesStartMatch() {
  for (YPlayer &p : g_y) p = YPlayer{};
  g_next = 0;
}

extern "C" REX_FUNC(sub_833C7BA0) {
  if (nhl::online::ArcadeThrees()) return;
  const uint32_t lr = uint32_t(ctx.lr);
  if (FightTrace())
    REXLOG_INFO("[fight-trace] offer reason {} player {:08X} opponent {:08X} r4 {} r5 {} caller {:08X}",
                int32_t(ctx.r7.u32), ctx.r3.u32, ctx.r6.u32, ctx.r4.u32, ctx.r5.u32, lr);
  if (nhl::online::EashlFights()) {
    if (const char *what = Automatic(lr)) {
      const uint32_t player = ctx.r3.u32, opponent = ctx.r6.u32, hit = ctx.r10.u32;
      const bool wanted = PressedY(player) || PressedY(opponent) || PressedY(hit);
      static uint32_t logged = 0;
      if (logged < 100) {
        ++logged;
        REXLOG_INFO("[fight] EASHL: {} after a {} (reason {}): {}", wanted ? "fight offered" : "no fight offered",
                    what, int32_t(ctx.r7.u32), wanted ? "a player pressed Y" : "nobody pressed Y");
      }
      if (!wanted) {
        ctx.r3.u64 = 0;
        return;
      }
      __imp__sub_833C7BA0(ctx, base);
      return;
    }
    REXLOG_INFO("[fight] EASHL: fight offer, reason {} (caller {:08X})", int32_t(ctx.r7.u32), lr);
  }
  __imp__sub_833C7BA0(ctx, base);
}

// The Y check of a human player's input update sub_83522198 is the call to
// sub_8330EAB0(input, 30, 2) returning to 0x83522FEC, with the player in r28.
extern "C" REX_FUNC(sub_8330EAB0) {
  const uint32_t lr = uint32_t(ctx.lr), action = ctx.r4.u32, player = ctx.r28.u32;
  __imp__sub_8330EAB0(ctx, base);
  if (lr == 0x83522FEC && action == 30 && (ctx.r3.u32 & 0xFF)) {
    if (YPlayer *p = FindY(player, true)) {
      p->pressed = true;
      p->last_y = nhl::probe::StreamIndex();
    }
    if (FightTrace()) REXLOG_INFO("[fight-trace] Y pressed by player {:08X}", player);
  }
}
