// Create Game Session for Online Team Play (the lobby's Team Play sessions, EASHL > Lobby):
// OTP Club Rules on by default (a drop-in with the players' EASHL pros), and an Ejections row
// under Penalties, off by default: off, a major's 5 minutes end and the player comes back (the
// EASHL rule, online/client/match/match_rules.cpp); on, majors bring game misconducts as offline.
//
// The online game settings are numbered 0..26 (sub_831ED858 registers them through
// sub_831ECC80(settings, id, count, values[], labels[], any, any label), with tables by number:
//   0x83A968C8  the key views name it by ("GPEN", "CLBRULE")
//   0x839ACBC8  its game attribute ("Penalties", "ClubRules": what the Blaze game carries; one
//               copy per source file that includes the table, kAttributeTables, and
//               sub_831ECC80 names the setting from the one at 0x83A97868)
//   0x82179FC0  the row's text key, 0x8217A030 its help text key, 0x82179F50 its default
// Every view gets a row for each setting the game registers (47 with the generic OSDK ones),
// made when the view is; a setting registered later is in no view (a row naming it finds
// nothing and the game crashes), so Ejections takes a registered setting RinkSide has no use
// for: 21, EA SPORTS Arena's tournament round (key godTournyRND, attribute
// GodMatchupTournyRound, values 0-3; Arena is gone from the menus, tools/content/ui_patch.py). It is
// registered as attribute "Ejections", values 0/1 labelled TXT_OFF / TXT_ON (Created Plays'
// labels), default 0, texts TXT_EJECTIONS and TXT_EJECTIONS_HELP (tools/content/roster_default.py).
//
// A view's row is set up by sub_831E76E0(view, key, visible, enabled, ?, any allowed,
// default); Online Team Play's views are built by sub_831E99E8 (the searches' views allow any
// value, default -1; the session views have values: Create Game Session, Play With Friends).
// In those session views the Ejections row is shown after Penalties (GPEN), and Club Rules'
// default (0) becomes 1.
//
// NHL_SESSION_TRACE=1 logs Team Play's view rows; NHL_SESSION_SETTINGS=0 turns all this off.
//
// What the Create Game Session screen shows is not the view's rows but the settings group's own
// settings (the settings adaptor: SetContext sub_8327BD60, GetSettingsArray sub_8327BE20): a
// setting's bytes +12 (changeable), +13 (shown) and +57 (sent as a game attribute), and its
// value object at +52 (+52 current value, +56 default). The lobby's sessions use the room view
// O_V_ROOM. So Ejections gets Penalties' flags when those settings are listed and when the
// session is made, and Club Rules starts at its default (on) each time they are opened.

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>
#ifdef __APPLE__
#include "shared/app/macos/guest_pages.h"
#endif
#include <rex/types.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "generated/default/nhllegacy_init.h"
#include "online/client/network/online.h"
#include "online/client/match/private_roster.h"

REX_EXTERN(__imp__sub_831E76E0);
REX_EXTERN(__imp__sub_831E99E8);

namespace {

constexpr uint32_t kEjections = 21;      // godTournyRND
constexpr uint32_t kMidJoins = 18;      // godStarLevel: Allow Mid-Game Joining (Blaze midmatch_flow.rs takes_joins)
constexpr uint32_t kSkaters = 20;        // godTournyID: numeric Drop-In format
constexpr uint32_t kArcade = 33;         // Separate from standard 3v3 in the replicated Skaters attribute.
constexpr uint32_t kCreatedPlays = 6;
constexpr uint32_t kPeriodLength = 1;  // minutes: 3 (online/client/match/period_length.cpp), 5, 10, 15, 20
constexpr uint32_t kClubRules = 8;    // registered before it, values 0/1 labelled TXT_OFF/TXT_ON
constexpr uint32_t kKeys = 0x83A968C8, kLabels = 0x82179FC0, kHelp = 0x8217A030, kDefaults = 0x82179F50;
constexpr uint32_t kAttributeTables[] = {0x839ACBC8, 0x839C99B0, 0x839CEC40, 0x83A015C0, 0x83A0DA90, 0x83A142D8,
                                         0x83A34040, 0x83A367E8, 0x83A5EDA8, 0x83A63610, 0x83A75400, 0x83A79778,
                                         0x83A7DC80, 0x83A7FFB8, 0x83A90F98, 0x83A97868, 0x83AA2068};

thread_local bool g_otp_views = false;
std::atomic<bool> g_ready{false};       // setting 21 is Ejections
std::atomic<bool> g_skaters_ready{false};  // setting 20 is Skaters
std::atomic<bool> g_mid_joins_ready{false};  // setting 18 is MidJoins
uint32_t g_off = 0, g_on = 0;           // the TXT_OFF / TXT_ON keys (Created Plays' labels)

bool Trace() {
  static const bool on = [] { const char *v = std::getenv("NHL_SESSION_TRACE"); return v && *v == '1'; }();
  return on;
}
bool Enabled() {
  static const bool on = [] { const char *v = std::getenv("NHL_SESSION_SETTINGS"); return !(v && *v == '0'); }();
  return on;
}

uint32_t LoadWord(uint8_t *base, uint32_t va) {
  uint32_t be;
  std::memcpy(&be, base + va, 4);
  return (be >> 24) | ((be >> 8) & 0xFF00) | ((be << 8) & 0xFF0000) | (be << 24);
}

void StoreWord(uint8_t *p, uint32_t value) {
  const uint32_t be = (value >> 24) | ((value >> 8) & 0xFF00) | ((value << 8) & 0xFF0000) | (value << 24);
  std::memcpy(p, &be, 4);
}

// A word of the game's image (the text tables are in its read-only data).
void StoreImage(uint8_t *base, uint32_t va, uint32_t value) {
  uint8_t *p = base + va;
#ifdef __APPLE__
  uint32_t word;
  StoreWord(reinterpret_cast<uint8_t*>(&word), value);
  if (!nhl::mac::WriteData(p, &word, sizeof(word)))
    REXLOG_WARN("[session] cannot update setting at {:08X}", va);
#else
#ifdef _WIN32
  DWORD old = 0;
  const bool changed = VirtualProtect(p, 4, PAGE_READWRITE, &old) != 0;
#endif
  StoreWord(p, value);
#ifdef _WIN32
  if (changed) VirtualProtect(p, 4, old, &old);
#endif
#endif
}

uint32_t GuestAlloc(uint32_t size) {
  const uint32_t p = REX_KERNEL_MEMORY()->SystemHeapAlloc((size + 7) & ~7u);
  if (p) std::memset(REX_KERNEL_MEMORY()->TranslateVirtual<uint8_t *>(p), 0, size);
  return p;
}

uint32_t GuestText(const char *text) {
  const uint32_t n = uint32_t(std::strlen(text)) + 1;
  const uint32_t p = GuestAlloc(n);
  if (p) std::memcpy(REX_KERNEL_MEMORY()->TranslateVirtual<uint8_t *>(p), text, n);
  return p;
}

bool IsText(uint8_t *base, uint32_t va, const char *text) {
  return va && std::memcmp(base + va, text, std::strlen(text) + 1) == 0;
}

std::string Text(uint8_t *base, uint32_t va) {
  std::string s;
  for (uint32_t i = 0; va && i < 48; ++i) {
    const char c = char(base[va + i]);
    if (!c) break;
    s += c;
  }
  return s;
}

// A setting of EA SPORTS Arena's becomes RinkSide's: its texts, default and attribute, before it is
// registered. `key` and `was`: the names it has in the game, to be sure of it.
bool Define(uint8_t *base, uint32_t id, const char *key, const char *was, const char *name, const char *text,
            const char *text_help, uint32_t deflt) {
  if (!IsText(base, LoadWord(base, kKeys + 4 * id), key)) {
    REXLOG_WARN("[session-settings] setting {} is not Arena's {}: no {} row", id, key, name);
    return false;
  }
  const uint32_t attribute = GuestText(name), label = GuestText(text), help = GuestText(text_help);
  if (!attribute || !label || !help) return false;
  for (const uint32_t table : kAttributeTables)
    if (IsText(base, LoadWord(base, table + 4 * id), was) && IsText(base, LoadWord(base, table + 4 * 8), "ClubRules"))
      StoreImage(base, table + 4 * id, attribute);
  StoreImage(base, kLabels + 4 * id, label);
  StoreImage(base, kHelp + 4 * id, help);
  StoreImage(base, kDefaults + 4 * id, deflt);
  return true;
}

// Registers a setting with the values 0 and 1, labelled Off and On.
bool OffOn(PPCContext &ctx, uint8_t *base) {
  const uint32_t list = GuestAlloc(16);
  if (!list) return false;
  uint8_t *p = base + list;
  StoreWord(p, 0);
  StoreWord(p + 4, 1);
  StoreWord(p + 8, g_off);
  StoreWord(p + 12, g_on);
  ctx.r5.u64 = 2;
  ctx.r6.u64 = list;
  ctx.r7.u64 = list + 8;
  ctx.r8.u64 = 0;  // a list of values, no "any"
  ctx.r9.u64 = 0;
  return true;
}

}  // namespace

namespace nhl::online {

// sub_831ECC80's hook (online/client/match/period_length.cpp) calls this first, with its arguments.
void BeforeSettingRegistered(PPCContext &ctx, uint8_t *base) {
  if (!Enabled()) return;
  // OTP Club Rules' own default (a session's settings start from it), before it is registered.
  static std::atomic<bool> club_rules{false};
  if (!club_rules.exchange(true) && LoadWord(base, kDefaults + 4 * kClubRules) == 0)
    StoreImage(base, kDefaults + 4 * kClubRules, 1);
  const uint32_t id = ctx.r4.u32, count = ctx.r5.u32, values = ctx.r6.u32, labels = ctx.r7.u32;
  if (id == kCreatedPlays && count == 2 && values && labels && LoadWord(base, values) == 0 &&
      LoadWord(base, values + 4) == 1) {
    g_off = LoadWord(base, labels);
    g_on = LoadWord(base, labels + 4);
    return;
  }
  if (id == kSkaters) {
    if (!Define(base, kSkaters, "godTournyID", "GodMatchupTournyID", "Skaters", "TXT_SKATERS", "RS_DROP_IN_FORMAT_HELP", 5)) return;
    const uint32_t list = GuestAlloc(24), five = GuestText("TXT_SKATERS_5"), three = GuestText("TXT_SKATERS_3");
    const uint32_t arcade = GuestText("RS_ARCADE_THREES");
    if (!list || !five || !three || !arcade) return;
    uint8_t *p = base + list;
    StoreWord(p, 5);
    StoreWord(p + 4, 3);
    StoreWord(p + 8, kArcade);
    StoreWord(p + 12, five);
    StoreWord(p + 16, three);
    StoreWord(p + 20, arcade);
    ctx.r5.u64 = 3;
    ctx.r6.u64 = list;
    ctx.r7.u64 = list + 12;
    ctx.r8.u64 = 0;  // a list of values, no "any"
    ctx.r9.u64 = 0;
    g_skaters_ready = true;
    REXLOG_INFO("[session-settings] setting {} registered as Skaters (5 / 3 / Arcade Threes)", kSkaters);
    return;
  }
  if (!g_off || !g_on) return;
  if (id == kMidJoins) {
    if (!Define(base, kMidJoins, "godStarLevel", "GodSkillMatchupLevel", "MidJoins", "RS_MID_JOINS", "RS_MID_JOINS_HELP", 1) ||
        !OffOn(ctx, base))
      return;
    g_mid_joins_ready = true;
    REXLOG_INFO("[session-settings] setting {} registered as MidJoins (off / on)", kMidJoins);
    return;
  }
  if (id != kEjections || !Define(base, kEjections, "godTournyRND", "GodMatchupTournyRound", "Ejections", "TXT_EJECTIONS",
                                  "TXT_EJECTIONS_HELP", 0) ||
      !OffOn(ctx, base))
    return;
  g_ready = true;
  REXLOG_INFO("[session-settings] setting {} registered as Ejections (off / on)", kEjections);
}

}  // namespace nhl::online

// Dumps a view's rows (NHL_SESSION_TRACE).
void DumpRows(uint8_t *base, uint32_t view) {
  const uint32_t count = LoadWord(base, view + 32), data = LoadWord(base, view + 28);
  for (uint32_t i = 0; i < count && i < 64 && data; ++i) {
    const uint32_t e = LoadWord(base, data + 4 * i);
    REXLOG_INFO("[session-settings]  {} row {} '{}' flags {:08X} value '{}' default '{}'", Text(base, view + 52), i,
                Text(base, LoadWord(base, e + 12)), LoadWord(base, e + 20), Text(base, e + 24), Text(base, e + 36));
  }
}

// The lobby room's session view, O_V_ROOM: set up (sub_831EBBF0) each time a room's session is.
void RoomView(PPCContext &ctx, uint8_t *base, uint32_t view) {
  if (Trace()) {
    REXLOG_INFO("[session-settings] room view {:08X}", view);
    DumpRows(base, view);
  }
}

extern "C" REX_FUNC(sub_831E99E8) {
  g_otp_views = true;
  __imp__sub_831E99E8(ctx, base);
  g_otp_views = false;
}

extern "C" REX_FUNC(sub_831E76E0) {
  if (Trace() && !g_otp_views)
    REXLOG_INFO("[session-settings] other view {:08X} {} row '{}' (default {})", ctx.r3.u32, Text(base, ctx.r3.u32 + 52),
                Text(base, ctx.r4.u32), int32_t(ctx.r9.u32));
  if (!g_otp_views || !Enabled()) {
    const uint32_t view = ctx.r3.u32, key = ctx.r4.u32;
    __imp__sub_831E76E0(ctx, base);
    if (Enabled() && Text(base, view + 52) == "O_V_ROOM" && IsText(base, key, "SHSKMTCH")) RoomView(ctx, base, view);
    return;
  }
  const uint32_t view = ctx.r3.u32, key = ctx.r4.u32, deflt = ctx.r9.u32;
  const uint64_t r5 = ctx.r5.u64, r6 = ctx.r6.u64, r7 = ctx.r7.u64;
  if (Trace())
    REXLOG_INFO("[session-settings] view {:08X} {} row '{}' ({} {} {} {}, default {})", view, Text(base, view + 52),
                Text(base, key), ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32, int32_t(deflt));
  const bool session = deflt != 0xFFFFFFFFu;  // a view with values, not a search's "any"
  if (session && deflt == 0 && IsText(base, key, "CLBRULE")) {
    ctx.r9.u64 = 1;
    REXLOG_INFO("[session-settings] view {:08X}: OTP Club Rules on by default", view);
  }
  __imp__sub_831E76E0(ctx, base);
  if (session && g_skaters_ready && IsText(base, key, "CLBRULE")) {
    ctx.r3.u64 = view;
    ctx.r4.u64 = LoadWord(base, kKeys + 4 * kSkaters);
    ctx.r5.u64 = r5;
    ctx.r6.u64 = r6;
    ctx.r7.u64 = r7;
    ctx.r8.u64 = 0;
    ctx.r9.u64 = 5;
    __imp__sub_831E76E0(ctx, base);
    REXLOG_INFO("[session-settings] view {:08X}: Skaters (5) under OTP Club Rules", view);
  }
  if (session && g_mid_joins_ready && IsText(base, key, "CLBRULE")) {
    ctx.r3.u64 = view;
    ctx.r4.u64 = LoadWord(base, kKeys + 4 * kMidJoins);
    ctx.r5.u64 = r5;
    ctx.r6.u64 = r6;
    ctx.r7.u64 = r7;
    ctx.r8.u64 = 0;
    ctx.r9.u64 = 1;
    __imp__sub_831E76E0(ctx, base);
    REXLOG_INFO("[session-settings] view {:08X}: MidJoins (on) under OTP Club Rules", view);
  }
  if (session && g_ready && IsText(base, key, "GPEN")) {
    ctx.r3.u64 = view;
    ctx.r4.u64 = LoadWord(base, kKeys + 4 * kEjections);
    ctx.r5.u64 = r5;
    ctx.r6.u64 = r6;
    ctx.r7.u64 = r7;
    ctx.r8.u64 = 0;
    ctx.r9.u64 = 0;
    __imp__sub_831E76E0(ctx, base);
    REXLOG_INFO("[session-settings] view {:08X}: Ejections (off) under Penalties", view);
    if (Trace()) {
      const uint32_t count = LoadWord(base, view + 32), data = LoadWord(base, view + 28);
      for (uint32_t i = 0; i < count && i < 64 && data; ++i) {
        const uint32_t e = LoadWord(base, data + 4 * i);
        REXLOG_INFO("[session-settings]  {} row {} '{}' flags {:08X} value '{}' default '{}'", Text(base, view + 52), i,
                    Text(base, LoadWord(base, e + 12)), LoadWord(base, e + 20), Text(base, e + 24), Text(base, e + 36));
      }
    }
  }
}

// NHL_SESSION_TRACE: the Apt settings adaptor's SetContext(group, view) and GetSettingsArray().
REX_EXTERN(__imp__sub_8326E018);
REX_EXTERN(__imp__sub_8326E078);
extern "C" REX_FUNC(sub_8326E018) {
  __imp__sub_8326E018(ctx, base);
  if (Trace()) {
    const uint32_t adaptor = REX_LOAD_U32(0x83C1AB7C);
    const uint32_t group = adaptor ? REX_LOAD_U32(adaptor + 96) : 0, vt = group ? REX_LOAD_U32(group) : 0;
    REXLOG_INFO("[session-settings] adaptor {:08X} SetContext: group object {:08X} vtable {:08X} [28] {:08X} [32] {:08X}",
                adaptor, group, vt, vt ? REX_LOAD_U32(vt + 28) : 0, vt ? REX_LOAD_U32(vt + 32) : 0);
  }
}
extern "C" REX_FUNC(sub_8326E078) {
  __imp__sub_8326E078(ctx, base);
}

// NHL_SESSION_TRACE: the settings adaptor's SetContext(group name, view name) (sub_8327BD60):
// the group (this+24) and view (this+28) it found.
REX_EXTERN(__imp__sub_8327BD60);


// The settings adaptor's SetContext (sub_8327BD60): a screen opens a group's view. A setting's
// value object (setting +52) holds its value count (+48), current value (+52) and default
// (+56). Club Rules' default is 1 (BeforeSettingRegistered), but a session's settings keep the value
// of the last one; opening a Team Play session's settings (O_V_ROOM, OCS) starts Club Rules
// at its default again (on), which the player can still turn off there. So does Allow Mid-Game Joining.
void StartClubRulesOn(uint8_t *base, uint32_t adaptor_settings) {
  if (!Enabled() || !adaptor_settings) return;
  const uint32_t g = REX_LOAD_U32(adaptor_settings + 24), v = REX_LOAD_U32(adaptor_settings + 28);
  const std::string name = v ? Text(base, v + 52) : "";
  if (Trace()) REXLOG_INFO("[session-settings] SetContext -> group {:08X} view {:08X} '{}'", g, v, name);
  if (!g || (name != "O_V_ROOM" && name != "OCS")) return;
  const uint32_t n = REX_LOAD_U32(g + 36), data = REX_LOAD_U32(g + 32);
  for (uint32_t i = 0; i < n && i < 64 && data; ++i) {
    const uint32_t e = REX_LOAD_U32(data + 4 * i);
    if (!IsText(base, e + 20, "CLBRULE") && !(g_mid_joins_ready && IsText(base, e + 20, "godStarLevel"))) continue;
    const uint32_t value = REX_LOAD_U32(e + 52);
    if (!value || REX_LOAD_U32(value + 48) != 2 || REX_LOAD_U32(value + 56) != 1) continue;
    REX_STORE_U32(value + 52, 1);
    if (Trace()) REXLOG_INFO("[session-settings] {}: {} starts on", name, Text(base, e + 20));
  }
}

// The settings adaptor's GetSettingsArray (sub_8327BE20; this+24 the group, this+28 the view)
// lists the group's settings by their own flags: byte +12 changeable, +13 shown, +57 sent as a
// game attribute; the game sets them for the settings a screen uses. In a Team Play session's
// settings (the lobby's room view O_V_ROOM, Create Game Session's OCS) Ejections gets
// Penalties' flags, so its row follows Penalties and the session carries it.
void ShowEjections(uint8_t *base, uint32_t adaptor_settings) {
  if (!Enabled() || !g_ready || !adaptor_settings) return;
  const uint32_t g = REX_LOAD_U32(adaptor_settings + 24), v = REX_LOAD_U32(adaptor_settings + 28);
  const std::string name = v ? Text(base, v + 52) : "";
  if (!g || (name != "O_V_ROOM" && name != "OCS")) return;
  const uint32_t n = REX_LOAD_U32(g + 36), data = REX_LOAD_U32(g + 32);
  uint32_t pen = 0, eject = 0;
  for (uint32_t i = 0; i < n && i < 64 && data; ++i) {
    const uint32_t e = REX_LOAD_U32(data + 4 * i);
    if (IsText(base, e + 20, "GPEN")) pen = e;
    if (IsText(base, e + 20, "godTournyRND")) eject = e;
  }
  if (!pen || !eject) return;
  for (const uint32_t at : {12u, 13u, 56u, 57u}) REX_STORE_U8(eject + at, REX_LOAD_U8(pen + at));
  if (Trace()) REXLOG_INFO("[session-settings] {}: Ejections flagged as Penalties", name);
}

// A setting's current value (its value object at +52: +48 the number of values, +52 the current
// one, +56 the default).
uint32_t SettingValue(uint32_t setting, uint8_t *base) {
  const uint32_t value = setting ? REX_LOAD_U32(setting + 52) : 0;
  return value ? REX_LOAD_U32(value + 52) : 0;
}

// Skaters (setting 20) in a Team Play session's settings: shown, changeable and sent as the game's
// "Skaters" attribute only while OTP Club Rules is on (it gets Club Rules' flags); with Club Rules
// off it is hidden, not sent, and back to 5.
void ShowSkaters(uint8_t *base, uint32_t adaptor_settings) {
  if (!Enabled() || !g_skaters_ready || !adaptor_settings) return;
  const uint32_t g = REX_LOAD_U32(adaptor_settings + 24), v = REX_LOAD_U32(adaptor_settings + 28);
  const std::string name = v ? Text(base, v + 52) : "";
  if (!g || (name != "O_V_ROOM" && name != "OCS")) return;
  const uint32_t n = REX_LOAD_U32(g + 36), data = REX_LOAD_U32(g + 32);
  uint32_t rules = 0, skaters = 0, max_players = 0;
  for (uint32_t i = 0; i < n && i < 64 && data; ++i) {
    const uint32_t e = REX_LOAD_U32(data + 4 * i);
    if (IsText(base, e + 20, "CLBRULE")) rules = e;
    if (IsText(base, e + 20, "godTournyID")) skaters = e;
    if (IsText(base, e + 20, "O_MAX")) max_players = e;
  }
  if (Trace())
    for (uint32_t i = 0; i < n && i < 64 && data; ++i) {
      const uint32_t e = REX_LOAD_U32(data + 4 * i), value = REX_LOAD_U32(e + 52);
      REXLOG_INFO("[session-settings] {} setting {} '{}' value {} (of {}) flags {} {} {}", name, i, Text(base, e + 20),
                  value ? int32_t(REX_LOAD_U32(value + 52)) : -1, value ? REX_LOAD_U32(value + 48) : 0,
                  REX_LOAD_U8(e + 12), REX_LOAD_U8(e + 13), REX_LOAD_U8(e + 57));
    }
  if (!rules || !skaters) return;
  // The screen lists the group's settings in their order: Skaters (registered 20th, after Penalties'
  // group) moves to right after OTP Club Rules, the settings between them one place down.
  {
    uint32_t at_rules = n, at_skaters = n;
    for (uint32_t i = 0; i < n && i < 64; ++i) {
      const uint32_t e = REX_LOAD_U32(data + 4 * i);
      if (e == rules) at_rules = i;
      if (e == skaters) at_skaters = i;
    }
    if (at_rules < n && at_skaters < n && at_skaters > at_rules + 1) {
      for (uint32_t i = at_skaters; i > at_rules + 1; --i) REX_STORE_U32(data + 4 * i, REX_LOAD_U32(data + 4 * (i - 1)));
      REX_STORE_U32(data + 4 * (at_rules + 1), skaters);
      if (Trace()) REXLOG_INFO("[session-settings] {}: Skaters moved under OTP Club Rules", name);
    }
  }
  const bool on = SettingValue(rules, base) == 1;
  for (const uint32_t at : {12u, 13u, 56u, 57u}) REX_STORE_U8(skaters + at, on ? REX_LOAD_U8(rules + at) : 0);
  const uint32_t value = REX_LOAD_U32(skaters + 52);
  // The Skaters value as last seen (this function runs each time the screen lists the settings).
  static uint32_t seen_value = 0, seen_skaters = 0;
  if (value != seen_value) seen_value = value, seen_skaters = value ? REX_LOAD_U32(value + 52) : 0;
  if (!on && value) REX_STORE_U32(value + 52, REX_LOAD_U32(value + 56));
  // NHL_TEST_SKATERS=3 (rigs, scripts/otp_match.ps1 -ThreeOnThree): a session this copy creates is 3 on 3
  // (once per run, so the row still changes by hand).
  {
    static const uint32_t test_three = [] {
      const char *v = std::getenv("NHL_TEST_SKATERS");
      if (v && !std::strcmp(v, "33")) return kArcade;
      return v && !std::strcmp(v, "3") ? 3u : 0u;
    }();
    static bool applied = false;
    if (test_three && on && value && !applied && REX_LOAD_U32(value + 52) == 5) {
      applied = true;
      REX_STORE_U32(value + 52, test_three);
      REXLOG_INFO("[session-settings] {}: NHL_TEST_SKATERS: Skaters {}", name, test_three);
    }
  }
  // Arcade always uses three minutes. Standard formats only set a default when changed.
  const uint32_t format = value ? REX_LOAD_U32(value + 52) : 5;
  const bool short_sides = format == 3 || format == kArcade;
  if (value && (format != seen_skaters || format == kArcade)) {
    seen_skaters = format;
    const uint32_t key = LoadWord(base, kKeys + 4 * kPeriodLength);
    for (uint32_t i = 0; i < n && i < 64 && key; ++i) {
      const uint32_t e = REX_LOAD_U32(data + 4 * i), period = REX_LOAD_U32(e + 52);
      if (!period || Text(base, e + 20) != Text(base, key)) continue;
      const uint32_t minutes = short_sides ? 3 : 5;
      if (REX_LOAD_U32(period + 52) == minutes) break;
      REX_STORE_U32(period + 52, minutes);
      REXLOG_INFO("[session-settings] {}: Skaters {}, Period Length {} minutes", name, seen_skaters, minutes);
    }
  }
  // 3 on 3: 8 players at most (Max Number of Players, O_MAX), so the session is made for 8 and each side
  // holds 4 (Team Play's sides are half the session: G, C, D and one wing).
  const uint32_t max_value = max_players ? REX_LOAD_U32(max_players + 52) : 0;
  if (on && short_sides && max_value && int32_t(REX_LOAD_U32(max_value + 52)) > 8) {
    REX_STORE_U32(max_value + 52, 8);
    REXLOG_INFO("[session-settings] {}: 3 on 3, Max Number of Players 8", name);
  }
  if (Trace())
    REXLOG_INFO("[session-settings] {}: Skaters {} (value {})", name, on ? "shown" : "hidden", SettingValue(skaters, base));
}

// Allow Mid-Game Joining (setting 18) in a Team Play session's settings: right under Skaters, with OTP Club
// Rules' flags while that is on (only those matches can be joined in progress), else hidden and not sent.
void ShowMidJoins(uint8_t *base, uint32_t adaptor_settings) {
  if (!Enabled() || !g_mid_joins_ready || !adaptor_settings) return;
  const uint32_t g = REX_LOAD_U32(adaptor_settings + 24), v = REX_LOAD_U32(adaptor_settings + 28);
  const std::string name = v ? Text(base, v + 52) : "";
  if (!g || (name != "O_V_ROOM" && name != "OCS")) return;
  const uint32_t n = REX_LOAD_U32(g + 36), data = REX_LOAD_U32(g + 32);
  uint32_t rules = 0, joins = 0, at_rules = 0, at_joins = 0, above = 0;
  for (uint32_t i = 0; i < n && i < 64 && data; ++i) {
    const uint32_t e = REX_LOAD_U32(data + 4 * i);
    if (IsText(base, e + 20, "CLBRULE")) rules = e, at_rules = i;
    if (IsText(base, e + 20, "godTournyID")) above = i;
    if (IsText(base, e + 20, "godStarLevel")) joins = e, at_joins = i;
  }
  if (!rules || !joins) return;
  // Below Skaters where that row is under Club Rules (ShowSkaters), else below Club Rules itself.
  const uint32_t want = (above == at_rules + 1 ? above : at_rules) + 1;
  if (at_joins > want) {
    for (uint32_t i = at_joins; i > want; --i) REX_STORE_U32(data + 4 * i, REX_LOAD_U32(data + 4 * (i - 1)));
    REX_STORE_U32(data + 4 * want, joins);
  }
  const bool on = SettingValue(rules, base) == 1;
  for (const uint32_t at : {12u, 13u, 56u, 57u}) REX_STORE_U8(joins + at, on ? REX_LOAD_U8(rules + at) : 0);
  if (Trace())
    REXLOG_INFO("[session-settings] {}: MidJoins {} (value {})", name, on ? "shown" : "hidden", SettingValue(joins, base));
}

// The extra row is local to the creation screen. Never register a save
// name or file as a matchmaking attribute.
void RosterSettings(uint8_t* base, uint32_t self, bool reset) {
  if (!self || !nhl::online::Enabled()) return;
  const uint32_t g = REX_LOAD_U32(self + 24), v = REX_LOAD_U32(self + 28);
  const std::string view = v ? Text(base, v + 52) : "";
  int mode = view == "VPAF" ? 1 : 0;
  if (g && (view == "O_V_ROOM" || view == "OCS")) {
    const uint32_t n = REX_LOAD_U32(g + 36), data = REX_LOAD_U32(g + 32);
    bool invite = false, teams = false;
    for (uint32_t i = 0; i < n && i < 64 && data; ++i) {
      const auto e = REX_LOAD_U32(data + 4 * i);
      if (IsText(base, e + 20, "O_PR")) invite = SettingValue(e, base) == 1;
      if (IsText(base, e + 20, "CLBRULE")) teams = SettingValue(e, base) == 0;
    }
    if (invite && teams) mode = 3;
  }
  nhl::online::custom::Settings(mode, reset);
}

REX_EXTERN(__imp__sub_8327BE20);
extern "C" REX_FUNC(sub_8327BE20) {
  ShowEjections(base, ctx.r3.u32);
  ShowSkaters(base, ctx.r3.u32);
  ShowMidJoins(base, ctx.r3.u32);
  RosterSettings(base, ctx.r3.u32, false);
  __imp__sub_8327BE20(ctx, base);
}

// NHL_SESSION_TRACE: the matchmaking adaptor's CreateSession (sub_8326AAB0).
REX_EXTERN(__imp__sub_8326AAB0);
extern "C" REX_FUNC(sub_8326AAB0) {
  if (Trace()) {
    const uint32_t adaptor = REX_LOAD_U32(0x83C1A944), mm = adaptor ? REX_LOAD_U32(adaptor + 96) : 0,
                   vt = mm ? REX_LOAD_U32(mm) : 0;
    REXLOG_INFO("[session-settings] CreateSession: matchmaker {:08X} vtable {:08X} [44] {:08X}", mm, vt,
                vt ? REX_LOAD_U32(vt + 44) : 0);
  }
  // Right before the session is made, as when its settings were listed.
  const uint32_t settings_adaptor = REX_LOAD_U32(0x83C1AB7C);
  ShowEjections(base, settings_adaptor ? REX_LOAD_U32(settings_adaptor + 96) : 0);
  ShowSkaters(base, settings_adaptor ? REX_LOAD_U32(settings_adaptor + 96) : 0);
  ShowMidJoins(base, settings_adaptor ? REX_LOAD_U32(settings_adaptor + 96) : 0);
  __imp__sub_8326AAB0(ctx, base);
}

// NHL_SESSION_TRACE: the game session manager's create (sub_832C19B0: 'gses' manager vtbl[52] fills
// the session's settings from a view, vtbl[4] makes it).
REX_EXTERN(__imp__sub_832C19B0);
extern "C" REX_FUNC(sub_832C19B0) {
  const uint32_t params = ctx.r1.u32 - 592 + 80;
  if (Trace()) REXLOG_INFO("[session-settings] create session from view '{}', params {:08X}", Text(base, ctx.r4.u32), params);
  __imp__sub_832C19B0(ctx, base);
  if (Trace()) {
    for (uint32_t o = 0; o < 436; o += 32) {
      std::string w;
      for (uint32_t k = 0; k < 32; k += 4) {
        const uint32_t v = REX_LOAD_U32(params + o + k);
        w += fmt::format(" {:08X}", v);
      }
      REXLOG_INFO("[session-settings]  params +{:03X}:{}", o, w);
    }
  }
}

extern "C" REX_FUNC(sub_8327BD60) {
  const uint32_t self = ctx.r3.u32;
  __imp__sub_8327BD60(ctx, base);
  StartClubRulesOn(base, self);
  RosterSettings(base, self, true);
}
