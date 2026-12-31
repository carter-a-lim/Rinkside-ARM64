#pragma once
#include <cstdint>
#include <vector>

namespace nhl::rosters {
// Only for a disposable in-memory copy, before the game computes its roster version.
bool RefreshSkaterOveralls(std::vector<uint8_t>& roster);
}
