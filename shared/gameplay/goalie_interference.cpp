// Goalie interference is penalized only if the offender's team scores, for humans as for CPU players.
//
// The game can hold a goalie interference (penalty type 13) as a potential penalty: sub_8331B1B0 posts
// GameEvent::PotentialPenalty, its caller sub_83485BD0 calls nothing, and sub_83310E68 calls the penalty when a goal
// follows. It held every CPU offender's (tunable gPotentialPenaltiesAlwaysCPU, read as offender byte +556 >= 128) but
// a human's only in a few puck-control cases, so a goalie who bumped a human skater got that skater a penalty with no
// goal. shared/gameplay/goalie_interference.gen.cpp (tools/codegen/goalie_interference_gen.py) holds every type 13
// call. Same code on every copy, so online games stay in step.

#include "online/client/match/match_rules.h"
#include "shared/gameplay/arcade_threes.h"

#include <cstdint>
#include <cstdlib>

#include <rex/logging.h>

#include "generated/default/nhllegacy_init.h"

// Called from sub_8331B1B0 for a type 13 call; `stock` is the game's own answer. Answers 1: held
// (NHL_TEST_GI_STOCK=1, a rig's control run: the game's answer).
extern "C" uint32_t nhl_goalie_interference_hold(uint8_t* base, uint32_t offender, uint32_t stock) {
  static const bool test_stock = [] {
    const char* v = std::getenv("NHL_TEST_GI_STOCK");
    return v && *v == '1';
  }();
  const bool cpu = REX_LOAD_U8(offender + 556) >= 128;  // +556 the controller id, 0xFF none
  const int index = int8_t(REX_LOAD_U8(offender + 57));  // team * 20 + roster
  const bool held = test_stock ? stock != 0 : true;
  REXLOG_INFO("[goalie interference] team {} {} offender (player {}): {} (game: {})", index / 20, cpu ? "CPU" : "human",
              index % 20, held ? "held until a goal" : "penalty now", stock ? "held" : "penalty now");
  return held ? 1 : 0;
}

// Test (NHL_TEST_GI_HUMAN=1, tools/e2e/goalie_interference_test.ps1): a CPU's goalie interference is decided as a
// human's. sub_83485BD0(_, offender, victim, flags, type, info, may_hold) calls a penalty; for a type 13 call it
// may still hold, the offender's controller byte (+556, the only human/CPU difference sub_8331B1B0 reads) reads
// as controller 0 for the call. The goal's call (sub_83488448, may_hold 0) is left alone.
REX_EXTERN(__imp__sub_83485BD0);
extern "C" REX_FUNC(sub_83485BD0) {
  if (nhl::online::ArcadeThrees()) return nhl::arcade::Penalty(ctx, base);
  static const bool as_human = [] {
    const char* v = std::getenv("NHL_TEST_GI_HUMAN");
    return v && *v == '1';
  }();
  const uint32_t offender = ctx.r4.u32;
  if (!as_human || ctx.r7.s32 != 13 || !(ctx.r9.u32 & 0xFF) || !offender || REX_LOAD_U8(offender + 556) < 128)
    return __imp__sub_83485BD0(ctx, base);
  const uint8_t controller = REX_LOAD_U8(offender + 556);
  REX_STORE_U8(offender + 556, 0);
  REXLOG_INFO("[goalie interference] test: a CPU offender's call decided as a human's");
  __imp__sub_83485BD0(ctx, base);
  REX_STORE_U8(offender + 556, controller);
}
// sub_83488448(_, offender, victim, flags, type, info): sub_83485BD0 with nothing held; its one caller is
// sub_83310E68, which calls a held penalty after a goal. Logged so the rig sees the goal half.
REX_EXTERN(__imp__sub_83488448);
extern "C" REX_FUNC(sub_83488448) {
  const uint32_t offender = ctx.r4.u32;
  const int index = offender ? int8_t(REX_LOAD_U8(offender + 57)) : -1;
  REXLOG_INFO("[goalie interference] goal: held penalty type {} called on team {} {} offender (player {})", ctx.r7.s32,
              index / 20, offender && REX_LOAD_U8(offender + 556) >= 128 ? "CPU" : "human", index % 20);
  __imp__sub_83488448(ctx, base);
}
