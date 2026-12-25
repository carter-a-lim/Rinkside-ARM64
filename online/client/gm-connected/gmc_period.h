#pragma once
#include <cstdint>

namespace nhl::online {
// Adds the longer schedule periods to the league settings (gmc_period.cpp). Once, before the game starts: the image
// is in guest memory.
void AddGmcPeriods(uint8_t* base);
}  // namespace nhl::online
