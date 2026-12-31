# Offline Season, Be a GM and Be a Pro with 32 teams

Offline leagues (Season, Be a GM, Be a Pro / Live the Life) have the 32 NHL teams of 2026-27 (Utah in the
Central, Seattle and Vegas in the Pacific), the real 2026-27 calendar (84 games a team), and an AHL of 32 clubs
with its real 2026-27 calendar (72 games a club), Coachella Valley (Seattle's farm club) and Henderson (Vegas's)
among them. It is GM Connected's 32-team code (documentation/online/gmc-32-teams.md, tools/codegen/gmc32_sites.py) switched on for offline
leagues by the roster, plus the offline-only parts of the Puck Peak Legacy Updater's PS3 game patch
(github.com/MatusRiedl, MIT, `legacy_roster/gamepatch.py`).

## Live Start (new Be a GM careers)

Open **Career → Be a GM → New → Quick Settings**. Use left or right to switch **Live Start**
from **Off** to **On**, then advance to team selection. It starts off for every new career.
The game compares the active roster version with the one it read from the installed 32-team
`db/nhlng.db` at boot, before profile roster saves load. A mod replacing that file or a different
active roster disables the option. Keep Starting Rosters on Current, Season Starting Date on
Regular Season and Fantasy Draft off. Live Start locks these three settings while enabled.
No separate roster download or account is required.

The first download takes several minutes. B cancels the download. Wait for **Live Start On**,
choose the team, then answer the normal salary cap prompt and save. If a feed is unavailable,
go back to Quick Settings and enable Live Start again to retry. The importer works only on a new regular
season with the installed calendar (84 NHL and 72 AHL games per team). It rejects stale, missing or inconsistent
schedules. Use the player's local date shifted back 11 years, so December 23, 2026 becomes
December 23, 2015. A game in progress remains unplayed until the feed marks it final.

- `offline/franchise/live_settings.inc` adds the row to the Quick Settings list in `gamesettings.big`
  for the new dynasty flow. The generated cache holds two equal-size variants because the Mac
  loader checks replacement lengths. The mounted default disables the toggle. With the online
  roster active, the loader serves the enabled version. APT traces carry the selection to the
  host, which checks the roster again before the download. The profile never stores the flag.
- `offline/franchise/live_start.cpp` owns the setup screen, input and download job. Both native overlays
  use the same status. Only new league setup arms the import. The shared league reader does nothing
  to an existing save. Download threads never access the guest.
- `live_data.cpp` reads NHL club schedules, rosters, stats and Gamecenter reports, AHL HockeyTech
  season, team and game feeds, and CapWages contracts. The user directory's `live-start-games.json`
  caches completed box scores by game ID and result. Every new start refreshes the schedules, rosters,
  season totals and contracts online. Delete that cache to refresh historical game details.
- `live_league.cpp` updates the new dynasty in a private export before the league reader runs.
  `shared/rosters/tdb.h` provides the same bit-field and CRC routines used by roster migration.
  The import checks the edited records on readback and restores the original export on mismatch.
  The game's league state cache also needs the date and regular-season flags before the first save.
- The save also contains a 950-record GM event queue outside the compressed tables. Run
  the guest end-of-day handler (`sub_82BBA5E8`) through yesterday with its listeners suspended
  during setup. Otherwise months of queued events replay on day one and overwrite a menu
  listener. Keep the new-career flag 96 set for the first advance to initialize
  GM Tracker and CPU management. The save checker inspects the first pending daily event independently of state 0.
- Players keep their existing IDs and ratings. Names, birth dates and position distinguish players.
  Missing names use spare contracted players of the same role, preferring the same organization.
  A player who moved keeps one season line per league. A historical player with no matching
  player or available substitute can be absent from the leaders. Unreported stats such as AHL
  skater ice time can be zero. The import does not recreate individual trade or injury events.
- Contracts use the current club's share of the cap hit, in the roster's $5,000 units relative
  to the game's $71.4 million cap. The import applies available remaining term, two-way status
  and extensions. Keep 20 dressed players per club. Injured reserve counts toward the game's
  active roster, so excess scratches stay in the organization on the affiliate.

### Verifying a Live Start

On a disposable profile, check that a new career with the option off starts in September.
Repeat with a custom roster and check that Live Start stays off when pressing right. With the installed roster, start
a live career, save, reload and check the date, team record and ability to advance. Check
the initial save from the repo root (supply the actual date of creation if checking later).
Add `--advanced "/path/to/later save"` to verify the new games and GM state after an advance.

```sh
python3 tools/e2e/verify_gm_live_start.py "/path/to/DYNASTY file" --date 2026-12-23 --report out/live-start.json
```

## The roster (`tools/content/bagm32_roster.py`)

Run on the roster pack's `_mods/db` after `tools/content/gmc32_db.py`:

- `nhlschedule` / `favoriteteamschedule`: the 1,344 games of 2026-27 (Puck Peak's data pack, trimmed to 84 a team
  as its `ALL_PATCH` calendar, no All-Star row); `nhlfutureschedule` (every later season's calendar): the same a
  week later (the game's new year is 11 September; season 2's preseason has to start after it, Puck Peak's
  `FUTURE_DAYS`). Their room is 1,345 rows.
- Utah, Seattle and Vegas in their 2026-27 divisions.
- Seattle's and Vegas's players under contract with their team's rights (the roster had them unsigned, and a
  league's first day takes unsigned players off their teams). A right is team + 1, so Vegas's is 32: the roster's
  `exhibitionplayerbiotable.proteam` gets six bits (in `db/nhlng.db` and `db/nhlng-meta.xml`).
- Coachella Valley (slot 234) and Henderson (235): switched on, in the AHL's Pacific, their parent club's look
  (the game has no art of theirs), 20 players each (the deepest AHL clubs' spare players, then free agents), on
  two-way deals with the parent's rights; their lines are dealt as a full NHL team's.
- The AHL clubs in their 2026-27 divisions, the AHL's 2026-27 calendar of 32 clubs (`ahlschedule`, 1,152 games,
  teams by farm place: slot - 32, Coachella Valley 30, Henderson 31).
- `db/teams32.txt`: the marker the game reads (`shared/filesystem/loose_tree_device.cpp` -> `nhl_gmc32_roster`). Without it
  (the launcher's classic 2014-15 rosters) every offline league keeps the game's 30 teams.
- The league tables keep their layout: a saved league is read with them. (Puck Peak widens
  `leaguestates.value` to 32 bits for Vegas's human-team bit; here every saved Be a GM then loaded as the
  "4030-4031" season. The bit is rebuilt by the game instead, below.)

## The game

- Mode (`online/client/gm-connected/gmc32.cpp`): with the marker, the front end's series of an offline mode turns the 32-team
  mode on (`nhl_gmc32_offline` = 1: the roster's slots, not GM Connected's keys). A league loaded from a save
  rebuilds its teams from its own state 20 (`sub_82B1B9D8`): 30 NHL teams there turns the mode off again, so a
  league saved before plays on with 30 teams.
- Stage S: the roster rooms of the two calendars (read-only data, 0x820574E0, set by 0x82A07E58): 1,345 rows
  with the marker. Stage I: a league's season calendar buffer (0x82B3B028) holds 1,464 games.
- Farm league (stages C / L / M): the farm list holds slots 32-61, 234, 235 (keys 32-63); a team's farm key is
  its farm club's slot (the game's slot - 2 put every AHL roster two clubs down), Seattle's 62 and Vegas's 63; a
  farm club's players get their club's key from its slot; farm key / place conversions are 32 apart; the 32
  NHL team records of a league load (0x82B4A540).
- Stage W: "which team is this player on" looks through keys 0-63 (Coachella Valley's and Henderson's players
  were on no team: their shootouts had no shooters and a Be a Pro career of theirs had no team).
- Stage R: the next season's calendar (0x82B218E0) has room for 32 teams here. A league saved with 30 teams drops
  the 32-team calendar's Seattle / Vegas games (`nhl_bagm32_calendar`): it plays its 30 teams' games of 2026-27.
- Stages M, GMREC, FLAGS and TRACK (documentation/online/gmc-32-teams.md, "Found by reading the code") cover offline
  leagues too: the league team table's sort, Seattle's and Vegas's own GM records, their per-team flags, and a career's
  per-team bytes (interest, level, best playoff round, cups), kept and saved for those two clubs as well.
- Be a Pro (Puck Peak's stage W, its own code): a Seattle / Vegas pro's team is an NHL team (`0x82A4FB58`; also
  `0x82A4B914`, the pro's NHL vs farm team), a pro's draft round counts 32 picks a round.
- Stage Z: a career's Top Prospects teams (`0x82B43FF4`, `sub_82AF8E80`) come after the CHL clubs, on keys 124 / 125
  (section "Top Prospects teams" below). Until 2026-12 they were left out of every 32-team career (with the All-Star
  teams still in, before Stage Y, a Be a CHL Pro career had 128 teams and "Play Next Game" was greyed); that broke
  the Prospects Game.
- Stage Y: nor the two All-Star teams (`0x82AFBC80`, slots 30 / 31: Seattle and Vegas on this roster; the game's
  own "no All-Star teams" way, key -16). With them a career's teams were 32 NHL + 32 AHL + 2 All-Star + 60 CHL
  (+ the Memorial Cup's 4): the last two WHL clubs (Vancouver, Victoria) got keys 128 / 129, their players' roster
  rows (7-bit team field) wrapped onto Anaheim, and a player's career crashed on every load. A career now has 124
  teams on keys 0-123 (`[gmc32] league set-up ...` in the log lists each league's teams).
- Guards (`offline/franchise/bagm32.cpp`): a simulated shootout side without shooters gets its players 0-17 (as the game
  does for a team without a shootout order); a simulated event of a side with no skater at a position is left
  out (both kept advances from hanging while farm clubs were on the wrong keys; kept as guards); a farm club is
  never asked for more than 40 new players (a WHL junior's Be a CHL Pro career read an unset count of about 1.4
  billion and "Loading Be A Pro" never ended); a team set up for a game (`sub_82B55168`) keeps its first 40
  players: its game lists have room for 40, and a player's 32-team Be a CHL Pro career had teams of 94 (Anaheim),
  53 and 44 (two junior clubs), so every load of the career and of its autosaves crashed (`[bagm32] team N has M
  players` in the log); a league game's player check (`sub_82B94808`, run while a league sims its day's games)
  copies at most 49 players: it copies both of a team's lists into 49 records on its stack, and a bigger team
  overwrote the callers' frames (crash `sub_82A38538+0x14A`; `[bagm32] a league game's team has N + M players`).
- Farm clubs' roster info (list C, stage B): the objects are made by `sub_82AFC418` and freed by the farm set-up
  (`0x82B3F3D0`), both at the list's old place. With the list moved and those two left there, every reader saw
  none, and every farm club's players went to one list at address 0: in a Be a Pro career each AHL club had the
  same 38 players (its own past 40 lost), and junior clubs got AHL players' rows (47-56 on a team). Both now use
  the new place, with 32 clubs (Coachella Valley and Henderson had none).
- Vegas's human-team bit: a league keeps its human teams as a bit per key in a 31-bit state; when that reads 0
  and the player's team is Vegas, its bit is put back.
- Stage FD, the Fantasy Draft (crash reports 2026-12-04): its object (*0x83BDC6A0, made by `0x829CCE78`) keeps
  its per-team tables (pick order, team ids, team blocks of 236 bytes, 50 picks a team and four smaller tables)
  packed one after another, each sized for 30 teams, and fills them for the league's count. With 32 teams rows 30
  and 31 of each table were written over rows 0 and 1 of the next and the last over the object's data blob: a
  32-team league with Fantasy Draft on crashed in the draft (`sub_82B792B8`, `sub_82B81150`), in the league's
  set-up after it (`sub_82B3A230`: a team block's count read as garbage) or later in the heap. The tables now sit
  at the object's new end (31,392 bytes, always) with room for 32; the three team-id searches look through 32 in
  32-team mode; draft slots 30 and 31 use the data blob's rows for slots 0 and 1 (it has 30). The log says
  `[fantasy-draft] object ...: N teams` for each draft. Rig: `tools/e2e/fantasy_draft_check.ps1` (a Season league
  with Fantasy Draft on, simmed to the end; `NHL_TEST_FANTASY_CANARY=1` fills the tables' old room and checks
  that nothing wrote it).

## Tested (rig, 2026-11-18)

- New Be a GM (Anaheim): the save holds 32 x 84 NHL and 32 x 72 AHL games on the real dates, every club's players
  on its key; season 1 simulated to the end (Anaheim 47-31-6, 84 GP), the playoffs, the Entry Draft (auto, 7 rounds,
  224 picks a year for six years), re-signing, free agency, the rollover into season 2 (again 32 x 84 / 32 x 72) and
  season 2 to March 2017; Seattle and Vegas own prospects in Coachella Valley / Henderson after the draft.
- New Be a GM (Vegas): created, a home game played in 3D (Vancouver at Vegas, T-Mobile Arena), the 1-0 result in
  the league.
- Season mode (Vegas as the user team): Select Team shows a Pacific of 8 (Seattle, Vegas) and "0/32"; saved,
  reloaded: Vegas is the human team, Play Next Game open (`[bagm32] Vegas is the human team` in the log).
- Be a Pro: Seattle's Berkly Catton (NHL) created and loaded; Be a CHL Pro QMJHL and WHL careers created, loaded,
  Play Next Game open, a Memorial Cup game played in 3D.
- A Be a GM saved with the released 0.27 game (30 teams, March 2016) loaded on the new game and roster: it keeps 30
  teams, finished season 1, the playoffs, the draft and the off-season, and season 2 has its 30 teams' games (1,264
  of the 1,344, 76-80 a team) and played to December 2016.
- The shipped (30-team) roster without the marker: Be a GM stays 30 teams and simulates.
- GM Connected (prod template): league created, two advances (a period of games) on the new game.

## AHL players' NHL rights (player reports 2026-11-27)

Reports: in a new Be a GM (also Be a Pro, Season, and GM Connected since the 32-team rosters) every AHL player under
an NHL contract was on his AHL club with no NHL team: gone from his organisation's call-ups, Contracts and "In the
System" (the team's Roster Moves), his contract status -1 ("648 signed AHL players" in a player's test save).

- Measured (`tools/e2e/bagm_rights_check.ps1`: a new Be a GM saved before day one, `tools/content/verify_bagm_rights.py`
  compares it with the roster): 2026-27 roster 648 of 648 signed AHL players without rights; the 2014-15 roster
  (classic, 30 teams) 478 of 478. The game's own bug, not the roster's.
- Cause (found with `NHL_WATCH` on one player's record, then logs inside the set-up): a league's set-up
  (`sub_82B4A540` -> `sub_82B43DA0` -> `sub_82B43308` -> `sub_82B3DFC8`, once per league and club) copies each club's
  players (556-byte player records: club +102, NHL rights +123, contract status +500) and turns each player's rights
  (a roster NHL team) into that team's key with `sub_82B0A178(league, ..., rights)`. That looks the team up in the
  team list of the player's own league: for an AHL club's player the AHL's list, which holds no NHL team, so it
  returned -1. The league's later passes then treat him as a farm club's own player (no NHL contract).
- Fix (`tools/codegen/gmc32_sites.py` stage "farm rights", 0x82B3E70C, in `online/client/gm-connected/gmc32_patched.gen.cpp`): a failed lookup
  of an NHL team (0-29, 0-31 with 32 teams) keeps the roster's; NHL keys are the roster's slots in every league. Both
  rosters. A league already made keeps its players as they are (their rights are gone from the save).
- Tested (rig, 2026-11-27): 2026-27 roster 641 of 648 kept (rights and contract), 7 released to free agency: a farm
  list has room for 40 and the set-up releases the rest (`sub_82B3DFC8` 0x82B3EA5C); the 8 unsigned AHL players with
  rights are signed (status 0), as every club roster player is in a new league. 2014-15 roster: 477 of 478 kept, 1
  released, and 4 junior / European players with rights released by the same 40-player room (their organisations
  are fuller now). Anaheim's Roster Moves lists its AHL players "In the System" (2-way deals).
- GM Connected: its league template is made from such a league, so it lost them too (616 in the published template);
  `tools/content/gmc_template32.py` (`ahl_rights_from_roster`) gives the roster's rights back and adds the prospects, and
  the league service fixes leagues made before once (`fix_ahl_rights`, documentation/online/gmc-32-teams.md).
- Not changed: a signed player (status 0) on a junior or European club is put on his NHL team's farm club unless
  `sub_82976178` says his age lets him stay in junior (the game's own rule, `sub_82B3DFC8` 0x82B3E908, then 0x82B3E958
  `sub_82B3BBE8` moves him; 51 players on the 2026-27 roster, e.g. Leo Lööf). Left as the game has it: the game
  has no loan of a signed player to a club outside the NHL and AHL, and how its league and AI treat one kept there
  is untested.

## Prospects with rights and no club (player reports 2026-11-27)

A roster player with an NHL team's rights and no club (roster `team` -1: a draft pick at a school, a signed
player left off the rosters) was not in a new league (2026-27 roster: 100, e.g. Tynan Lawrence; 2014-15: 2), and
one in the roster's free-agent list lost his rights (9).

- Cause: the league takes its players from the clubs' rosters (`sub_82B3DFC8`) and then the free-agent list
  (`sub_82B40530` reads the roster's QEoV rows through `sub_82BEB5C8`: a roster link each, `sub_82B36C30` makes the
  player's record from it, his rights cleared at 0x82B406E0 and made a free agent by `sub_82BEEAE0`). Such a
  player is in neither.
- Fix (`tools/codegen/gmc32_sites.py` stage "prospects", `offline/franchise/bagm32.cpp`): while the pass reads the list, the roster's
  players (`*0x83BD7188`: 556-byte records at +8, a slot per player id at +16) with an NHL team's rights and club
  -1 are added after its rows, by their first roster link (`*0x83BDC05C`, `*0x83BDC060` links); the pass skips a
  player already in the league. A player with an NHL team's rights keeps them, is not made a free agent (nor
  counted as one: the pool still gets its made-up free agents), and unsigned (-1) is his team's unsigned pick
  (status 1), as the club pass makes a club's unsigned player with rights. With -1 the league's clubs signed 29 of
  32 such prospects in the preseason. A player with no roster link (1 on the 2026-27 roster) cannot be added.
- Tested (rig, 2026-11-27): Be a GM 109 of 110 in the league with rights and contracts (77 signed, 32 status 1),
  still so after the preseason (`-Sim`: simmed to 2 October, saved again); Season the same; 2014-15 roster 2 of 2.
  In the league they are on no club, as GM Connected's template has them.

## Expansion roster players in new offline careers

`offline/franchise/career_roster.cpp` runs in three stages during 32-team setup, before Live Start.
Each stage checks for ECHL and NCAA men's clubs in the expansion slots.

1. After club setup, check `leaguecustomplayerremap`. Legacy can reserve junior keys while
   omitting the player rows. Restore those players at their reserved keys, including the
   matching AI and equipment, then order all five tables by player key. The next key must
   equal the bio count because the European importer starts allocating at that count.
   Filling only from max(key) + 1 can alias the last college players to European prospects.
   Renumbering after the player list exists leaves stale references in memory.
   Seed missing eligible NCAA men, ECHL, CHL and unattached players. Leave Europe to Legacy.
2. Immediately after the European import at `0x82B4AD5C`, add outstanding rights holders
   before the first player list is built. Both early passes use Legacy's opening season
   (2015) because league state 13 is still empty.
3. On the first league read, use state 13 for the season, reconcile rights and growth and
   build the rookie board. Check unique roster IDs as well as unique league player indices.
   Empty IDs for generated players can repeat.

It uses the active roster export, including loaded roster changes. The new dynasty is edited in a
private buffer, checked against table capacities, sealed, imported and read back. Failed verification
restores the original. Loading an existing career does not arm the import. GM Connected uses its own template.

- Match on the roster game ID. The league field stores ID plus one. Its separate player index links
  the bio to ratings and equipment. The stock setup can reuse CHL indices for clubless players. When this
  happens, preserve the index used by a pro lineup and assign unique indices to the other players. Check the
  matching skater or goalie rows by position and insertion order.
- Import missing NHL rights holders and restore ownership, contract terms and draft history. A signed
  ECHL player keeps his NHL deal. Unsigned rights holders have status 1 and cannot re-enter the draft.
  Unowned ECHL players are omitted. NCAA women and the PWHL stay separate.
- Include missing unowned, undrafted NCAA men and juniors without contracts who turn 16–20 in
  the next draft year. First eligible year is birth year plus 18, plus one for birthdays after
  September 15. NCAA players use the existing US prospect group. Simulated team keys are left empty.
  No ECHL or NCAA schedules or annual school intakes are added. Legacy continues generating prospects.
  Reserve 512 of the 6,000 bio rows for later classes when appending players.
- The first CPU draft uses a separate scouting board (`leaguerookiedata`, 1,500 rows).
  After fixing the league keys, drop duplicate and owned entries. Add missing eligible players
  for the coming draft and the three prior eligible years, using scout region 3 for US colleges.
  Keep existing scouting variation. New entries start at neutral error. The board prices real
  players using the imported numeric potential, with a smaller adjustment for current overall.
  If the board fills, the highest-valued additions get priority. Check the initial save for one
  row per eligible college player and verify actual picks after auto-drafting through June.
  A verified import also arms a one-time check in the native draft list reader
  (`sub_82B65C60`). If the cached count at +3368 still matches the pre-import table size,
  clear the count so the reader repopulates the array at +3372 via `sub_82B60848`.
  Consume the request before calling the reader, since sorting calls the getter recursively.
  Without this step the first draft can ignore imports until a save is reloaded. For an
  end-to-end check, simulate directly from a new career through the first auto-draft and
  compare the first selections with the draft board in the opening save.
- Restore roster growth fields and numeric potential before the league reader. For values below
  overall, use overall as the floor and, through age 23, at least the roster tier's lower bound.
  If the stock setup includes a player inactive in exhibition, copy growth for that existing
  entry only. Do not insert an inactive player or alter their rights.
  Generated prospects keep the game's growth model. Subsequent development and trades belong to the career.

To check with the expansion database, use `tools/e2e/bagm_rights_check.ps1` with a clean profile,
then repeat with `-Sim 100` for the preseason. Check both saves, the rights report, and the
`[career-roster]` messages in game.log. Check the first save separately for exact ownership.

Run the following read-only check with the loaded expansion roster, the initial September 11
save, and optionally one or more checkpoints from the same career after the first draft.

```powershell
python -B tools/content/verify_bagm_players.py --meta "<game>/_mods/db/nhlng-meta.xml" --roster "<RosterFile>" --json "<check.json>" "<opening save>" "<next season save>"
```

The verifier compares 25 skater and 21 goalie skills by roster ID through the league player
key. Overall, potential and fighting frequency are handled separately by the game. It checks
opening rights and, throughout the run, identity, custom links, equipment coverage, roster
and rookie references. The optional live-row mode in `gmc_template.py` follows each table's
free list so a retired player cannot be counted twice. Later reports flag identical complete
profiles that had distinct starting skills. Investigate these groups before attributing
them to the importer. Career development can change individual skills and team assignments.
The post-simulation check allows trades.

## Roster Management and calendar speed

The last-element guard in `offline/franchise/list_guard.cpp` runs in Roster Management as
well as careers. With a large roster the head and nodes of a list often alternate between
memory regions. A single saved range made almost every link a system call. Keep up to eight
readable ranges per thread, renew them every 256 walks, and discard them on a bad link.
Windows also catches a region disappearing between the check and read. The guard remains
on. It never caches the list or its contents.

Roster Management and the offline 32-team calendar scan tables with thousands of players.
`shared/performance/roster_query.h` filters misses in three unindexed loops generated by
`tools/codegen/gmc32_sites.py`. The collector at 0x827A9C24, first cursor search at
0x827AABE0 and subsequent search at 0x827AAE94 have different predicate locations.
Only a literal equality with an unsigned field in slot zero qualifies, including the
left term of two equalities joined by AND. The operator is the low half of the word.
Every candidate and the final row pass through the original game code for deletion,
full predicate evaluation, ordering, cursor movement and return status. There is
no persistent index to invalidate on a transaction. Indexed queries, other predicate
forms, GM Connected and classic careers retain their original loops. The roster marker
controls this in the front end before league setup. Starting with NHL_ONLINE set disables
the fast scans even for offline screens in that process.

To compare builds, start from the same September 11 save with APT tracing enabled.
Select October 15 in the calendar. Time the first September 11 code 1 through the
October 14 code 0 in the sim date messages. Keep the same scout settings and note
the time spent in dialogs. Repeat with `NHL_ROSTER_FAST_SCAN=0` for the original
searches. Separately open NHL Team Rosters twice and Edit Lines from Roster
Management. Measure from changeMainScreen to onAnimateInComplete. Test Edit Lines
first after a separate restart to avoid comparing a warm screen to a cold one.

## Top Prospects teams and the Prospects Game (report 2026-12-09)

Report (RinkSide 0.32.10): a 32-team Be a GM (St. Louis) answered Yes to the June 2016 Prospects Game, Select Teams
showed Anaheim and Montreal, and the game crashed on the way to the ice (`sub_82BD23F0+0x8D5`, guest LR
`0x82BD259C`, a zero indirect target; the log: `no team source 00000000` for both sides).

- Cause: Stage Z left the two Top Prospects teams (exhibition teams 214 / 215, their keys in league states 57 / 58)
  out of every 32-team career. The Prospects Game's fixture is made from those states: `sub_82B1EC20` (adds it to the
  league's games, round 5) and `sub_82B1ED28` (a season's calendar, `sub_82B3B028`, also on a league's load) read
  them into stack words they never set, so a career without the states got two stray keys (16 and 0: two NHL clubs).
- Since Stage Y a career has 124 teams (keys 0-123: NHL 0-31, AHL 32-63, CHL 64-123), so the two teams fit on keys
  124 / 125 (key 126 is the game's own, 127 the seven-bit "no team"). A team's key is the team table's row count
  when `sub_82AF0618` adds it (table `0xC7BCD146` of the league database). The game adds them at the end of the
  NHL / AHL group's set-up, which would give 64 / 65 and move every CHL club two keys up; in a 32-team career Stage Z
  only marks them due there (`nhl_bagm32_prospects_due`), and they are added when the league set-up
  (`sub_82B4A540`) leaves its group loop (`nhl_bagm32_prospects_now`, `0x82B4A7C8` / `0x82B4AC70`), after the CHL's
  leagues: 124 / 125, as in a repaired career. Teams that would not stay below 126 are left out (logged).
- Careers made before the fix (`offline/franchise/bagm32.cpp`): when a saved 32-team career loads (`sub_82B1B9D8`,
  `online/client/gm-connected/gmc32.cpp`) and its state 57 is missing, the two teams are added the same way (team rows and states, keys
  124 / 125) before anything reads them; the next save keeps them. The two fixture builders check again before they
  run. The log: `[bagm32] a saved career loaded (made before the fix): 124 teams; Top Prospects teams added on keys
  124 / 125`; the first reads of states 57 / 58 in a 32-team league are logged (`Top Prospects state`).
- Check: `tools/e2e/bagm_rights_check.ps1` also runs `tools/content/verify_prospects_game.py` on a 32-team roster
  (both teams once, keys below 126, states 57 / 58 on them, the 32-team layout of keys 0-63, every round-5 game
  between the two teams): `prospects.txt`.
- Tested (2026-12-10): a new Be a GM saves 126 teams, Red 124 / White 125, states 57 / 58 (keys 342 / 348) on them
  (rig PASS; the unpatched build: 124 teams, no states). A Be a GM made with the unpatched build, loaded on the fixed
  one: the teams are added on load (saved again: the same as a new career); simulated September 2015 to June 2016,
  the June 20 Prospects Game marked on the calendar, Yes, Select Teams shows Top Prospects Red / White, "no side"
  confirmed (the report's crash step), jerseys, prospect lineups and live play on the ice. The rights verifier's
  failures in the same run (4 no-club players, roster drift) are the same with the unpatched build.
- Not tested: a Be a CHL Pro career with the teams (126 teams, keys 0-125; Stage Z's old greyed "Play Next Game" was
  with 128), a whole Prospects Game played or simulated to the end, the following season's event, and **No**.

## Not done

- Careers made before Stage Y keep their keys: one whose Vancouver / Victoria players wrapped onto Anaheim loads
  with the 40-player guard, but "Play Next Game" stays greyed (a player's save: Ottawa 67's, Memorial Cup, May 2015).
- No All-Star game in a 32-team league: its teams would come from Seattle's and Vegas's slots.
- The salary cap stays the game's (Puck Peak's stage X sets the real 2026-27 cap for real-dollar contracts; this
  roster's contracts are on the game's scale). The years shown stay 2015-16 (as in GM Connected).
- Team Select, before a league is made, shows Seattle's and Vegas's AHL affiliate as "Free Agents": the roster's
  affiliate field cannot hold 234 / 235. In the league they have Coachella Valley and Henderson.
- Saved rosters (Roster Management saves) made before changed layout (the calendar rows and the rights field):
  the game read them as "damaged". Since then the game upgrades them on disk at boot (offline/rosters/roster_upgrade.h,
  documentation/game/frontend-and-assets.md section 6.1): the player's rows on the new layout, the 32-team
  calendars, divisions and farm clubs' team rows, then this tool's fit_players (when an old roster's entry table
  is full, the farm clubs take AHL clubs' spare players down to 21 / 20 instead of free agents).
