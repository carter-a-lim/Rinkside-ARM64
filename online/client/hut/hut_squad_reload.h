// HUT: the running game takes a lineup changed outside it (the F1 menu's HUT page, the website).
#pragma once

#include <cstdint>

struct PPCContext;

namespace nhl::hut_squad {

// The server's lineup is newer than the game's: the game asks for it again, as soon as no match is on. Any thread.
void Reload();

// Around the game's handling of a squadLoadActive reply (the hook in auction_prices.cpp): the screens' lineup is the one just read.
void BeforeRead();
void AfterRead(PPCContext& from, uint8_t* base);

}  // namespace nhl::hut_squad
