#pragma once

#include <cstdint>

struct PPCContext;

namespace nhl::referee {
// Extend the original transition only after capturing a usable stance.
int Deadline(uint8_t* base, int deadline);
// True if this pass has already rendered the announcement.
bool Render(PPCContext& ctx, uint8_t* base);
bool OnCamera();
bool HoldCommentary();
}  // namespace nhl::referee
