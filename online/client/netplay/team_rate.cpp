// Team matches of 9 to 12 players: controls sent 30 times a second, as in smaller matches
// (on by default, NHL_TEAM_FULL_RATE=0 off; documentation/online/client-online.md 7.3).
//
// sub_83211348 decides when this copy samples and sends its next input. Once per match it
// compares the player count with 8 (byte +0x21, latched by +0x20): up to 8 players it asks the
// send clock (InputCheck sub_82583C78, one input every 32 ms), above that it uses a timer of
// 66 ms instead. The relay runs 30 rounds a second whatever the player count, so in a big match
// every second round repeated each player's last input: production 2026-12-22 to 24, 41 matches,
// 75 of 150 rounds in every 5 s, for everyone in the match until it ended.
//
// Clearing the choice right after it is made leaves the send clock in charge. Only what this
// copy sends changes, not the wire format or what the relay hands out, so it is not Sim: copies
// with and without it share a match, and each player gains for their own controls. Matches that
// grew past 8 after the start already ran this way (5 of them in the same days, up to 11 players).
//
// Second part, in every team match on the relay (NHL_TEAM_PHASE=0 off): the sends are timed to
// reach the relay just before its round, with the same rules as Versus (versus_phase.cpp). On the
// game's own 32 ms clock an input waits 0-33 ms there. The team modes' multi comm sends through
// sub_825837D0 and reads rounds through sub_82583288, on the same rings of the same dist. Not a
// copy that joined a match in progress: its game hears its own input from the relay's stream.

#include <cstdint>
#include <cstdlib>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/netplay/team_rate.h"
#include "online/client/netplay/versus_phase.h"
#include "online/client/spectating/observer.h"

REX_EXTERN(__imp__sub_83211348);
REX_EXTERN(__imp__sub_825837D0);

namespace {

constexpr uint32_t kChosen = 0x20;     // the player count was compared
constexpr uint32_t kSlowTimer = 0x21;  // more than 8 players: the 66 ms timer

// The dist's rings, as in versus_pace.cpp and versus_repeat.cpp.
constexpr uint32_t kSendNext = 0x214;    // next own send entry
constexpr uint32_t kRecvHead = 0x420;    // next round to read
constexpr uint32_t kSendOffset = 0x428;  // send entry = this + received entry (mod 64)
constexpr uint32_t kServerMode = 0x5E0;  // on the relay

bool OnUnlessZero(const char* name) {
  const char* v = std::getenv(name);
  return !(v && v[0] == '0');
}

bool FullRate() {
  static const bool on = OnUnlessZero("NHL_TEAM_FULL_RATE");
  return on;
}

// The schedule is only asked by InputCheck, which the 66 ms timer goes past: no phase without
// the full rate.
bool PhaseWanted() {
  static const bool on = OnUnlessZero("NHL_TEAM_PHASE") && OnUnlessZero("NHL_VERSUS_PACE") && FullRate();
  return on;
}

uint32_t Mod64(uint32_t x) { return uint32_t((int32_t(x) % 64 + 64) % 64); }

}  // namespace

// sub_83211348(transport): 1 when an input is due.
extern "C" REX_FUNC(sub_83211348) {
  const uint32_t transport = ctx.r3.u32;
  const bool chosen = REX_LOAD_U8(transport + kChosen) != 0;
  __imp__sub_83211348(ctx, base);
  // Rig only: a small match chooses the 66 ms timer, as one of more than 8 players does.
  static const bool slow_test = std::getenv("NHL_TEAM_SLOW_TEST") != nullptr;
  if (slow_test && !chosen && REX_LOAD_U8(transport + kChosen)) {
    REX_STORE_U8(transport + kSlowTimer, 1);
    REXLOG_INFO("[team-rate] test: the timer of more than 8 players");
  }
  // The call that chose the timer only started it (0 ms gone, not due), so nothing was sent yet.
  if (!FullRate() || !REX_LOAD_U8(transport + kChosen) || !REX_LOAD_U8(transport + kSlowTimer)) return;
  REX_STORE_U8(transport + kSlowTimer, 0);
  REXLOG_INFO("[team-rate] more than 8 players: inputs at the full rate instead of every 66 ms");
}

// sub_825837D0(dist, kinds, inputs, lengths, ...): the multi comm's send. The dist took the input
// when its next send entry moved on.
extern "C" REX_FUNC(sub_825837D0) {
  const uint32_t dist = ctx.r3.u32;
  const uint32_t entry = REX_LOAD_U32(dist + kSendNext);
  __imp__sub_825837D0(ctx, base);
  if (REX_LOAD_U32(dist + kSendNext) == entry || !PhaseWanted() || nhl::observer::On()) return;
  // NHL_VERSUS_PHASE=0 only measures: the log then has the game's own clock to compare with.
  nhl::versus_phase::OnTeamSend(entry, nhl::versus_phase::On() && REX_LOAD_U32(dist + kServerMode) != 0);
}

namespace nhl::team_rate {

Round BeforeRound(uint8_t* base, uint32_t dist) {
  if (!nhl::versus_phase::Team()) return {};
  Round r;
  r.on = true;
  r.offset = REX_LOAD_U32(dist + kSendOffset);
  r.next_mine = Mod64(r.offset + REX_LOAD_U32(dist + kRecvHead));
  r.under_way = r.next_mine != REX_LOAD_U32(dist + kSendNext);
  return r;
}

void AfterRound(uint8_t* base, uint32_t dist, const Round& r) {
  if (!r.on || !REX_LOAD_U32(dist + kServerMode)) return;
  // The parser moves the offset by the round's consumed count less one.
  const uint32_t consumed = Mod64(REX_LOAD_U32(dist + kSendOffset) - r.offset + 1);
  nhl::versus_phase::OnRound(consumed, consumed ? int(Mod64(r.next_mine + consumed - 1)) : r.under_way ? int(r.next_mine) : -1);
}

}  // namespace nhl::team_rate
