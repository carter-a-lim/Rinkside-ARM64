// What the skaters carry over a faceoff and no checkpoint holds: the same on every copy from there on.
#pragma once

#include <cstdint>

struct PPCContext;

namespace nhl::observer {

// Makes every agent like one the game has just made. On every copy, right after a faceoff's restore.
void RenewAiAgents(PPCContext& ctx, uint8_t* base);
// The skaters stop counting the events so far (event_memory.cpp).
void ForgetEvents(uint8_t* base);

}  // namespace nhl::observer
