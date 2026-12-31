// EASHL 3 on 3: three skaters and a goalie a side, the whole game (a lobby Team Play session made
// with Skaters 3, online/client/lobby/session_settings.cpp, or a 3 on 3 club match,
// online/client/lobby/club_format.cpp; documentation/online/eashl-3v3.md).
//
// The strength itself is the NHL's 3 on 3 overtime (shared/gameplay/overtime.cpp): three each, and a penalty
// gives the other team an extra skater. Here only the mode: every copy of a match decides alike,
// from the Blaze game's attributes (UpdateMatchRules), set in the lobby before the puck drops.
// NHL_3V3=1 forces it (dev, any mode).

#include <atomic>
#include <cstdlib>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/network/online.h"

#include "offline/threes/lineup.inc"

namespace {

enum class Session { Standard, Three, Arcade };
std::atomic<Session> g_session{Session::Standard};

bool Forced() {
  static const bool on = [] { const char *v = std::getenv("NHL_3V3"); return v && *v == '1'; }();
  return on;
}

// Standard Drop-In 3v3 uses the outdoor rink. Arcade keeps its own ice and boards.
bool Outdoors() { return !nhl::online::ArcadeThrees() && nhl::online::ThreeOnThree() && nhl::online::OnlineGameMode() != 5; }

}  // namespace

namespace nhl::online {

bool ThreeOnThree() { return nhl::threes::Active() || Forced() || g_session.load(std::memory_order_relaxed) != Session::Standard; }

bool ThreeOnThreeOutdoorIce() {
  static const bool off = [] { const char *v = std::getenv("NHL_3V3_OUTDOOR_ICE"); return v && *v == '0'; }();
  return !off && Outdoors();
}

bool ArcadeThrees() { return nhl::threes::Active() || g_session.load(std::memory_order_relaxed) == Session::Arcade; }

void SetThreeOnThreeSession(bool on, bool arcade) {
  const Session next = arcade ? Session::Arcade : on ? Session::Three : Session::Standard;
  if (g_session.exchange(next) != next)
    REXLOG_INFO("[3v3] session: {} skaters a side{}", on ? 3 : 5, arcade ? " (Arcade Threes)" : "");
}

}  // namespace nhl::online

// ION_GameSetup.IsSelectPlayNowOnBoot (sub_832F0240, a bool for the front end's scripts; the game
// reads it only at boot): true in a 3 on 3 session, so Team Play's position check (tools/content/ui_patch.py
// three_on_three_positions) offers C, one D (LD or RD) and one wing.
// In any Team Play session it answers only "3 on 3": the game's own value is a profile setting
// (the setup service's method +104), and passing it through blocked RD and one wing in 5 on 5
// sessions for every player who had it on.
// In an Online Versus game reached through a friend invite it answers "co-op allowed"
// (nhl::online::CoopVersus): the front end's co-op Play a Friend code (online/client/lobby/coop_versus_assets.inc)
// asks it for a side's room and the side switch. The game's own reading at boot is outside any game.
#if !defined(NHL_OFFLINE_ONLY) || defined(__APPLE__)
REX_EXTERN(__imp__sub_832F0240);
extern "C" REX_FUNC(sub_832F0240) {
  // Each room query pairs with one synchronous read on this Apt thread.
  std::string text;
  if (nhl::threes::TakeText(text) || nhl::online::TakeRoomText(text)) {
    // The Apt string constructor copies the bytes before returning.
    ctx.r1.u32 -= 256;
    const uint32_t addr = ctx.r1.u32 + 128;
    if (text.size() > 127) text.clear();
    for (unsigned i=0; i<=text.size(); ++i) REX_STORE_U8(addr+i, text[i]);
    ctx.r3.u32 = addr;
    sub_826EAEE0(ctx, base);
    for (unsigned i=0; i<text.size(); ++i) REX_STORE_U8(addr+i, 0);
    ctx.r1.u32 += 256;
    return;
  }
  if (const int reply = nhl::online::TakeRoomReply(); reply >= 0) {
    ctx.r3.u64 = reply;
    sub_82464AA0(ctx, base);
    return;
  }
  if (!nhl::online::TeamPlayGame()) {
    if (nhl::online::CoopVersus()) {
      static std::atomic<bool> logged{false};
      if (!logged.exchange(true)) REXLOG_INFO("[coop-versus] Play a Friend: both friends may take one side");
      ctx.r3.u64 = 1;
      sub_82464AA0(ctx, base);  // the bool as the scripts' value
      return;
    }
    __imp__sub_832F0240(ctx, base);
    return;
  }
  const bool on = g_session.load(std::memory_order_relaxed) != Session::Standard;
  static std::atomic<int> logged{-1};
  if (logged.exchange(on) != int(on)) {
    // The game's own value, as the native reads it (setup service u32[0x83C1C728], method +104).
    const uint32_t setup = REX_LOAD_U32(0x83C1C728);
    ctx.r3.u64 = setup;
    REX_CALL_INDIRECT_FUNC(REX_LOAD_U32(REX_LOAD_U32(setup) + 104));
    REXLOG_INFO("[3v3] Team Play positions: {} (the game's own setting {})", on ? "C, one D, one wing, G" : "all six",
                ctx.r3.u32 & 0xFF);
  }
  ctx.r3.u64 = on ? 1 : 0;
  sub_82464AA0(ctx, base);  // the bool as the scripts' value
}
#endif

// Outdoors: the rink a game loads is its arena's stadium (sub_836110E8: the game's arena object, game
// *0x83BFE99C + 44, its stadium id at +96; 254 in practice) and the center ice its presentation's logo
// (sub_8369D298 reads game + 124 -> +124, 9999 for none). A 3 on 3 game (not a club match) is played in the Winter
// Classic's outdoor stadium (Heinz Field, rendering/stadium/stadium_700) with the EASHL Arena's center
// ice (centerlogo_510, EASHL's own arena 186).
namespace {
constexpr uint32_t kGame = 0x83BFE99C;
constexpr int32_t kOutdoorStadium = 700, kEashlCenterIce = 510, kPracticeStadium = 254;
}  // namespace

REX_EXTERN(__imp__sub_836110E8);
extern "C" REX_FUNC(sub_836110E8) {
  __imp__sub_836110E8(ctx, base);
  const int32_t stadium = ctx.r3.s32;
  if (!Outdoors() || stadium < 0 || stadium == kPracticeStadium) return;
  if (stadium != kOutdoorStadium) {
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 4) REXLOG_INFO("[3v3] stadium {} -> {} (outdoors)", stadium, kOutdoorStadium);
  }
  ctx.r3.u64 = uint64_t(int64_t(kOutdoorStadium));
}

// sub_8369D298(slot) loads one of the ice pieces' decal textures (sub_8369D700 binds piece i's to
// slot i): 1 the center ice, 3-6 ads (ice_hotspot_0_<id>), 7-18 ads (ice_hotspot_1_<id>). An ad's id is
// the presentation's u16 at look + 2 * (index + 2), index = s32 0x83B1E190[slot] (-1: id 0, the
// blank ad). The outdoor rink draws its frost only where a piece's decal is opaque, so a blank ad
// (see-through ice white) and the center ice's corners showed as clean white rectangles on the
// frosty ice. In an outdoor 3 on 3 game every ad slot takes the blank ad, and shared/filesystem/loose_tree_device.cpp
// serves it and centerlogo_510 opaque, laid onto the ice white.
namespace {
constexpr uint32_t kIceSlotIndex = 0x83B1E190;
constexpr uint32_t kFirstAdSlot = 3, kLastAdSlot = 18;
}  // namespace

REX_EXTERN(__imp__sub_8369D298);
extern "C" REX_FUNC(sub_8369D298) {
  // Keep the dedicated centre logo (1) and stripe (2). Only the ad
  // panels need to sample the clean Threes sheet (0).
  if (nhl::online::ArcadeThrees()) {
    if (ctx.r3.u32 >= kFirstAdSlot) ctx.r3.u64 = 0;
    return __imp__sub_8369D298(ctx, base);
  }
  const uint32_t game = REX_LOAD_U32(kGame);
  const uint32_t look = game ? REX_LOAD_U32(game + 124) : 0;
  if (!look) {
    __imp__sub_8369D298(ctx, base);
    return;
  }
  const uint32_t slot = ctx.r3.u32;
  const bool three = Outdoors();
  uint32_t ad = 0;  // the slot's ad id in the look, when it has one
  if (slot >= kFirstAdSlot && slot <= kLastAdSlot) {
    const int32_t index = int32_t(REX_LOAD_U32(kIceSlotIndex + slot * 4));
    if (index >= 0) ad = look + uint32_t(index + 2) * 2;
  }
  const uint16_t was_ad = ad ? REX_LOAD_U16(ad) : 0;
  // GM Connected's logo slots (online/client/gm-connected/gmc_ice.cpp) and the partner logos (shared/frontend/ice_partners.cpp);
  // on the 3 on 3 outdoor rink every other ad slot the blank ad
  int want = slot >= kFirstAdSlot && slot <= kLastAdSlot ? nhl::online::IceAd(slot, was_ad) : -1;
  if (three && nhl::online::ThreeOnThreeOutdoorIce() && !nhl::online::IsIcePartnerAd(want)) want = 0;
  if (ad && want >= 0) REX_STORE_U16(ad, uint16_t(want));
  const uint16_t was = REX_LOAD_U16(look + 124);
  if (three) REX_STORE_U16(look + 124, uint16_t(kEashlCenterIce));
  __imp__sub_8369D298(ctx, base);
  if (three) REX_STORE_U16(look + 124, was);
  if (ad && want >= 0) REX_STORE_U16(ad, was_ad);
}
