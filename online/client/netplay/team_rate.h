// Team matches: the input schedule hears each relay round (team_rate.cpp). Called around the
// round parser sub_82583288 (hooked in probe.cpp); nothing happens outside a team match's play.
#pragma once

#include <cstdint>

namespace nhl::team_rate {

struct Round {
  bool on = false, under_way = false;
  uint32_t offset = 0, next_mine = 0;
};
Round BeforeRound(uint8_t* base, uint32_t dist);
void AfterRound(uint8_t* base, uint32_t dist, const Round& before);  // only when a round was read

}  // namespace nhl::team_rate
