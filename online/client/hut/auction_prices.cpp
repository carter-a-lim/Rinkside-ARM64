// HUT: the Auction Assistant's prices (AVG. PRICE, LAST PRICE SOLD, RARITY RATING, AVAILABILITY) of a
// card already seen this session. The server's replies that show cards bring their market data (AHST,
// a list of Blaze::CardHouse::AHCardData), and the game writes it into that reply's own card records.
// The panel (sub_82F7E030) reads another copy, the card cache's entry (sub_82F99770), made the first
// time a card is drawn and never refreshed: a card seen before its prices came (an active jersey, logo
// or arena, a line's player), or again after a sale, kept its old "N/A".
//
// The latest market data of each card type (DBID) is kept as any reply brings it, and put into a card's
// cache entry whenever the game looks the entry up. Nothing else of the entry changes; a card without
// kept data (an older server) is left alone. Front end only: a match reads none of it.
#include <array>
#include <cstdint>
#include <mutex>
#include <unordered_map>

#include <rex/hook.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"

#include "online/client/hut/hut_squad_reload.h"

REX_EXTERN(__imp__sub_82FAB9E8);
REX_EXTERN(__imp__sub_82FACC40);
REX_EXTERN(__imp__sub_82FAB248);
REX_EXTERN(__imp__sub_82FA9E50);
REX_EXTERN(__imp__sub_82F99770);

namespace {
// AHCardData: +8 the DBID, +12..+56 twelve u32 (CAP CLP CHP BAP BLP BHP SAP SLP SHP AHAT AHLS AHAS),
// +60 AHRR (u8). A card record holds the same thirteen as u32 from +552, its DBID at +608.
constexpr uint32_t kMarketWords = 13;
constexpr uint32_t kEntryRecord = 8;  // a cache entry's record, after its header
constexpr uint32_t kRecordMarket = 552;
constexpr uint32_t kRecordDbId = 608;

std::mutex g_mutex;
std::unordered_map<uint32_t, std::array<uint32_t, kMarketWords>> g_market;

// An AHST list (a guest vector of AHCardData pointers: begin +4, end +8).
void Keep(uint8_t* base, uint32_t list) {
  const uint32_t begin = REX_LOAD_U32(list + 4), end = REX_LOAD_U32(list + 8);
  if (!begin || end <= begin || end - begin > 4 * 4096) return;
  std::lock_guard lock(g_mutex);
  for (uint32_t at = begin; at < end; at += 4) {
    const uint32_t card = REX_LOAD_U32(at);
    if (!card) continue;
    auto& market = g_market[REX_LOAD_U32(card + 8)];
    for (uint32_t w = 0; w + 1 < kMarketWords; ++w) market[w] = REX_LOAD_U32(card + 12 + 4 * w);
    market[kMarketWords - 1] = REX_LOAD_U8(card + 60);
  }
}
}  // namespace

// The replies' handlers: (reply, error, job, card manager).
extern "C" REX_FUNC(sub_82FAB9E8) {  // stickerBookSearch (802)
  if (ctx.r3.u32) Keep(base, ctx.r3.u32 + 56);
  __imp__sub_82FAB9E8(ctx, base);
}

extern "C" REX_FUNC(sub_82FACC40) {  // viewCards (402)
  if (ctx.r3.u32 && !ctx.r4.u32) Keep(base, ctx.r3.u32 + 56);
  __imp__sub_82FACC40(ctx, base);
}

extern "C" REX_FUNC(sub_82FAB248) {  // squadLoadActive (711)
  const bool read = ctx.r3.u32 && !ctx.r4.u32;
  if (read) Keep(base, ctx.r3.u32 + 528);
  nhl::hut_squad::BeforeRead();
  __imp__sub_82FAB248(ctx, base);
  if (read) nhl::hut_squad::AfterRead(ctx, base);
}

// getDeckInfo (301): finds one card record's data in the list.
extern "C" REX_FUNC(sub_82FA9E50) {
  if (ctx.r3.u32) Keep(base, ctx.r3.u32);
  __imp__sub_82FA9E50(ctx, base);
}

// A card's cache entry, by card id.
extern "C" REX_FUNC(sub_82F99770) {
  __imp__sub_82F99770(ctx, base);
  const uint32_t entry = ctx.r3.u32;
  if (!entry) return;
  const uint32_t record = entry + kEntryRecord;
  std::lock_guard lock(g_mutex);
  const auto it = g_market.find(REX_LOAD_U32(record + kRecordDbId));
  if (it == g_market.end()) return;
  for (uint32_t w = 0; w < kMarketWords; ++w)
    REX_STORE_U32(record + kRecordMarket + 4 * w, it->second[w]);
}
