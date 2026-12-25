// The gamertags over the humans' skaters, once somebody joins mid-match.
//
// A match draws its twelve tags while it loads (sub_8361B998, for the two lineups' six entries each), with a
// table from a human's id (lineup entry +0x1D) to the entry whose tag is drawn (owner +6264). A joiner's copy
// loads as a spectator's, whose lineups have no ids: every id led to entry 0, and each team's humans all wore
// its centre's tag. On the players' copies the entry a joiner takes had no human, so no tag, when they loaded.
// So once a match has a joiner, the table is set (an id is the entry, plus 6 for the other team: midjoin.cpp
// Give), and an entry whose human is not the tag's gets the tag drawn again, as the load draws one: on the
// CPU, into the entry's own texture.
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/observer.h"

REX_EXTERN(__imp__sub_8361CF70);
REX_EXTERN(__imp__sub_8361A4D8);

namespace {

constexpr uint32_t kGameData = 0x83BFE99C, kEntry = 48, kEntryId = 0x1D;
// The tags' owner (sub_8361DFA0): +12 the font, +20 its face, +4824 the tags' text layouts (120 bytes each),
// +6264 the table, +6320 the names (17 bytes each), +6684 the textures; all by team * 6 + entry.
constexpr uint32_t kFont = 12, kFace = 20, kLayouts = 4824, kTable = 6264, kNames = 6320, kTextures = 6684;
constexpr uint32_t kLayout = 120, kName = 17, kScale = 0x83B0AF2C;

std::atomic<uint32_t> g_owner{0}, g_device{0}, g_target{0};  // as the load's drawing had them

PPCContext Frame(PPCContext& ctx, uint8_t* base) {
  PPCContext c = ctx;
  c.r1.u64 = (ctx.r1.u32 - 0x200) & ~0xFu;
  REX_STORE_U32(c.r1.u32, ctx.r1.u32);
  return c;
}

std::string Text(uint8_t* base, uint32_t at) {
  std::string s;
  for (uint32_t i = 0; i < 16 && REX_LOAD_U8(at + i); ++i) s += char(REX_LOAD_U8(at + i));
  return s;
}

// sub_8361B998's steps for one tag, then sub_8361CF70's.
void Draw(PPCContext& ctx, uint8_t* base, uint32_t owner, uint32_t index, const std::string& name) {
  const uint32_t layout = owner + kLayouts + kLayout * index, cached = owner + kNames + kName * index;
  const uint32_t texture = REX_LOAD_U32(owner + kTextures + 4 * index), font = REX_LOAD_U32(owner + kFont);
  std::memset(REX_RAW_ADDR(cached), 0, kName);
  std::memcpy(REX_RAW_ADDR(cached), name.data(), name.size());
  if (!texture || !font) return;
  PPCContext c = Frame(ctx, base);
  if (const uint32_t had = REX_LOAD_U32(layout + 104)) {
    c.r3.u64 = font;
    c.r4.u64 = had;
    c.r5.u64 = layout;
    sub_83612E20(c, base);
  }
  REX_STORE_U32(layout, REX_LOAD_U32(owner + kFace));
  REX_STORE_U32(layout + 4, 0);
  REX_STORE_U32(layout + 8, REX_LOAD_U32(kScale));
  REX_STORE_U32(layout + 12, 255);
  std::memcpy(REX_RAW_ADDR(layout + 44), REX_RAW_ADDR(cached), kName);
  c = Frame(ctx, base);
  c.r3.u64 = font;
  c.r4.u64 = layout;
  sub_8361A2A8(c, base);
  const uint32_t laid_out = c.r3.u32;
  REX_STORE_U32(layout + 104, laid_out);
  if (!laid_out) return;
  c = Frame(ctx, base);
  const uint32_t into = c.r1.u32 + 0x80;
  REX_STORE_U32(into, texture);
  c.r3.u64 = into;
  c.r4.u64 = g_device.load();
  c.r5.u64 = g_target.load();
  c.r6.u64 = laid_out;
  c.r7.u64 = layout + 20;
  c.r8.u64 = 1;
  sub_8361C490(c, base);
  REXLOG_INFO("[midjoin] name tag of team {} entry {} drawn for its new human", index / 6, index % 6);
}

// A spectator's copy has no ids (0xFF): all its humans shared one label record (sub_83665BC0's, by id), which
// drew the last one's surname under each and never came to a gamertag. Each gets an id of their own, as
// midjoin.cpp Give writes them for a joiner; every frame, as players come and go.
void NumberHumans(uint8_t* base, uint32_t gd) {
  for (uint32_t index = 0; index < 12; ++index) {
    const uint32_t lineup = REX_LOAD_U32(gd + 0x68 + 4 * (index / 6)), at = lineup + kEntry * (index % 6);
    if (!lineup || REX_LOAD_U32(at) == 0xFFFFFFFFu || REX_LOAD_U8(at + kEntryId) == index) continue;
    REX_STORE_U8(at + kEntryId, uint8_t(index));
  }
}

}  // namespace

// Render thread, before a frame's models are updated (midjoin_pro.cpp).
void nhl::midjoin::RefreshTags(PPCContext& ctx, uint8_t* base) {
  const uint32_t owner = g_owner.load(), gd = REX_LOAD_U32(kGameData);
  if (gd && nhl::observer::On() && !Playing()) NumberHumans(base, gd);
  if (!owner || !gd || (!nhl::observer::On() && !AnyJoined())) return;
  for (uint32_t id = 0; id < 12; ++id)
    if (REX_LOAD_U32(owner + kTable + 4 * id) != id % 6) REX_STORE_U32(owner + kTable + 4 * id, id % 6);
  for (uint32_t index = 0; index < 12; ++index) {
    const uint32_t lineup = REX_LOAD_U32(gd + 0x68 + 4 * (index / 6)), at = lineup + kEntry * (index % 6);
    if (!lineup || REX_LOAD_U32(at) == 0xFFFFFFFFu) continue;
    const std::string name = Text(base, at + 4);
    if (!name.empty() && name != Text(base, owner + kNames + kName * index)) return Draw(ctx, base, owner, index, name);
  }
}

// Draws the queued tags and names (r3 their owner) while the match loads.
extern "C" REX_FUNC(sub_8361CF70) {
  g_device = ctx.r4.u32;
  g_target = REX_LOAD_U32(ctx.r5.u32);
  const uint32_t owner = ctx.r3.u32;
  __imp__sub_8361CF70(ctx, base);
  g_owner = ctx.r3.u32 & 0xFF ? owner : 0;  // 1: all drawn
}

// Lets them go.
extern "C" REX_FUNC(sub_8361A4D8) {
  g_owner = 0;
  __imp__sub_8361A4D8(ctx, base);
}
