#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "online/client/spectating/midjoin_teams.h"

// The two team records a HUT or GM Connected match is played with, from a player's copy to the spectators'.
namespace nhl::observer {

// From the game's attributes: its teams are its players' cards or its league's, which no other copy can build.
void NoteOwnTeams(bool own);

// StartMatch on a player's copy: the first player's sends both records to the relay.
void SendTeamRecords(uint8_t* base);

// A player's copy, its match setup done: Team Play and EASHL teams (SendTeamRecords sends none) go to the relay by id,
// for a copy that joins before the first faceoff, which has no checkpoint to name them.
void SendMatchTeams(uint8_t* base);
// A spectator's copy, before its match setup reads the team data: the two teams by id, waiting up to `ms` for them.
// Not set for a match whose own records come instead, or when nobody sent any.
nhl::midjoin::MatchTeams StreamMatchTeams(int ms);

// Stream thread: what the relay passed on (frame 7); empty for a new stream.
void KeepTeamRecords(std::vector<uint8_t> packed);

// A spectator's copy: puts them in place of the records it built. False when this match needs them and they have not come.
bool TakeTeamRecords(uint8_t* base, const char* when);

}  // namespace nhl::observer
