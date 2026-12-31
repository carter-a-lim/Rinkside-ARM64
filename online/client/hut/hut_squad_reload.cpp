// HUT: the game reads its squad (squadLoadActive, 711) on entering the hub and My Team, keeps it in memory and saves it whole
// (squadSave, 708). A lineup changed on the website or in the F1 menu meanwhile makes the server refuse that save
// (documentation/servers/zamboni-hut.md, "The website's HUT tab"). The game then asks for its squad again by itself.
//
// The game has the squad twice: the reply handler (sub_82FAB248) fills the card manager's, and the screens draw and save the roster
// manager's. Only the load the scripts ask for (sub_82FB58C0) copies the one to the other (sub_82FAE3F8); the hub's does not, as EA's
// server never had a newer lineup than the game. So every other load of the player's own squad is followed by that copy here.
#include "online/client/hut/hut_squad_reload.h"

#include <atomic>
#include <cstring>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"

#include "online/client/match/session_state.h"
#include "online/client/social/chat.h"
#include "shared/runtime/guest_memory.h"

REX_EXTERN(__imp__sub_82FBAE98);
REX_EXTERN(__imp__sub_82FAB5A8);
REX_EXTERN(__imp__sub_82996650);
REX_EXTERN(__imp__sub_82FAE3F8);

namespace {
std::atomic<bool> g_known{false};   // the game has read its squad this session: it has something to replace
std::atomic<bool> g_wanted{false};

bool g_copied = false;  // the reply being handled has reached the roster manager

constexpr uint32_t kSquads = 0x83C1C298;   // the scripts' FUT_SquadManagement
constexpr uint32_t kOnline = 0x83BFDB70;  // the online services; [+4]() has the card manager at [+560]()

uint32_t VCall(PPCContext& ctx, uint8_t* base, uint32_t object, uint32_t offset) {
  if (!object) return 0;
  ctx.r3.u64 = object;
  const uint32_t fn = REX_LOAD_U32(REX_LOAD_U32(object) + offset);
  REX_CALL_INDIRECT_FUNC(fn);
  return ctx.r3.u32;
}

void Ask(PPCContext& from, uint8_t* base) {
  static const uint32_t own = nhl::guest::GuestAlloc(8);  // a squad id: -1 is the player's own active one
  if (!own) return;
  rex::CallFrame call(from);
  const uint32_t manager = VCall(call.ctx, base, VCall(call.ctx, base, REX_LOAD_U32(kOnline), 4), 560);
  if (!manager) return;
  REX_STORE_U64(own, ~0ull);
  call.ctx.r3.u64 = manager;
  call.ctx.r4.u64 = own;
  call.ctx.r5.u64 = 0;  // nobody waits for it
  call.ctx.r6.u64 = 0;
  __imp__sub_82FBAE98(call.ctx, base);
  // 16385: ten requests are under way already; the next step tries again.
  g_wanted = call.ctx.r3.u32 == 16385;
  REXLOG_INFO("[hut] the lineup changed outside the game: asked for it again ({:#x})", call.ctx.r3.u32);
}
}  // namespace

void nhl::hut_squad::Reload() { g_wanted = true; }

void nhl::hut_squad::BeforeRead() { g_copied = false; }

void nhl::hut_squad::AfterRead(PPCContext& from, uint8_t* base) {
  if (g_copied || nhl::chat::InMatch() || nhl::online::detail::MatchActive()) return;
  const uint32_t squads = REX_LOAD_U32(kSquads);
  if (!squads) return;
  // The copy ends with the event of the scripts' own load, by its name at +148 (begin, end). Nobody asked for this one: My Team
  // listens for a name of ours and draws itself again (hut_lineup_assets.inc rsReread), and a load the scripts are waiting for still
  // gets its own.
  static constexpr char kEvent[] = "EVENT_RS_LINEUP_READ";
  static const uint32_t name = nhl::guest::GuestAlloc(sizeof(kEvent));
  if (!name) return;
  std::memcpy(REX_RAW_ADDR(name), kEvent, sizeof(kEvent));
  const uint32_t begin = REX_LOAD_U32(squads + 148), end = REX_LOAD_U32(squads + 152);
  REX_STORE_U32(squads + 148, name);
  REX_STORE_U32(squads + 152, name + sizeof(kEvent) - 1);
  rex::CallFrame call(from);
  call.ctx.r3.u64 = squads + 12;
  __imp__sub_82FAE3F8(call.ctx, base);
  REX_STORE_U32(squads + 148, begin);
  REX_STORE_U32(squads + 152, end);
}

// The card manager's squad to the roster manager, after the scripts' load (their object + 12). Nothing when it isn't the player's own.
extern "C" REX_FUNC(sub_82FAE3F8) {
  g_copied = true;
  __imp__sub_82FAE3F8(ctx, base);
}

// LoadActiveSquad(card manager, squad id, callback, its argument).
extern "C" REX_FUNC(sub_82FBAE98) {
  g_known = true;
  g_wanted = false;
  __imp__sub_82FBAE98(ctx, base);
}

// squadSave's reply (reply, error, job, card manager).
extern "C" REX_FUNC(sub_82FAB5A8) {
  if (ctx.r4.u32) {
    REXLOG_INFO("[hut] the lineup wasn't saved ({:#x})", ctx.r4.u32);
    nhl::hut_squad::Reload();
  }
  __imp__sub_82FAB5A8(ctx, base);
}

// The menus' step: the thread their scripts load and save the squad on.
extern "C" REX_FUNC(sub_82996650) {
  if (g_wanted.load(std::memory_order_relaxed) && g_known && !nhl::chat::InMatch() && !nhl::online::detail::MatchActive()) Ask(ctx, base);
  __imp__sub_82996650(ctx, base);
}
