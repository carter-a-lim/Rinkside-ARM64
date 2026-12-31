// Both teams' lines and who the lineup manager holds, for the faceoff checkpoint (team_lines.cpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nhl::midjoin {

using TeamLines = std::vector<uint8_t>;  // empty: none
constexpr size_t kTeamLinesSize = 2 * 2 * 464 + 208;

TeamLines ReadTeamLines(uint8_t* base);
// At a faceoff's restore, on every copy. Logs what was different here.
void TakeTeamLines(uint8_t* base, const TeamLines& lines, uint32_t x);

}  // namespace nhl::midjoin
