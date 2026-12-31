#pragma once

#include <cstdint>
#include <cstdlib>
#include "generated/default/nhllegacy_init.h"
#include "online/client/gm-connected/gmc32.h"

namespace nhl::rosters {
inline const bool kFastScans = [] {
  const char* value = std::getenv("NHL_ROSTER_FAST_SCAN");
  return !std::getenv("NHL_ONLINE") && (!value || *value != '0');
}();

// Before a career is open only the roster marker is set. A 32-team
// connected league must not opt in via that marker.
inline bool FastScansEnabled() {
  return kFastScans && (nhl_gmc32 ? nhl_gmc32_offline : nhl_gmc32_roster_ready());
}

// T3DB sub_8279BE00 uses the low half of the operator word (high bits
// are flags), a table slot, a field number and a packed, big-endian value.
// Only skip misses for slot 0, unsigned field = literal. Also recognize
// that comparison as the first term of a pair joined by AND (sub_8279AE00).
inline bool IsEquality(uint8_t* base, uint32_t expr) {
  return expr && REX_LOAD_U32(expr) == 6 && REX_LOAD_U32(expr + 16) == 3 &&
         REX_LOAD_U32(expr + 8) == 0 && (REX_LOAD_U32(expr + 32) & 0xffff) == 3;
}

// Leave matches, the deletion check on candidates, and the final row
// (including end-of-table status) to the original iterator. No record
// pointers or search results survive a call back into the game.
inline uint32_t NextCandidate(uint8_t* base, uint32_t table, uint32_t expr, uint32_t row) {
  if (!expr) return row;
  if (REX_LOAD_U32(expr) == 11 && REX_LOAD_U32(expr + 16) == 11 &&
      (REX_LOAD_U32(expr + 32) & 0xffff) == 9 && IsEquality(base, REX_LOAD_U32(expr + 24)))
    expr = REX_LOAD_U32(expr + 8);
  if (!IsEquality(base, expr)) return row;
  const uint32_t field = table + 84 + (REX_LOAD_U32(expr + 12) & 255) * 16;
  const uint32_t bits = REX_LOAD_U32(field + 12);
  if (REX_LOAD_U32(field) != 3 || !bits || bits > 32) return row;
  const uint32_t count = REX_LOAD_U16(table + 76);
  const uint32_t stride = REX_LOAD_U32(table + 12);
  const uint32_t bit = REX_LOAD_U32(field + 4);
  const uint32_t value = REX_LOAD_U32(expr + 24);
  const uint32_t records = REX_LOAD_U32(table + 56);
  const uint32_t offset = (bit / 32) * 4;
  if (stride < 4 || uint64_t(bit) + bits > uint64_t(stride) * 8) return row;
  for (; row + 1 < count; ++row) {
    const uint64_t word = REX_LOAD_U64(records + row * stride + offset);
    if (((word << (bit & 31)) >> (64 - bits)) == value) break;
  }
  return row;
}

inline void FilterResults(PPCContext& ctx, uint8_t* base) {
  if (!FastScansEnabled()) return;
  const uint32_t table = REX_LOAD_U32(ctx.r31.u32 + 8);
  if (table != REX_LOAD_U32(ctx.r29.u32)) return;
  ctx.r30.u64 = NextCandidate(base, table, REX_LOAD_U32(ctx.r29.u32 + 8), ctx.r30.u32);
  ctx.r4.u64 = ctx.r30.u64;
}

// The first-row search tests only the full predicate at +48. It reads
// the row again from the cursor when it evaluates that predicate.
inline void FilterFirst(PPCContext& ctx, uint8_t* base) {
  if (!FastScansEnabled() || ctx.r29.u32) return;
  const uint32_t cursor = ctx.r31.u32;
  const uint32_t row = NextCandidate(base, REX_LOAD_U32(cursor + 8),
                                     REX_LOAD_U32(cursor + 48), ctx.r10.u32);
  if (row != ctx.r10.u32) {
    REX_STORE_U16(ctx.r28.u32, uint16_t(row));
    ctx.r10.u64 = row;
  }
}

// Subsequent searches test a local predicate at +128 first, if present.
// The guest increments the previous row immediately after this hook.
inline void FilterCursor(PPCContext& ctx, uint8_t* base) {
  if (!FastScansEnabled() || ctx.r27.u32 || ctx.r10.u32 >= 65534) return;
  const uint32_t cursor = ctx.r31.u32;
  uint32_t expr = REX_LOAD_U32(cursor + 128);
  if (!expr) expr = REX_LOAD_U32(cursor + 48);
  ctx.r10.u64 = NextCandidate(base, REX_LOAD_U32(cursor + 8), expr, ctx.r10.u32 + 1) - 1;
}
}  // namespace nhl::rosters
