// GM Connected with 32 teams (documentation/online/gmc-32-teams.md): the switch the changed game functions
// (gmc32_patched.gen.cpp, made by tools/codegen/gmc32_gen.py) read.
#pragma once

#include <cstdint>

// 1 while a league of 32 NHL teams is in use: GM Connected's, or an offline Season / Be a GM / Be a Pro made
// with the 32-team roster (documentation/game/bagm-32-teams.md). 0 with the game's 30. online/client/gm-connected/gmc32.cpp sets it.
extern "C" int nhl_gmc32;
// 1 when those 32 teams are an offline league's (the roster's slots), 0 in GM Connected (the service's keys).
extern "C" int nhl_gmc32_offline;

// A team count: `a` in the game's own 30-team league, `b` in GM Connected's 32.
#define GMC32(a, b) (nhl_gmc32 ? (b) : (a))

// Dev: with NHL_GMC32_PROBE=1, the first call of each probed function is logged.
extern "C" void nhl_gmc32_probe(uint32_t function);

// GM Connected's league service is in use (32 NHL teams) / an offline league is set up (30).
extern "C" void nhl_gmc32_enter();
extern "C" void nhl_gmc32_leave();

// Dev: with NHL_GMC32_PROBE=1, logs a note (a function and two values).
extern "C" void nhl_gmc32_note(uint32_t what, uint32_t a, uint32_t b);

// The front end makes its "series" of kind `kind` (sub_82A731E0): GM Connected's turns the mode on, and so
// does an offline mode's when the roster has 32 teams.
extern "C" void nhl_gmc32_series(uint32_t kind);

// A league is set up (sub_82B28FB0 / sub_82B3DFC8; `lr` its caller, `league` its r3): logged with its teams.
extern "C" void nhl_gmc32_setup(uint8_t* base, uint32_t function, uint32_t lr, uint32_t league);

// The roster in _mods has the 32-team calendars and clubs (tools/content/bagm32_roster.py writes db/teams32.txt).
extern "C" void nhl_gmc32_roster(bool ready);
extern "C" int nhl_gmc32_roster_ready();

// A league's next season's calendar was loaded (sub_82B218E0): `count` games of 28 bytes at `games`, team keys
// from `first`. A league of 30 NHL teams on the 32-team roster drops Seattle's and Vegas's games (places 30 /
// 31). Returns the games kept (offline/franchise/bagm32.cpp).
extern "C" uint32_t nhl_bagm32_calendar(uint8_t* base, uint32_t games, uint32_t count, int32_t first);

// The roster tables' rooms are set (sub_82A07E58): the rows table `table` gets (the game's `rows`; with the
// 32-team roster the calendars get 1,345).
extern "C" uint32_t nhl_gmc32_room(uint32_t table, uint32_t rows);

// A 32-team career's Top Prospects teams (gmc32_sites stage Z): the NHL / AHL group's set-up marks them due, and
// they are added once the league set-up (sub_82B4A540) has set up every group, the CHL's last: keys 124 / 125
// (left out, logged, if they would not stay below 126).
struct PPCContext;
extern "C" void nhl_bagm32_prospects_due();
extern "C" void nhl_bagm32_prospects_now(PPCContext& ctx, uint8_t* base);
extern "C" void nhl_bagm32_after_europe(PPCContext& ctx, uint8_t* base);
// A saved 32-team career is loaded (sub_82B1B9D8): one made before the fix has no Top Prospects teams; they are
// added (keys 124 / 125) before anything reads them.
extern "C" void nhl_bagm32_prospects_loaded(PPCContext& ctx, uint8_t* base);

// A new league's free-agent pass (sub_82B40530, documentation/game/bagm-32-teams.md "Prospects with rights and no club"):
// the roster players with an NHL team's rights and no club are in no club's roster and not in the free-agent
// list, so the league left them out. While the pass reads the free-agent list (sub_82BEB5C8) they are added
// after its `rows` entries, and a player with an NHL team's rights keeps them (and is not made a free agent).
extern "C" void nhl_league_prospects_scope(int on);
extern "C" uint32_t nhl_league_prospects(uint8_t* base, uint32_t rows);
extern "C" uint32_t nhl_league_prospect_row(uint32_t i);
extern "C" uint32_t nhl_league_prospect_id(uint32_t i, uint32_t id);
extern "C" int nhl_league_keeps_rights(uint8_t rights);

// A 32-team career's per-team bytes for Seattle and Vegas (gmc32_sites stage TRACK, offline/franchise/bagm32.cpp): the
// guest address of `team`'s byte of the saved block's array at 0x30000 + `field`. Teams 30 and 31 have theirs in the
// block's unused tail; a team the arrays have no byte for (the farm and junior clubs) gives 0 with `store` set.
extern "C" uint32_t nhl_bagm32_track(uint8_t* base, uint32_t block, uint32_t field, uint32_t team, int store);
// A new career: the two clubs' bytes are empty again.
extern "C" void nhl_bagm32_track_reset(uint8_t* base, uint32_t block);
