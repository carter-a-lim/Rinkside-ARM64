// A mid-match joiner's own player (midjoin_pro.h).
//
// In the lobby each copy builds its player from its profile, sends the 556 bytes to the others
// (CreatedPlayer, sub_83216E30), and every copy writes them over one roster player of the team
// (sub_832170E0) before the match loads. A joiner's come through the relay instead, and are
// written the same way at the hand-over, into both of the match's team tables:
// - gd's (gd + 124 + 4 * team), which names, looks and stats are read from;
// - the match's own copy (*0x83C1D610 + 38520 * team), which the skater's ratings are read from.
// The skater then reads his ratings and his hand again (sub_83328858 does the ratings for all forty at the start), and
// the renderer rebuilds his model. Nothing here draws a random number or depends on the copy, so
// every copy ends with the same skater.
#include "online/client/spectating/midjoin_pro.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <mutex>
#include <utility>

#include <fmt/format.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/diagnostics/probe.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/midjoin_controls.h"
#include "online/client/spectating/observer.h"

REX_EXTERN(__imp__sub_836B09C8);
REX_EXTERN(__imp__sub_836651C8);
REX_EXTERN(__imp__sub_8362E888);
REX_EXTERN(__imp__sub_83149270);

namespace {

constexpr uint32_t kGameData = 0x83BFE99C;     // u32: gd
constexpr uint32_t kMatchTeams = 0x83C1D610;   // u32: the match's two team tables, in a row
constexpr uint32_t kTeamSize = 38520;
constexpr uint32_t kProfile = 0x83BC8564;      // u32: the signed-in user's profile
constexpr uint32_t kHasPro = 35392;            // its byte: it has a created player
constexpr uint32_t kObjects = 0x83C1D278;      // u32[40]: the match's skaters, team * 20 + roster index
constexpr uint32_t kHand = 304;                // u32 in a skater's object: 0 or 1
constexpr uint32_t kPlayer = 624;              // a roster player's part of the team table
constexpr uint32_t kSecondTable = 12480;       // that part's place in the other kind of roster (sub_82C36BE8)
constexpr uint8_t kGoalie = 4;                 // the player's position byte (+121; sub_83211B40)
// By lineup entry (C, RW, LW, RD, LD, G): the profile's build.
constexpr uint32_t kEntryBuild[6] = {0, 2, 1, 4, 3, 5};

std::mutex g_mutex;
std::map<std::string, std::vector<uint8_t>> g_kept;                          // under it: by join text
std::map<std::pair<uint8_t, uint8_t>, std::vector<uint8_t>> g_seated;        // sim thread
std::map<std::pair<uint8_t, uint8_t>, nhl::midjoin::LeftSkater> g_left;     // sim thread
struct Dressed {
  std::string join;              // who for; "" once he is seated, or never
  std::vector<uint8_t> player;
  uint32_t table = 0;            // a copy of the team's table with him in it, for the looks
};
std::array<Dressed, 40> g_dressed{};                                         // sim thread
std::array<std::atomic<uint32_t>, 40> g_table{};                             // his table, 0: the game's (sim -> render)
std::array<std::atomic<bool>, 40> g_rebuild{};                               // sim -> render thread
uint32_t g_scratch = 0;                                                      // guest memory for one player

PPCContext Frame(PPCContext& ctx, uint8_t* base) {
  PPCContext c = ctx;
  c.r1.u64 = (ctx.r1.u32 - 0x200) & ~0xFu;
  REX_STORE_U32(c.r1.u32, ctx.r1.u32);
  return c;
}

uint32_t Scratch() {
  if (!g_scratch) g_scratch = REX_KERNEL_MEMORY()->SystemHeapAlloc(0x400);
  return g_scratch;
}

uint32_t Hash(const std::vector<uint8_t>& v) {
  uint32_t h = 2166136261u;
  for (const uint8_t b : v) h = (h ^ b) * 16777619u;
  return h;
}

// sub_832170E0's writes for one player, on one team table.
void Write(PPCContext& ctx, uint8_t* base, uint32_t table, uint32_t roster, uint32_t player) {
  PPCContext c = Frame(ctx, base);
  c.r3.u64 = 0;
  c.r4.u64 = table;
  c.r5.u64 = roster;
  sub_83211B40(c, base);
  const uint32_t position = c.r3.u32;
  REX_STORE_U8(player + 121, uint8_t(position));
  c = Frame(ctx, base);
  c.r3.u64 = table;
  c.r4.u64 = player;
  c.r5.u64 = roster;
  c.r6.u64 = position;
  c.r7.u64 = 1;
  sub_829E0028(c, base);
  c = Frame(ctx, base);
  sub_82C36BE8(c, base);
  const uint32_t at = table + kPlayer * roster + (c.r3.u32 & 0xFF ? kSecondTable : 0);
  REX_STORE_U16(at + 610, REX_LOAD_U16(player + 100));
}

void Ratings(PPCContext& ctx, uint8_t* base, uint32_t team, uint32_t roster) {
  const uint32_t object = REX_LOAD_U32(kObjects + 4 * (20 * team + roster));
  const uint32_t part = object ? REX_LOAD_U32(object + 192) : 0;
  if (!part) return;
  PPCContext c = Frame(ctx, base);
  c.r3.u64 = team;
  c.r4.u64 = roster;
  if (roster < 18)
    sub_83325438(c, base);
  else
    sub_833145B8(c, base);
  c = Frame(ctx, base);
  c.r3.u64 = part;
  sub_8330DF90(c, base);
  c = Frame(ctx, base);
  c.r3.u64 = part;
  sub_8330E038(c, base);
  c = Frame(ctx, base);
  c.r3.u64 = REX_LOAD_U32(kMatchTeams) + kTeamSize * team;
  c.r4.u64 = roster;
  sub_82A24750(c, base);
  REX_STORE_U8(part + 40, uint8_t(REX_LOAD_U16(c.r3.u32 + 96)));
  // The hand he shoots with. The game sets it only as it resets a skater for a faceoff (sub_83510510, sub_83510958),
  // before the hand-over: he held his own stick the wrong way round until the next whistle.
  const uint32_t hand = REX_LOAD_U16(c.r3.u32 + (roster < 18 ? 398 : 438)) != 0;
  if (REX_LOAD_U32(object + kHand) != hand) {
    REXLOG_INFO("[pro] team {} skater {} shoots with the other hand now: {} -> {}", team, roster, REX_LOAD_U32(object + kHand), hand);
    REX_STORE_U32(object + kHand, hand);
  }
}

bool Seat(PPCContext& ctx, uint8_t* base, uint32_t team, uint32_t roster, const std::vector<uint8_t>& bytes) {
  const uint32_t gd = REX_LOAD_U32(kGameData), match = REX_LOAD_U32(kMatchTeams), player = Scratch();
  const uint32_t table = gd && team < 2 ? REX_LOAD_U32(gd + 124 + 4 * team) : 0;
  if (!table || !match || !player || roster >= 20 || bytes.size() != nhl::midjoin::kProSize) return false;
  if ((bytes[121] == kGoalie) != (roster >= 18)) return false;
  for (const uint32_t t : {table, match + kTeamSize * team}) {
    std::memcpy(REX_RAW_ADDR(player), bytes.data(), bytes.size());
    Write(ctx, base, t, roster, player);
  }
  Ratings(ctx, base, team, roster);
  g_seated[{uint8_t(team), uint8_t(roster)}] = bytes;
  g_left.erase({uint8_t(team), uint8_t(roster)});
  // Dressed as him already: his model stays, or loads on.
  Dressed& d = g_dressed[20 * team + roster];
  if (d.join.empty() || d.player != bytes) {
    g_table[20 * team + roster].store(0, std::memory_order_relaxed);
    g_rebuild[20 * team + roster].store(true, std::memory_order_release);
  }
  d.join.clear();
  return true;
}

// The drop handler's own steps for a skater whose human left (sub_831423E0 from 0x831428EC): the
// default ratings over his entry in both team tables, and his ratings read again.
void Leave(PPCContext& ctx, uint8_t* base, const nhl::midjoin::LeftSkater& s) {
  const uint32_t gd = REX_LOAD_U32(kGameData), match = REX_LOAD_U32(kMatchTeams);
  const uint32_t table = gd && s.team < 2 ? REX_LOAD_U32(gd + 124 + 4 * s.team) : 0;
  if (!table || !match || s.roster >= 20) return;
  for (const uint32_t t : {table, match + kTeamSize * s.team}) {
    PPCContext c = Frame(ctx, base);
    sub_83146BC8(c, base);
    c.r4.u64 = t;
    c.r5.u64 = s.roster;
    c.r6.u64 = s.goalie;
    c.r7.u64 = s.kept;
    __imp__sub_83149270(c, base);
  }
  PPCContext c = Frame(ctx, base);
  c.r3.u64 = s.team;
  c.r4.u64 = s.roster;
  if (s.goalie)
    sub_833145B8(c, base);
  else
    sub_83325438(c, base);
  g_left[{s.team, s.roster}] = s;
}

}  // namespace

namespace nhl::midjoin {

std::vector<uint8_t> OwnPro(PPCContext& ctx, uint8_t* base, uint32_t entry) {
  const uint32_t profile = REX_LOAD_U32(kProfile), player = Scratch();
  if (!profile || !player || entry > 5 || !REX_LOAD_U8(profile + kHasPro)) {
    REXLOG_WARN("[pro] this profile has no created player: the skater taken over stays as he is");
    return {};
  }
  PPCContext c = Frame(ctx, base);
  c.r3.u64 = player;
  sub_82B0DEF0(c, base);
  c = Frame(ctx, base);
  c.r3.u64 = profile;
  c.r4.u64 = kEntryBuild[entry];
  sub_82959F60(c, base);  // the build this position plays with
  c = Frame(ctx, base);
  c.r3.u64 = profile;
  c.r4.u64 = 1;
  c.r5.u64 = player;
  c.r6.u64 = kEntryBuild[entry];
  c.r7.u64 = 1;
  sub_829619D0(c, base);
  std::vector<uint8_t> out(REX_RAW_ADDR(player), REX_RAW_ADDR(player) + kProSize);
  if ((out[121] == kGoalie) != (entry == 5)) {
    REXLOG_WARN("[pro] the created player's position {} does not fit entry {}: not sent", out[121], entry);
    return {};
  }
  REXLOG_INFO("[pro] own player for entry {}: {:08x}", entry, Hash(out));
  return out;
}

void KeepPro(const std::string& join, std::vector<uint8_t> player) {
  Controls controls;
  if (player.size() % kProSize == controls.size()) {
    std::copy(player.end() - controls.size(), player.end(), controls.begin());
    player.resize(player.size() - controls.size());
    KeepControls(join, controls);
  }
  std::lock_guard lock(g_mutex);
  g_kept[join] = std::move(player);
}

void SeatPro(PPCContext& ctx, uint8_t* base, const std::string& join, uint32_t team, uint32_t roster) {
  std::vector<uint8_t> player;
  {
    std::lock_guard lock(g_mutex);
    if (const auto it = g_kept.find(join); it != g_kept.end()) player = it->second;
  }
  const bool in = !player.empty() && Seat(ctx, base, team, roster, player);
  // The rig compares these across the copies (tools/e2e/otp_match.ps1).
  REXLOG_INFO("[pro] record {}: {} plays team {} skater {} {}", nhl::probe::StreamIndex(), join, team, roster,
              in ? fmt::format("as {:08x}", Hash(player)) : "as he was");
}

void DressPro(PPCContext& ctx, uint8_t* base, const std::string& join, uint32_t team, uint32_t roster, bool unseen) {
  bool dressed = false;  // where he was first dressed: who is on the ice can change until he comes in
  for (uint32_t object = 0; object < 40; ++object) {
    Dressed& d = g_dressed[object];
    dressed |= !join.empty() && d.join == join;
    if (d.join.empty() || d.join == join) continue;
    REXLOG_INFO("[pro] skater {} is not {}'s after all: his own looks again", object, d.join);
    d.join.clear();
    g_table[object].store(0, std::memory_order_relaxed);
    g_rebuild[object].store(true, std::memory_order_release);
  }
  if (!unseen || dressed || join.empty() || team > 1 || roster >= 20) return;
  const uint32_t object = 20 * team + roster;
  Dressed& d = g_dressed[object];
  std::vector<uint8_t> player;
  {
    std::lock_guard lock(g_mutex);
    if (const auto it = g_kept.find(join); it != g_kept.end()) player = it->second;
  }
  if (player.size() != kProSize || (player[121] == kGoalie) != (roster >= 18)) return;
  const uint32_t gd = REX_LOAD_U32(kGameData), scratch = Scratch();
  const uint32_t table = gd ? REX_LOAD_U32(gd + 124 + 4 * team) : 0;
  if (!d.table) d.table = REX_KERNEL_MEMORY()->SystemHeapAlloc(kTeamSize);
  if (!table || !scratch || !d.table) return;
  std::memcpy(REX_RAW_ADDR(d.table), REX_RAW_ADDR(table), kTeamSize);
  std::memcpy(REX_RAW_ADDR(scratch), player.data(), player.size());
  Write(ctx, base, d.table, roster, scratch);
  d.join = join;
  d.player = std::move(player);
  g_table[object].store(d.table, std::memory_order_relaxed);
  g_rebuild[object].store(true, std::memory_order_release);
  REXLOG_INFO("[pro] record {}: skater {} gets the looks of {}", nhl::probe::StreamIndex(), object, join);
}

std::vector<SeatedPro> SeatedPros() {
  std::vector<SeatedPro> out;
  for (const auto& [where, player] : g_seated) out.push_back({where.first, where.second, player});
  return out;
}

std::vector<LeftSkater> LeftSkaters() {
  std::vector<LeftSkater> out;
  for (const auto& [where, s] : g_left) out.push_back(s);
  return out;
}

void AgreePros(PPCContext& ctx, uint8_t* base, const std::vector<SeatedPro>& pros, const std::vector<LeftSkater>& left) {
  for (const SeatedPro& p : pros) {
    const auto it = g_seated.find({p.team, p.roster});
    if (it != g_seated.end() && it->second == p.player) continue;
    const bool in = Seat(ctx, base, p.team, p.roster, p.player);
    REXLOG_WARN("[pro] the checkpoint's team {} skater {} is {:08x}: {}", p.team, p.roster, Hash(p.player),
                in ? "seated here too" : "cannot be seated here");
  }
  for (const LeftSkater& s : left) {
    const auto it = g_left.find({s.team, s.roster});
    if (it != g_left.end() && it->second == s) continue;
    Leave(ctx, base, s);
    REXLOG_INFO("[pro] the checkpoint's team {} skater {} lost his human: default ratings here too", s.team, s.roster);
  }
  for (const auto& [where, s] : g_left)
    if (std::find(left.begin(), left.end(), s) == left.end())
      REXLOG_WARN("[pro] team {} skater {} has the default ratings here, not in the checkpoint", s.team, s.roster);
}

void ResetPros() {
  g_seated.clear();
  g_left.clear();
  for (auto& r : g_rebuild) r.store(false);
  for (auto& t : g_table) t.store(0);
  for (Dressed& d : g_dressed) d.join.clear();
}

}  // namespace nhl::midjoin

namespace {

// The names and numbers on the jerseys: one texture for all forty, drawn when the match loads.
std::atomic<uint32_t> g_stamp{0}, g_stamp_device{0};

// A skater's or goalie's model (vtables 0x822DE10C, 0x822D3ADC): +4 asks for his assets, +12 says
// whether they are in, +16 builds the model from them, +20 lets it all go.
struct Model {
  uint32_t index, seen;  // offsets: his object index; the two bytes the passes draw him on
  void (*update)(PPCContext&, uint8_t*);
  bool goalie;
};

void Virtual(PPCContext& from, uint8_t* base, uint32_t object, uint32_t slot, uint32_t arg, uint32_t* result = nullptr) {
  PPCContext ctx = Frame(from, base);
  ctx.r3.u64 = object;
  ctx.r4.u64 = arg;
  REX_CALL_INDIRECT_FUNC(REX_LOAD_U32(REX_LOAD_U32(object) + slot));
  if (result) *result = ctx.r3.u32;
}

// The look a model's assets are named by (76 bytes for each of the forty; sub_8289FB28 fills them all at the
// start): player `index`'s, into `into`'s place.
void Look(PPCContext& ctx, uint8_t* base, uint32_t index, uint32_t into, bool goalie) {
  PPCContext c = Frame(ctx, base);
  c.r3.u64 = into;
  sub_83613290(c, base);
  c.r4.u64 = index / 20;
  c.r5.u64 = index;
  c.r6.u64 = goalie;
  const uint32_t look = c.r3.u32;
  sub_8361BF98(c, base);
  const uint32_t table = g_table[index].load(std::memory_order_acquire), roster = index % 20;
  if (!table) return;
  // Dressed ahead of the hand-over: the same again from his own table (sub_8361BF98's steps).
  REX_STORE_U32(look + 4, table);
  c = Frame(ctx, base);
  c.r3.u64 = look;
  sub_8361A9C8(c, base);
  c = Frame(ctx, base);
  sub_82C36BE8(c, base);
  const uint32_t second = c.r3.u32 & 0xFF ? kSecondTable : 0;
  if (roster < 18) {
    c = Frame(ctx, base);
    c.r3.u64 = REX_LOAD_U16(table + second + kPlayer * roster + 904);
    sub_8330BB80(c, base);
    const float scale = float(c.f1.f64);
    uint32_t bits = 0;
    std::memcpy(&bits, &scale, 4);
    REX_STORE_U32(look + 20, bits);
  }
  const uint32_t build = REX_LOAD_U16(table + second + kPlayer * roster + 556 + (goalie ? 438 : 398));
  REX_STORE_U32(look + 24, build);
  REX_STORE_U32(look + 28, build);
}

void AskForAssets(PPCContext& ctx, uint8_t* base, uint32_t object) {
  PPCContext c = Frame(ctx, base);
  sub_82E5B698(c, base);
  sub_82E5E7D0(c, base);
  Virtual(ctx, base, object, 4, 0);
}

bool HasAssets(PPCContext& ctx, uint8_t* base, uint32_t object) {
  uint32_t loaded = 0;
  Virtual(ctx, base, object, 12, 0, &loaded);
  return loaded & 0xFF;
}

// Render thread, before each frame's update of one model. A rebuild lets the model go and asks for the
// assets of the player he is now, and nothing is drawn until they are in: half a second to three, on the
// ice, at the faceoff he comes in at. So the assets are asked for first through a model nobody sees, the
// team's last skater's or its other goalie's, and the player keeps the model he has until they are in
// memory; then his own is let go and built again in the same frame. The spare gets its own back after.
void UpdateModel(PPCContext& ctx, uint8_t* base, const Model& m) {
  using Clock = std::chrono::steady_clock;
  static std::array<Clock::time_point, 40> since{};  // set: his model is let go and its assets asked for
  enum class Spare : uint8_t { kFree, kAsked, kLoading, kLoaded };
  struct Load {
    Spare step = Spare::kFree;
    uint32_t index = 0;  // who for
    Clock::time_point at{};
  };
  static std::array<Load, 40> spares{};         // by the spare's own index
  static std::array<uint32_t, 40> objects{};    // the model last updated for each index
  static std::array<bool, 40> was_spare{};      // it gets its own look back, without a spare: that one is on the ice
  const uint32_t object = ctx.r3.u32, renderer = ctx.r4.u32, index = REX_LOAD_U32(object + m.index);
  if (index >= 40) return m.update(ctx, base);
  if (std::exchange(objects[index], object) != object) since[index] = {}, spares[index] = {}, was_spare[index] = false;  // another match's
  auto ms = [](Clock::time_point t) { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count(); };
  const uint32_t spare = index / 20 * 20 + (!m.goalie ? 17 : index % 20 == 19 ? 18 : 19);

  if (Load& load = spares[index]; load.step != Spare::kFree) {
    if (load.step == Spare::kAsked) {
      Virtual(ctx, base, object, 20, 0);
      Look(ctx, base, load.index, index, m.goalie);
      AskForAssets(ctx, base, object);
      load.step = Spare::kLoading;
    } else if (load.step == Spare::kLoading && HasAssets(ctx, base, object)) {
      load.step = Spare::kLoaded;
    }
    REX_STORE_U16(object + m.seen, 0);
    return;
  }

  Load& load = spares[spare];
  bool now = false;  // let the model go in this frame
  if (g_rebuild[index].load(std::memory_order_acquire)) {
    const bool mine = load.step != Spare::kFree && load.index == index;
    if (index == spare || was_spare[index] || !objects[spare] || since[spare] != Clock::time_point{} || since[index] != Clock::time_point{}) {
      now = load.step == Spare::kFree;  // no spare to use: as before
    } else if (load.step == Spare::kFree) {
      load = {Spare::kAsked, index, Clock::now()};
    } else if (mine) {
      now = load.step == Spare::kLoaded || ms(load.at) > 8000;
    }  // else the spare is another's: next
    if (now) g_rebuild[index].store(false, std::memory_order_relaxed), was_spare[index] = false;
  }
  if (now) {
    Virtual(ctx, base, object, since[index] == Clock::time_point{} ? 20 : 8, 0);  // +8: assets asked for, no model yet
    Look(ctx, base, index, index, m.goalie);
    if (const uint32_t stamp = g_stamp.load(std::memory_order_acquire)) {
      PPCContext c = Frame(ctx, base);
      c.r3.u64 = stamp;
      c.r4.u64 = g_stamp_device.load(std::memory_order_relaxed);
      c.r5.u64 = index;
      sub_8362E3C0(c, base);
    }
    AskForAssets(ctx, base, object);
    since[index] = Clock::now();
    if (load.step != Spare::kFree && load.index == index) {
      REXLOG_INFO("[pro] skater {}'s assets {} after {} ms", index, load.step == Spare::kLoaded ? "in memory" : "not in", ms(load.at));
      load = {};
      was_spare[spare] = true;
      g_rebuild[spare].store(true, std::memory_order_release);  // the spare's own look again
    }
  }
  if (since[index] != Clock::time_point{}) {
    if (!HasAssets(ctx, base, object)) {
      REX_STORE_U16(object + m.seen, 0);
      static bool late = false;
      if (ms(since[index]) > 10000 && !std::exchange(late, true))
        REXLOG_ERROR("[pro] skater {}'s model is not in after 10 s", index);
      return;
    }
    Virtual(ctx, base, object, 16, renderer);
    REXLOG_INFO("[pro] skater {}'s model rebuilt, {} ms not drawn", index, ms(since[index]));
    since[index] = {};
  }
  m.update(ctx, base);
}

}  // namespace

// The drop handler writes the default ratings over the leaver's roster entry (r4 the team table, r5 the
// roster index, r6 goalie, r7 keep some), once for each of the two tables. A joiner's copy drops those
// who left before its checkpoint from a lineup that has none of the earlier joiners: the checkpoint
// names the skaters instead (AgreePros).
extern "C" REX_FUNC(sub_83149270) {
  if (nhl::observer::On() && !nhl::observer::JoinSettled()) return;
  const uint32_t match = REX_LOAD_U32(kMatchTeams), table = ctx.r4.u32, roster = ctx.r5.u32;
  if (match && roster < 20 && (table == match || table == match + kTeamSize)) {
    const uint8_t team = table != match;
    g_left[{team, uint8_t(roster)}] = {team, uint8_t(roster), uint8_t(ctx.r6.u32 & 1), uint8_t(ctx.r7.u32 & 1)};
  }
  __imp__sub_83149270(ctx, base);
}

extern "C" REX_FUNC(sub_8362E888) {
  g_stamp_device.store(ctx.r4.u32, std::memory_order_relaxed);
  g_stamp.store(ctx.r3.u32, std::memory_order_release);
  __imp__sub_8362E888(ctx, base);
}
extern "C" REX_FUNC(sub_836B09C8) {
  nhl::midjoin::RefreshTags(ctx, base);
  UpdateModel(ctx, base, {108, 112, __imp__sub_836B09C8, false});
}
extern "C" REX_FUNC(sub_836651C8) { UpdateModel(ctx, base, {96, 100, __imp__sub_836651C8, true}); }
