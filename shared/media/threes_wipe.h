#pragma once
#include <cstdint>

namespace nhl::arcade {
// 8278AE90 (job thread) and 8278AFD8 (inline) set descriptor+84 immediately
// after publishing. Read the incoming index, not the recycled slot's old one.
inline int MovieFrame(const auto& ctx) {
  if (uint32_t(ctx.lr) == 0x8278AF8C) return ctx.r28.s32;
  if (uint32_t(ctx.lr) == 0x8278B1E0) return ctx.r30.s32;
  return -1;
}
void DrawThreesWipe(uint8_t* base, uint32_t descriptor, int frame);
}  // namespace nhl::arcade
