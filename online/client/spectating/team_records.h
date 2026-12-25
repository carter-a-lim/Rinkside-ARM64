#pragma once
#include <cstdint>
#include <string>
#include <vector>

// The two team records a HUT or GM Connected match is played with, from a player's copy to the spectators'.
namespace nhl::observer {

// From the game's attributes: its teams are its players' cards or its league's, which no other copy can build.
void NoteOwnTeams(bool own);

// StartMatch on a player's copy: the first player's sends both records to the relay.
void SendTeamRecords(uint8_t* base);

// Stream thread: what the relay passed on (frame 7); empty for a new stream.
void KeepTeamRecords(std::vector<uint8_t> packed);

// A spectator's copy: puts them in place of the records it built. False when this match needs them and they have not come.
bool TakeTeamRecords(uint8_t* base, const char* when);

}  // namespace nhl::observer
