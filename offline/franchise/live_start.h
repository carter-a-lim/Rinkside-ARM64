#pragma once
#include <cstdint>
#include <string>
#include <string_view>

struct PPCContext;
namespace nhl::live {
struct Card {
  std::string title, detail;
  int progress = -1;  // percentage when covering the screen
};
Card Current();
bool OnlineRosterActive();
bool FilterPad(unsigned user, uint16_t buttons);
void RememberRoster(PPCContext&, uint8_t*);
void Screen(PPCContext&, uint8_t*, std::string_view);
void NewLeague();
void BeforeLeagueLoad(PPCContext&, uint8_t*);
}  // namespace nhl::live
