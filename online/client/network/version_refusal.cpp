// Blaze refuses a new game with GAMEMANAGER_ERR_GAME_PROTOCOL_VERSION_MISMATCH when the player's
// slot is draining (a blue/green deploy) or the game is outdated (online/blazeserver/Slots.cs
// RefuseNewGame), or the game's protocol version differs (GameManager.cs join). The game has no
// text of its own for it: Create Session shows its generic failure, OSDK_A_R30 ("The RinkSide
// servers are not available at this time..."), which is also what a real outage or lost
// connection shows (sub_82E9C778, every online screen). So the swap is keyed on the error code:
// the OSDK's Blaze callbacks note the refusal, and the front end's next lookup of the failure
// text that callback leads to gets RS_VERSION_OUT_OF_SYNC instead (tools/content/spectate_texts.py).
//
//   reset dedicated server (Team Play's Create Session): sub_82EB9208(cb, error) ->
//       EVENT_CREATEGAME_FAILURE -> ltxt("OSDK_A_R30") (online/core/matchmaking framework.big)
//   create game: sub_82E651C8 / sub_82E64230(cb, error), the same event and text
//   matchmaking: sub_82E63B88(cb, error) -> EVENT_MATCHUP_FAILURE -> ltxt("OSDK_QM_NO_OPPS")
//   join:        sub_82E78330(.., r6 = error) -> "OSDK_GAME_UNAVAILABLE"
// Only the reset path is seen in a run (otp_match.ps1 -SwitchAt); the others are read from the
// code. A callback that is not a game one never gets this error, so noting it is harmless.
//
// The lookup is ION_Localization.LocalizeString (sub_826F3830): it reads its key with
// sub_826EF6F8(0) and hands the text to the scripts with sub_826EAF48(&string). While a swap is
// on, the first returns the RS_ key.
//
// The same way "YourOpponentHasLeftTheMatch" ("You have lost your connection to the other player(s)") becomes
// RS_OPPONENTS_LEFT when a Team Play match ended because the other side has no humans left
// (nhl::midjoin::OpponentsLeft), and RS_WATCH_ENDED on a spectator's copy (nhl::observer::WatchEnded). For these and every other RS_ key this install's text files lack (the localizer then gives an empty text; seen in a run), the second gets the English text
// (rs_texts.h). Front-end only: nothing in the sim.

#include <atomic>
#include <chrono>
#include <cstring>
#include <iterator>
#include <utility>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/network/rs_texts.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/observer.h"

namespace {

constexpr uint32_t kProtocolVersionMismatch = 0x000A0004;  // (error 10 << 16) | GameManager (4)
constexpr char kKey[] = "RS_VERSION_OUT_OF_SYNC";
// The failure popup follows the callback within a frame or two; a refusal nobody showed must
// not turn a later real outage into this text.
constexpr int64_t kWindowMs = 10000;

std::atomic<int64_t> g_refused_at{0};  // steady clock ms of the last refusal, 0: none
thread_local uint32_t g_swap_key = 0;    // inside a LocalizeString whose text is swapped: the key it gets instead
thread_local int g_text = -1;           // inside a LocalizeString of this one of our texts

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch()).count();
}

void NoteError(uint32_t error, const char *where) {
  if (error != kProtocolVersionMismatch) return;
  g_refused_at.store(NowMs(), std::memory_order_relaxed);
  REXLOG_INFO("[version] {} refused: GAMEMANAGER_ERR_GAME_PROTOCOL_VERSION_MISMATCH", where);
}

bool GuestEquals(uint8_t *base, uint32_t at, const char *text) {
  for (size_t i = 0;; ++i) {
    const char c = char(REX_LOAD_U8(at + uint32_t(i)));
    if (c != text[i]) return false;
    if (!c) return true;
  }
}

// Guest copies of the key and the English text, made once.
uint32_t GuestText(const char *text, size_t size) {
  const uint32_t p = REX_KERNEL_MEMORY()->SystemHeapAlloc(uint32_t(size));
  if (p) std::memcpy(REX_KERNEL_MEMORY()->TranslateVirtual<uint8_t *>(p), text, size);
  return p;
}
uint32_t KeyVa() { static const uint32_t va = GuestText(kKey, sizeof kKey); return va; }
constexpr char kOpponentsLeft[] = "RS_OPPONENTS_LEFT";
uint32_t OpponentsLeftVa() { static const uint32_t va = GuestText(kOpponentsLeft, sizeof kOpponentsLeft); return va; }
constexpr char kWatchEnded[] = "RS_WATCH_ENDED";
uint32_t WatchEndedVa() { static const uint32_t va = GuestText(kWatchEnded, sizeof kWatchEnded); return va; }
uint32_t EnglishVa(int i) {  // front end thread
  static uint32_t va[std::size(nhl::online::kRsTexts)] = {};
  const char *text = nhl::online::kRsTexts[i].english;
  if (!va[i]) va[i] = GuestText(text, std::strlen(text) + 1);
  return va[i];
}

// Which of our texts the guest string names, or -1.
int TextOf(uint8_t *base, uint32_t key) {
  if (REX_LOAD_U8(key) != 'R' || REX_LOAD_U8(key + 1) != 'S' || REX_LOAD_U8(key + 2) != '_') return -1;
  for (size_t i = 0; i < std::size(nhl::online::kRsTexts); ++i)
    if (GuestEquals(base, key, nhl::online::kRsTexts[i].key)) return int(i);
  return -1;
}

}  // namespace

REX_EXTERN(__imp__sub_82EB9208);
extern "C" REX_FUNC(sub_82EB9208) {
  NoteError(ctx.r4.u32, "reset dedicated server");
  __imp__sub_82EB9208(ctx, base);
}

REX_EXTERN(__imp__sub_82E651C8);
extern "C" REX_FUNC(sub_82E651C8) {
  NoteError(ctx.r4.u32, "create game");
  __imp__sub_82E651C8(ctx, base);
}

REX_EXTERN(__imp__sub_82E64230);
extern "C" REX_FUNC(sub_82E64230) {
  NoteError(ctx.r4.u32, "create game");
  __imp__sub_82E64230(ctx, base);
}

REX_EXTERN(__imp__sub_82E63B88);
extern "C" REX_FUNC(sub_82E63B88) {
  NoteError(ctx.r4.u32, "matchmaking");
  __imp__sub_82E63B88(ctx, base);
}

REX_EXTERN(__imp__sub_82E78330);
extern "C" REX_FUNC(sub_82E78330) {
  NoteError(ctx.r6.u32, "join game");
  __imp__sub_82E78330(ctx, base);
}

REX_EXTERN(__imp__sub_826EF6F8);
REX_EXTERN(__imp__sub_826EAF48);
REX_EXTERN(__imp__sub_826F3830);
namespace {
void Swapped(PPCContext& ctx, uint8_t* base, uint32_t key) {
  g_swap_key = key;
  g_text = TextOf(base, key);
  __imp__sub_826F3830(ctx, base);
  g_swap_key = 0;
  g_text = -1;
}
}  // namespace
extern "C" REX_FUNC(sub_826F3830) {
  // sub_826EF6F8 only reads the scripts' argument stack; it clobbers volatile registers only.
  const uint64_t r3 = ctx.r3.u64;
  ctx.r3.u64 = 0;
  __imp__sub_826EF6F8(ctx, base);
  const uint32_t key = ctx.r3.u32;
  ctx.r3.u64 = r3;
  const int64_t at = g_refused_at.load(std::memory_order_relaxed);
  if (key && at && NowMs() - at <= kWindowMs) {
    for (const char *generic : {"OSDK_A_R30", "OSDK_QM_NO_OPPS", "OSDK_GAME_UNAVAILABLE"}) {
      if (!GuestEquals(base, key, generic) || !KeyVa()) continue;
      g_refused_at.store(0, std::memory_order_relaxed);
      REXLOG_INFO("[version] {} -> {}", generic, kKey);
      Swapped(ctx, base, KeyVa());
      return;
    }
  }
  const bool won = nhl::midjoin::OpponentsLeft(), watched = nhl::observer::WatchEnded();
  if (key && (won || watched) && GuestEquals(base, key, "YourOpponentHasLeftTheMatch")) {
    if (const uint32_t va = won ? OpponentsLeftVa() : WatchEndedVa()) {
      REXLOG_INFO("[texts] YourOpponentHasLeftTheMatch -> {}", won ? kOpponentsLeft : kWatchEnded);
      Swapped(ctx, base, va);
      return;
    }
  }
  g_text = key ? TextOf(base, key) : -1;
  __imp__sub_826F3830(ctx, base);
  g_text = -1;
}

// The key LocalizeString looks up.
extern "C" REX_FUNC(sub_826EF6F8) {
  if (g_swap_key) {
    ctx.r3.u64 = g_swap_key;
    return;
  }
  __imp__sub_826EF6F8(ctx, base);
}

// The looked-up text (r3 = its string; +0 the characters) to the scripts: the English text when
// the localizer found nothing (empty, or the key itself).
extern "C" REX_FUNC(sub_826EAF48) {
  const uint32_t string = ctx.r3.u32;
  const uint32_t text = g_text >= 0 ? REX_LOAD_U32(string) : 0;
  if (!text || (REX_LOAD_U8(text) && !GuestEquals(base, text, nhl::online::kRsTexts[g_text].key)) || !EnglishVa(g_text)) {
    __imp__sub_826EAF48(ctx, base);
    return;
  }
  static bool said[std::size(nhl::online::kRsTexts)] = {};
  if (!std::exchange(said[g_text], true))
    REXLOG_INFO("[texts] {} is not in this install's text files: English", nhl::online::kRsTexts[g_text].key);
  REX_STORE_U32(string, EnglishVa(g_text));
  __imp__sub_826EAF48(ctx, base);
  REX_STORE_U32(string, text);  // the string frees its own buffer later
}
