// Versus/HUT on the relay: when to send the next input so that it reaches the relay just before
// the tick that uses it (versus_phase.cpp). Plain arithmetic on host milliseconds; the hooks that
// feed it are in versus_pace.cpp (check, send) and versus_repeat.cpp (rounds).
#pragma once

#include <cstdint>

namespace nhl::versus_phase {

bool On();  // NHL_VERSUS_PHASE=0 turns it off (versus_pace.cpp's 34 ms clock then paces the sends)

// This match sends through the 2-player comm (OnSend has run since StartMatch), and it is on.
// Or the match is a team one with timed sends (OnTeamSend).
bool Active();
bool Team();  // the second kind (also while NHL_VERSUS_PHASE=0 only measures it)

double NowMs();

void Reset();              // StartMatch
double DueInMs();          // while Active; <= 0: send an input now
// The dist took an input into own-send ring entry `entry` (0-63). `paced`: DueInMs timed it.
void OnSend(uint32_t entry, bool paced);
void OnTeamSend(uint32_t entry, bool paced);  // the team modes' comm (team_rate.cpp)
// One relay round read. `consumed`: own inputs it used, the last of them in `entry`. With none,
// `entry` is the oldest own input still under way, or -1 if there is none.
void OnRound(uint32_t consumed, int entry);

}  // namespace nhl::versus_phase
