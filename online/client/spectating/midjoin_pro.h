// A mid-match joiner's own player: his EASHL build, ratings and look, in place of the CPU skater he
// takes over (documentation/online/mid-match-join.md, "The joiner's own player"; midjoin_pro.cpp).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct PPCContext;

namespace nhl::midjoin {

// CreatedPlayer's player as the lobby's packets carry it (sub_83216E30).
constexpr size_t kProSize = 556;

// One player put in during the match: team, roster index in it, and the player.
struct SeatedPro {
  uint8_t team = 0, roster = 0;
  std::vector<uint8_t> player;
  bool operator==(const SeatedPro&) const = default;
};

// A skater whose human left: the game wrote the default ratings over his roster entry, with these two
// arguments (sub_83149270).
struct LeftSkater {
  uint8_t team = 0, roster = 0, goalie = 0, kept = 0;
  bool operator==(const LeftSkater&) const = default;
};

// This copy's own player for lineup entry `entry` (C, RW, LW, RD, LD, G), from its signed-in
// profile; empty when it has none for it. Sim thread.
std::vector<uint8_t> OwnPro(PPCContext& ctx, uint8_t* base, uint32_t entry);
// The player `join` ("<team>:<lineup entry>:<gamertag>") brings, ahead of the hand-over. Any thread.
void KeepPro(const std::string& join, std::vector<uint8_t> player);
// The hand-over: his player goes into roster place `roster` of the team. Sim thread, same record on
// every copy.
void SeatPro(PPCContext& ctx, uint8_t* base, const std::string& join, uint32_t team, uint32_t roster);
// The skater `join` takes over gets his looks ahead of that, once this copy holds the player he brings and
// nobody is watching the skater (`unseen`): his model takes a while to load. Looks only, so each copy does
// it in its own time. "" or another join: a skater dressed for one that was called off gets his own back.
// Sim thread, any record.
void DressPro(PPCContext& ctx, uint8_t* base, const std::string& join, uint32_t team, uint32_t roster, bool unseen);
// The players seated so far this match, for the faceoff checkpoint, by team and roster index.
std::vector<SeatedPro> SeatedPros();
// The skaters who have the default ratings since their human left, for the checkpoint too.
std::vector<LeftSkater> LeftSkaters();
// The checkpoint's: seats those this copy has not, or has differently, then does for its leavers what
// the game did on the players' copies.
void AgreePros(PPCContext& ctx, uint8_t* base, const std::vector<SeatedPro>& pros, const std::vector<LeftSkater>& left);
void ResetPros();

}  // namespace nhl::midjoin
