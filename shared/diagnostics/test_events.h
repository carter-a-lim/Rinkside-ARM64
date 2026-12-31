// Test events: game-dev style cheats for the rigs, so a test makes what it needs happen instead of
// waiting for it (a CPU to score, three periods to run out).
//
//   NHL_TEST_EVENTS=<tick>:<op>[,<tick>:<op>...]   (',' or ';' between events)
//
// <tick> counts live-play A ticks (the sim's 60 Hz gameplay update, online/client/netplay/sim_sync_jobs.cpp sub_8340A670,
// while the play state is live: puck in play, not stopped) since the match began (a new puck object). Ops:
//   goal:home | goal:away   that team scores: the puck is put over the other net's goal line, moving
//                           in, and the game's own goal code does the rest (scorer, celebration,
//                           stats, the scorer card). Waits for live play; tried each tick until the
//                           goal handler runs (at most 120 ticks), then logged.
//   goal:user               the same for the team whose carrier someone plays, once one is: he is the scorer.
//   end                     the period's clock (game state 0x83C87508 +426, seconds left) drops to 1 s,
//                           and so does every later period's: the match runs out within seconds (a tie
//                           still goes to overtime and a shootout: score first).
//   log                     the puck's and both goalies' positions (RE aid).
//   reentry                 send the puck back across the home attacking blue line (try tick 165).
//   minor                   request a delay-of-game minor via the game's rules and presentation code.
//   minor:tripping | minor:hooking | minor:high-sticking   same path with a specific infraction.
//   minor:holding | minor:holding-alt | minor:holding-stick   holding entries 15, 20 and 16.
//                           Append :home or :away to a minor to select the offending team.
//   next-period             this period's clock drops to 1 s; the next one has its full length.
//   penalty-shot:home | penalty-shot:away   that team's centre gets a penalty shot (its camera:
//                           shared/gameplay/shootout_camera.cpp).
//   penalty-whistle         stop play for a pending penalty (for example after a minor).
//
//   NHL_TEST_WHISTLE=<seconds>   a whistle each time the period's clock runs onto a multiple of <seconds>,
//                                so faceoffs come every few seconds (mid-match joins enter at one). By the
//                                game's clock: sim state, so a copy that joined mid-match blows the same
//                                ones on the same tick (by record number they came a tick apart, run cx3).
//
//   The scripted pad's "stick chase" (shared/diagnostics/dev_pad.cpp): in live play it moves its left stick and
//                                presses pass now and then as a clumsy player: towards the puck, a quarter
//                                second late, half the time anywhere. For tools/e2e/hut_afk_coins.ps1.
//
// Everything happens on the sim thread at a fixed tick, so the copies of an online match, which must
// all set the same NHL_TEST_EVENTS, stay in lockstep. Rigs only.
//
// Example (an EASHL match that ends about 30 s into play, 1-0 home):
//   NHL_TEST_EVENTS=60:goal:home,120:end
#pragma once

#include <cstdint>
#include <string>

struct PPCContext;

namespace nhl {
namespace test_events {

// Inside each A tick, after the milestone driver (AI0), where the game's own clock and officials run next:
// NHL_TEST_WHISTLE. Outside the tick the last one's jobs still read what a whistle changes, and copies
// parted a tick after it, two players' as well (runs rp1, ch3, ss3).
void InATick(PPCContext& ctx, uint8_t* base);

// As the match enters a faceoff (sub_8331E8A8), on the players' copies. NHL_TEST_FACEOFF_PAUSE=<n>: the match stands
// still for about 25 s right there at its n-th faceoff, before the restore, as if paused (no pause screen opens).
// A player's START does it only by luck.
void AtFaceoff(uint8_t* base);
// Before each A tick's sub-state latch (sub_82E268C0): ends that pause.
void AtLatch(uint8_t* base, uint32_t game);

// After each A tick (sim thread).
void AfterATick(PPCContext& ctx, uint8_t* base);

// "stick" of the scripted pad: chase; anything else: off.
void SetStick(const std::string& mode);
// What it holds now; false: nothing (off, or play is stopped).
bool Stick(int16_t* x, int16_t* y, bool* pass);

// The goal handler ran (online/client/match/scorer_banner.cpp, sub_83408820).
void OnGoalHandler();

// The period length cap set by "end" (seconds; 0: none). online/client/match/period_length.cpp sub_83475D50.
int PeriodCap();

}  // namespace test_events
}  // namespace nhl
