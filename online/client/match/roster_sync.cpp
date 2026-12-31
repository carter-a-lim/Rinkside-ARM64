#include "online/client/match/private_roster.h"
#include "shared/runtime/guest_memory.h"
#include "shared/rosters/tdb.h"
#include "shared/gameplay/skater_overall.h"
#include "offline/rosters/roster_upgrade.h"
#include <atomic>
#include "offline/franchise/live_start.h"
#include <fstream>
#include <filesystem>
#include <vector>
#include <string>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>
#include "generated/default/nhllegacy_init.h"

#include "online/client/network/online.h"
#include "shared/rosters/guest_roster.h"
#include "online/client/match/session_state.h"
#include "offline/rosters/save_migration.h"

using namespace nhl::rosters;

// --- OSDK roster check -------------------------------------------------------
// Online versus requires "the latest roster": the game fetches
// fetchClientConfig("OSDK_ROSTER") and sub_831E74F8(checker, url, ver, csum)
// returns 1 when the server's version equals the roster the game holds
// (otherwise it offers a roster download that we have no file for). The
// server publishes no roster, so that check is waved through; the same
// function also compares the local roster with a game's OSDK_rosterVersion
// when joining it, and that result stands, so players with different rosters
// (tools/content/roster_xbox.py) never share a match and desync. Searches carry the
// version too, and the Blaze server only pairs equal ones.
//
// The roster version (sub_82A08100) is a checksum of the roster tables in
// memory, so any roster change (edited lines, trades, created players, a
// loaded roster save; the profile can also load one by itself at sign-in)
// gives a version nobody else has. Outside a reserved private game,
// every online roster check first puts the online roster in memory, the
// built-in one (the Puck Peak roster the launcher installs,
// tools/content/roster_default.py) exported at boot once the game has set it up
// (sub_82A14F40), loaded back with the game's own roster load (sub_82A150B8,
// what Load Roster runs) and imported once more (sub_827AE8F8), since the
// load's own setup pass leaves some tables different on every run.
//
// That round trip does not give back the boot roster's version on every
// roster (on the Puck Peak pack the roster file's checksum and one table come
// out different), but it gives the same version from whatever roster was in
// memory, every time. So every player goes through it, custom roster or not,
// and they all search with that one version.
//
// The roster the player had goes back in on the game thread once the main
// menu shows again, so offline play keeps it, put back the way the game's own
// Load Roster does it (sub_82BB6F98: import, setup, sub_82A08410). When the
// roster is still the one a roster save last loaded (the profile loads one at
// sign-in), that save itself is loaded again, which gives back exactly the
// roster the player had. Otherwise the roster is exported as the game's own
// roster save writes it (the "rosters" file, sub_82BB7F58) and loaded from
// that, which matches saving it in the game and loading it in a new session:
// the four tables a roster save does not carry (0x14, 0x15, 0x17 and 0x18 of
// the version) come back as the built-in roster has them.
namespace {
std::vector<uint8_t> g_builtin_roster;
std::string g_online_version;          // the roster version online play uses, once known
std::vector<uint8_t> g_player_roster;  // the player's own roster while the online one is in
std::atomic<bool> g_has_player_roster{false};
std::atomic<bool> g_main_menu{false};  // the main menu opened since the online roster went in
std::atomic<bool> g_gmc_opened{false};  // GM Connected opened: the online roster goes in
std::vector<uint8_t> g_save;           // the roster save the game last loaded
std::vector<uint8_t> g_save_loading;   // ... while that load runs
std::string g_save_version;            // the roster version that load left

void SaveBuiltinRoster(PPCContext& ctx, uint8_t* base) {
  g_builtin_roster = ExportRoster(ctx, base);
  if (g_builtin_roster.empty()) {
    REXLOG_WARN("[online] roster: built-in roster not saved; a changed roster finds no matches");
    return;
  }
  if (!RefreshSkaterOveralls(g_builtin_roster))
    REXLOG_WARN("[online] roster: could not refresh cached skater overalls");
  if (const char* dir = std::getenv("NHL_ROSTER_UPGRADE_DUMP"); dir && *dir)
    std::ofstream(std::filesystem::path(dir) / "online.db", std::ios::binary)
        .write(reinterpret_cast<const char*>(g_builtin_roster.data()), std::streamsize(g_builtin_roster.size()));
  REXLOG_INFO("[online] roster: built-in roster {} ({} bytes)", RosterVersion(ctx, base),
              g_builtin_roster.size());
}

// Before an online roster check: the online roster, keeping the player's own for offline.
void UseOnlineRoster(PPCContext& ctx, uint8_t* base, bool save_before_swap = false) {
  if (g_builtin_roster.empty()) return;
  const std::string current = RosterVersion(ctx, base);
  // A private roster can replace even an unchanged live roster. Keep the
  // offline snapshot in that case without changing the ordinary online path.
  if (current.empty() || (current == g_online_version && (!save_before_swap || g_has_player_roster))) return;
  if (!g_has_player_roster) {
    const bool as_loaded = !g_save.empty() && current == g_save_version;
    g_player_roster = as_loaded ? g_save : ExportRosterSave(ctx, base);
    g_has_player_roster = !g_player_roster.empty();
    REXLOG_INFO("[online] roster: the player's own kept for offline ({})",
                as_loaded ? "the roster save it was loaded from" : "exported");
  }
  LoadRoster(ctx, base, g_builtin_roster);
  const std::string online = RosterVersion(ctx, base);
  if (g_online_version.empty()) g_online_version = online;
  g_main_menu = false;
  if (online == g_online_version)
    REXLOG_INFO("[online] roster: {} -> online roster {}", current, online);
  else
    REXLOG_WARN("[online] roster: {} -> {}, not the online roster {}", current, online,
                g_online_version);
}

// Back at the main menu (on the game thread, between frames), out of every Blaze game:
// the player's own roster again.
void RestorePlayerRoster(PPCContext& ctx, uint8_t* base) {
  if (nhl::online::detail::MatchActive()) return;  // still in an online game or lobby: wait
  if (!g_has_player_roster || !g_main_menu.exchange(false)) return;
  std::vector<uint8_t> roster = std::move(g_player_roster);
  g_player_roster.clear();
  g_has_player_roster = false;
  if (const std::string now = RosterVersion(ctx, base); now != g_online_version) {
    REXLOG_INFO("[online] roster: main menu, roster changed online ({}): keeping it", now);
    return;
  }
  LoadRosterSave(ctx, base, roster);
  REXLOG_INFO("[online] roster: main menu -> the player's own roster again ({})",
              RosterVersion(ctx, base));
}
}  // namespace

REX_EXTERN(sub_82BB6EE0);

namespace nhl::online {
void custom::Live(PPCContext& ctx, uint8_t* base) {
  if (g_has_player_roster && !g_builtin_roster.empty()) LoadRoster(ctx, base, g_builtin_roster);
}

std::string custom::Apply(PPCContext& ctx, uint8_t* base, const Bytes& file) {
  // Use the game's decompressor with a fixed output capacity, then check the entire
  // table layout against this installation before entering the native importer.
  auto parts = roster_upgrade::ReadSave(file);
  if (!parts || parts->section_size > (16u << 20) || g_builtin_roster.empty()) return {};
  UseOnlineRoster(ctx, base, true);
  if (!g_has_player_roster) return {};
  const auto current = ExportRosterSave(ctx, base);
  const uint32_t size = parts->section_size;
  if (current.empty() || current.size() + 4 != size) return {};
  const uint32_t mem = nhl::guest::GuestAlloc(size * 2);
  if (!mem) return {};
  std::memcpy(base + mem, parts->zlib.data(), parts->zlib.size());
  rex::CallFrame call(ctx);
  SideFrame(call);
  call.ctx.r3.u64 = mem;
  call.ctx.r4.u64 = parts->zlib.size();
  call.ctx.r5.u64 = mem + size;
  call.ctx.r6.u64 = size;
  sub_82BB6EE0(call.ctx, base);
  Bytes data;
  if (call.ctx.r3.u32 == size)
    data.assign(base + mem + size, base + mem + 2 * size);
#ifdef __APPLE__
  (void)REX_GUEST_MEMORY()->Free(mem);
#else
  REX_KERNEL_MEMORY()->SystemHeapFree(mem);
#endif
  nhl::tdb::Db db;
  if (data.size() != size || nhl::tdb::Be32(data.data() + 8) != current.size() ||
      !nhl::tdb::Parse(data, db, nullptr) || !nhl::tdb::ChainOk(db)) return {};
  bool compatible = false;
  roster_upgrade::IsOtherRoom(data, current, nullptr, &compatible);
  if (!compatible) return {};
  if (!RefreshSkaterOveralls(data)) return {};
  LoadRosterSave(ctx, base, data);
  auto version = RosterVersion(ctx, base);
  REXLOG_INFO("[private-roster] loaded RosterFile ({} bytes), version {}", file.size(), version);
  return version;
}

void detail::MainMenuOpened() {
  if (g_has_player_roster.load(std::memory_order_relaxed)) g_main_menu = true;
}

// A GM Connected league names its players by the roster's player ids (the league template is
// made from the online roster). On another roster (a roster save loaded in the game, or by the
// profile at sign-in) its lines showed other men, the team failed the roster check, and a game
// against a friend split at the first faceoff: the copies' players differed. So GM Connected
// runs on the online roster, as online games do, and the main menu puts the player's back.
void GmcOpened() { g_gmc_opened = true; }
}  // namespace nhl::online

// The game sets the roster up once at boot (the call returning to 0x829CD73C)
// and after every roster load (sub_82A150B8, sub_82A15228, ...); the boot one
// leaves the built-in roster before the player can change it.
REX_EXTERN(__imp__sub_82A14F40);
extern "C" REX_FUNC(sub_82A14F40) {
  const uint32_t from = uint32_t(ctx.lr);
  __imp__sub_82A14F40(ctx, base);
  static bool upgraded = false;
  if (!upgraded && from == 0x829CD73C) {
    upgraded = true;
    nhl::live::RememberRoster(ctx, base);
    nhl::saves::UpgradeOldRosterSaves(ctx, base);
    nhl::saves::ConvertSavesForPwhl(ctx, base);
    nhl::saves::RefitRosterSaves(ctx, base);
  }
  static bool saved = false;
  if (saved || from != 0x829CD73C || !nhl::online::Enabled()) return;
  saved = true;
  SaveBuiltinRoster(ctx, base);
}

// A front-end task's update on the game thread (several a frame, from the task tree
// sub_828ADFD8); the online roster check runs below it too, and between two of them
// nothing is in the middle of reading the roster.
REX_EXTERN(__imp__sub_8314E1A0);
extern "C" REX_FUNC(sub_8314E1A0) {
  nhl::online::custom::Tick(ctx, base);
  if (g_gmc_opened.exchange(false, std::memory_order_relaxed) && nhl::online::Enabled()) {
    UseOnlineRoster(ctx, base);
  } else if (g_main_menu.load(std::memory_order_relaxed) && !nhl::online::custom::Saving()) {
    RestorePlayerRoster(ctx, base);
  }
  __imp__sub_8314E1A0(ctx, base);
}

// SaveLoad's compressed file writer. r4 receives the length-prefixed
// compressed section. Leave the rest of the native save flow untouched.
REX_EXTERN(__imp__sub_82BB7F58);
extern "C" REX_FUNC(sub_82BB7F58) {
  const auto writer = ctx.r3.u32, output = ctx.r4.u32;
  __imp__sub_82BB7F58(ctx, base);
  if (!output || !nhl::online::custom::Saving()) return;
  const auto name = REX_LOAD_U32(writer + 48);
  if (name && std::memcmp(base + name, "rosters", 8) == 0)
    nhl::online::custom::CopySaveSection(base + output, ctx.r3.u32);
}

// The game's Load Roster (also the profile's at sign-in) and its import: keep the roster
// save it loads and the version it leaves, to load that same save again after online play.
REX_EXTERN(__imp__sub_82BB6F98);
extern "C" REX_FUNC(sub_82BB6F98) {
  g_save_loading.clear();
  __imp__sub_82BB6F98(ctx, base);
  if (!g_save_loading.empty()) {
    REXLOG_INFO("[roster] a roster save loaded ({} bytes, version {})", g_save_loading.size(), RosterVersion(ctx, base));
    if (const char* dir = std::getenv("NHL_ROSTER_UPGRADE_DUMP"); dir && *dir) {
      const auto loaded = ExportRosterSave(ctx, base);
      std::ofstream(std::filesystem::path(dir) / "loaded.db", std::ios::binary)
          .write(reinterpret_cast<const char*>(loaded.data()), std::streamsize(loaded.size()));
    }
  }
  if (g_save_loading.empty() || !nhl::online::Enabled()) return;
  g_save = std::move(g_save_loading);
  g_save_loading.clear();
  g_save_version = RosterVersion(ctx, base);
}
REX_EXTERN(__imp__sub_827AE8F8);
extern "C" REX_FUNC(sub_827AE8F8) {
  // sub_82BB6F98's import of the roster save (it also loads small saves of other kinds).
  if (uint32_t(ctx.lr) == 0x82BB702C && ctx.r5.u32 > (1u << 20))
    g_save_loading.assign(base + ctx.r4.u32, base + ctx.r4.u32 + ctx.r5.u32);
  __imp__sub_827AE8F8(ctx, base);
}

REX_EXTERN(__imp__sub_831E74F8);
extern "C" REX_FUNC(sub_831E74F8) {
  const uint32_t sp = ctx.r1.u32 - 176, ver = ctx.r5.u32;
  const char* server = ver ? reinterpret_cast<const char*>(base + ver) : "";
  if (nhl::online::Enabled()) {
    if (*server) nhl::online::custom::Tick(ctx, base);
    if (!nhl::online::custom::Keep(server)) UseOnlineRoster(ctx, base);
  }
  __imp__sub_831E74F8(ctx, base);
  if (!nhl::online::Enabled()) return;
  if (*server) nhl::online::custom::Checked(server, ctx.r3.u32 != 0);
  if (nhl::online::Trace())
    REXLOG_INFO("[online] roster check: server '{}' local '{}' -> {}", server,
                reinterpret_cast<const char*>(base + sp + 80), ctx.r3.u32);
  if (!*server) ctx.r3.u64 = 1;
}
