#pragma once
#include <cstdint>
#include <string>
#include <string_view>

namespace nhl::threes {
bool Selecting();
bool Active();
int Difficulty();
int Target();
bool MoneyPuck();
bool WinByTwo();
// One movie per dressed player on each side. Apt caches by movie URL.
inline constexpr unsigned kPortraitsPerSide = 20;
std::string PortraitSource(unsigned slot);
bool HasCardArt(const std::string& stem);
void Menu(std::string_view event);
bool TakeText(std::string& text);
void PrepareTeam(uint8_t* base, unsigned team, uint32_t record);
int Skater(uint8_t* base, int team, int slot);
} // namespace nhl::threes
