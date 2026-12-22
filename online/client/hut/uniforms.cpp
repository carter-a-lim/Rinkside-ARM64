#include <algorithm>
#include <vector>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>
#include "generated/default/nhllegacy_init.h"
#include "shared/runtime/guest_call.h"


// --- HUT jerseys and logos ----------------------------------------------------------------
// A custom card's kind (its custom subtype: 1 logo, 2 home jersey, 3 away jersey, 4 arena)
// is a byte of the game's card record (+672, read by sub_82F999C8) that the server's card
// data does not carry. Every jersey and logo card had none, so My Collection hid them (none
// could be made active) and the club wore Anaheim's home jersey and logo whatever the squad
// named. The kind follows from the card's DBID (+616) as the game numbers them
// (CARDHOUSE_DBID_BADGE 6000000, CARDHOUSE_DBID_KIT 6300000) and as online/zamboni's kit
// cards do: logos 6000000-6099999, home jerseys 6300000-6399999, away jerseys
// 6400000-6499999. The card's team (+676) comes from the server already.
REX_EXTERN(__imp__sub_82F999C8);
extern "C" REX_FUNC(sub_82F999C8) {
  const uint32_t card = ctx.r3.u32;
  __imp__sub_82F999C8(ctx, base);
  if (ctx.r3.u32 != 0) return;
  const uint32_t dbid = REX_LOAD_U32(card + 616);
  if (dbid >= 6000000 && dbid < 6100000) ctx.r3.u64 = 1;
  else if (dbid >= 6300000 && dbid < 6400000) ctx.r3.u64 = 2;
  else if (dbid >= 6400000 && dbid < 6500000) ctx.r3.u64 = 3;
}

// A logo or jersey card's asset (+680, read by sub_82F999D0); the server's card data has
// none, so every logo was asset 0, Anaheim's, and every jersey its team's first. A logo's is
// its team's logo, the card's team (+676). A jersey's is its team's jersey it stands for, as
// the club's jersey's uniform id is DBID * 100 + asset (online/client HUT: a club's jerseys): the
// server sends its number (its team's current home or away jersey) as the card's jersey
// number (JERS, the card record's +80 at +88).
REX_EXTERN(__imp__sub_82F999D0);
extern "C" REX_FUNC(sub_82F999D0) {
  const uint32_t card = ctx.r3.u32;
  __imp__sub_82F999D0(ctx, base);
  if (ctx.r3.u32 != 0) return;
  const uint32_t dbid = REX_LOAD_U32(card + 616);
  if (dbid >= 6000000 && dbid < 6100000) ctx.r3.u64 = REX_LOAD_U32(card + 676);
  else if (dbid >= 6300000 && dbid < 6500000) ctx.r3.u64 = REX_LOAD_U8(card + 88);
}

// sub_82FE5670(club, card id, DBID, kind, &info) describes a card for My Collection; its
// picture is info's ASSET_ID (+80, a string), which the game leaves "0" for a custom card,
// so every logo card showed the Ducks' logo (asset 0) and every jersey card a blank jersey.
// A logo card's (6000000 + its team's art id: the server numbers them so, tools/content/hut_cards.py)
// is that logo; a jersey card's (6300000 + team home,
// 6400000 + team away) is its jersey's picture (fe/ion/artassets/jerseys/jersey_*), named by
// the game from its team and asset (info +140: the jersey's number, see sub_82F999D0) as its
// kit details do (sub_82F720E0(team, asset, &name, size)).
REX_EXTERN(__imp__sub_82FE5670);
extern "C" REX_FUNC(sub_82FE5670) {
  const uint32_t info = ctx.r7.u32, dbid = ctx.r5.u32 & 0xFFFFFF;
  __imp__sub_82FE5670(ctx, base);
  PPCContext c = ctx;
  c.r1.u64 = ctx.r1.u32 - 0x100;  // the name goes below the caller's stack, the calls below it
  const uint32_t name = ctx.r1.u32 - 0x40;
  if (dbid >= 6000000 && dbid < 6100000) {
    c.r3.u64 = info + 80;
    c.r4.u64 = 0x8232DE14;  // "%d"
    c.r5.u64 = dbid - 6000000;
    sub_826EF3E0(c, base);
  } else if (dbid >= 6300000 && dbid < 6500000) {
    REX_STORE_U32(name, 0);
    c.r3.u64 = dbid % 100000;  // its team
    c.r4.u64 = REX_LOAD_U32(info + 140);
    c.r5.u64 = name;
    c.r6.u64 = 32;
    sub_82F720E0(c, base);
    if (REX_LOAD_U8(name) == 0) return;
    c = ctx;
    c.r1.u64 = ctx.r1.u32 - 0x100;
    c.r3.u64 = info + 80;
    c.r4.u64 = 0x8232E12C;  // "%s"
    c.r5.u64 = name;
    sub_826EF3E0(c, base);
  }
}

// --- HUT: a club's jerseys --------------------------------------------------------------
// A HUT club (a custom team: 130000 is the local user's club in every HUT game, 140000 single
// player's opponent, 130001 the online one) wears its active home and away jersey cards,
// applied in My Collection and kept on the server. The game names them kit card DBID * 100 +
// asset (Boston's home kit card 6300002 -> 630000217), which it can only draw as a blank
// "custom" jersey. A kit card is numbered by its team (6300000 + team home, 6400000 + team
// away), so the club's jerseys are those teams' NHL jerseys instead: its Select Jerseys lists
// the home card's team's home jersey and the away card's team's away jersey, and the game is
// played in them. Both consoles of an online game read the clubs' kits from the server, so
// they agree on them.
namespace {

constexpr uint32_t kAptTop = 0x83D953D8;          // the Apt natives' argument stack: top index
constexpr uint32_t kAptArgs = 0x83D953E0;         // ... and its values
constexpr uint32_t kGameSetup = 0x83D94190;       // ION_GameSetup's service
constexpr uint32_t kUniformService = 0x83D942E8;  // ION_Uniform's
constexpr uint32_t kUniformList = 0x83B5CFD8;     // ION_Uniform.GetIDs's list
constexpr uint32_t kCustomTeams = 100000;         // custom (HUT) team ids are above, NHL teams below

// The native's argument k (-1 is the first) as an int.
uint32_t AptArg(PPCContext &ctx, uint8_t *base, int k) {
  PPCContext c = ctx;
  c.r3.u64 = REX_LOAD_U32(REX_LOAD_U32(kAptArgs) + (REX_LOAD_U32(kAptTop) + k) * 4);
  sub_8247AE78(c, base);
  return c.r3.u32;
}

// A team's jerseys as ION_Uniform.GetIDs lists them (an NHL team's are team * 100 + n), left
// in its list.
std::vector<uint32_t> TeamUniforms(PPCContext &ctx, uint8_t *base, uint32_t team, uint32_t filter = 0,
                                   uint32_t column = 0, uint32_t order = 1) {
  PPCContext c = ctx;
  c.r3.u64 = kUniformList;
  sub_826EB708(c, base);
  nhl::guest::VCall(ctx, base, REX_LOAD_U32(kUniformService), 4, team, filter, column, order, kUniformList);
  std::vector<uint32_t> ids;
  const uint32_t list = REX_LOAD_U32(kUniformList + 4);  // its items at +32, how many at +40
  const uint32_t items = list ? REX_LOAD_U32(list + 32) : 0, count = list ? REX_LOAD_U32(list + 40) : 0;
  for (uint32_t i = 0; i < count; ++i) {
    c.r3.u64 = REX_LOAD_U32(items + 4 * i);
    sub_8247AE78(c, base);
    ids.push_back(c.r3.u32);
  }
  return ids;
}

// The NHL jersey a club's kit stands for: its card's team's jersey that the asset names (the
// server sends the team's current home or away jersey's number, fcc_kituniforms), or the
// team's first jersey if it has no such one; 0 for a jersey that isn't a home or away kit
// card's.
uint32_t KitJersey(PPCContext &ctx, uint8_t *base, uint32_t uniform) {
  const uint32_t dbid = uniform / 100;
  if (dbid < 6300000 || dbid >= 6500000) return 0;
  const uint32_t team = dbid % kCustomTeams, jersey = team * 100 + uniform % 100;
  const std::vector<uint32_t> jerseys = TeamUniforms(ctx, base, team);
  if (jerseys.empty()) return 0;
  return std::find(jerseys.begin(), jerseys.end(), jersey) != jerseys.end() ? jersey : jerseys[0];
}

// A HUT club's jerseys: its kits' NHL jerseys (empty for a team that isn't a club, or a club
// with no kit the game can't draw).
std::vector<uint32_t> ClubJerseys(PPCContext &ctx, uint8_t *base, uint32_t team, uint32_t filter = 0,
                                  uint32_t column = 0, uint32_t order = 1) {
  std::vector<uint32_t> jerseys;
  if (team < kCustomTeams) return jerseys;
  for (const uint32_t kit : TeamUniforms(ctx, base, team, filter, column, order)) {
    const uint32_t jersey = KitJersey(ctx, base, kit);
    if (jersey == 0) return {};
    if (std::find(jerseys.begin(), jerseys.end(), jersey) == jerseys.end()) jerseys.push_back(jersey);
  }
  return jerseys;
}

}  // namespace

// ION_Uniform.GetIDs(team, filter, column, order) (sub_826F2770): a HUT club's jerseys are its
// kits' NHL jerseys.
REX_EXTERN(__imp__sub_826F2770);
extern "C" REX_FUNC(sub_826F2770) {
  const std::vector<uint32_t> jerseys = ClubJerseys(ctx, base, AptArg(ctx, base, -1), AptArg(ctx, base, -2),
                                                    AptArg(ctx, base, -3), AptArg(ctx, base, -4));
  if (jerseys.empty()) {
    __imp__sub_826F2770(ctx, base);
    return;
  }
  PPCContext c = ctx;
  c.r3.u64 = kUniformList;
  sub_826EB708(c, base);  // a new list
  for (uint32_t i = 0; i < jerseys.size(); ++i) {
    c = ctx;
    c.r3.u64 = kUniformList;
    c.r4.u64 = i;
    c.r5.u64 = jerseys[i];
    sub_826EBA18(c, base);  // list[i] = jersey
  }
  ctx.r3.u64 = REX_LOAD_U32(kUniformList + 4);
}

// ION_GameSetup.GetUniform(side) (sub_826F0128), the jersey Select Jerseys starts on: a HUT
// club's is still one of its kits; it is that kit's NHL jersey.
REX_EXTERN(__imp__sub_826F0128);
extern "C" REX_FUNC(sub_826F0128) {
  const uint32_t side = AptArg(ctx, base, -1);
  const uint32_t setup = REX_LOAD_U32(kGameSetup);
  uint32_t uniform = nhl::guest::VCall(ctx, base, setup, 20, side);
  if (nhl::guest::VCall(ctx, base, setup, 12, side) >= kCustomTeams) {
    if (const uint32_t jersey = KitJersey(ctx, base, uniform)) uniform = jersey;
  }
  PPCContext c = ctx;
  c.r3.u64 = uniform;
  sub_82478EB8(c, base);
  ctx.r3.u64 = c.r3.u64;
}
