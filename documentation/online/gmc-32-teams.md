# GM Connected with 32 teams

GM Connected leagues have the 32 NHL teams of 2026-27 (Utah in the Central, Seattle and Vegas in the Pacific) and
the real 2026-27 schedule (84 games a team). The game's league code (shared with offline Season, Be a GM and Be a
Pro) has room for 30 NHL teams; the Puck Peak Legacy Updater's PS3 game patch (github.com/MatusRiedl, MIT,
`legacy_roster/gamepatch.py`, docs/GAME_PATCH.md) found every place that needs more, and the same objects have the
same layout in this Xbox 360 build.

## The parts

- **Game code** (`tools/codegen/gmc32_gen.py`, `tools/codegen/gmc32_sites.py` -> `online/client/gm-connected/gmc32_patched.gen.cpp`): copies of
  the recompiled functions with single instructions changed. Room for 32 is always there (bigger objects, fields
  moved to their new ends, bigger stack frames); counts (30 or 32 NHL teams, 60 or 64 league teams) follow
  `nhl_gmc32` (`online/client/gm-connected/gmc32.cpp`): on when the front end opens GM Connected (its series of kind 5) and when
  the game talks to the league service; off for any other mode and when an offline league is set up. Offline
  modes keep 30 teams. Regenerate with `python tools/codegen/gmc32_gen.py` after changing the sites.
  Stage MODS (player mods, [mods](../game/mods.md)) uses the same copies for the crowd team count
  (`nhl_crowd_cap`), and the team lists' sort limit is `nhl_team_sort_limit(GMC32(30, 32))` (32 with the 32-team
  roster, so Seattle and Vegas sort by name).
- **Database files** (`tools/content/gmc32_db.py`): `_mods/db/nhlng-meta.xml` and `_mods/db/nhlng.db` with the league
  tables' team fields wide enough for team 31 and the AHL keys up to 63, and room for 32 teams' GM data, staff
  and draft picks. Only league tables change, so roster saves are untouched. The roster pack ships both.
- **League template** (`tools/content/gmc_template32.py`): the 30-team template (`tools/content/gmc_template.py`) turned into
  keys 0-31 NHL, 32-61 the AHL (the roster's slots), 62 Coachella Valley (Seattle's farm club), 63 Henderson
  (Vegas's), the other leagues 4 later; Seattle and Vegas with the roster's players and lines (23 on the NHL
  roster), the farm clubs with free agents, the real schedule (`tools/content/data/nhl_schedule_2026_27.json`).
- **League service** (`online/matchserver/gmconnected.py`): a 32-team template gives new leagues 32-team states
  (`STATES_32`), refuses games without `X-RinkSide-Gmc: 32` (an older game would break the league), and at start
  restarts leagues made on a 30-team template (`restart_for_template`: name, settings, GMs and their teams,
  invites and news kept; the season starts again).

## Found on this build (beyond the PS3 stages)

- GM Connected's Team Select lists teams from a list written in code (0x831FA2E0). Joining a league, its panels
  are built from another list (0x831F9CD0) for its first 30 entries only: the last two (Vegas, Winnipeg) showed
  boxes and no data until that loop counted 32 (0x831FA298).
- The league's team count is league state 20 (from the server), not code.
- 0x82B78AD8 (a league day's teams) keeps up to 30 teams on its stack under its saved registers: team 31
  overwrote the advance's calendar register and every advance was undone.
- An advance asked the service for the strategies of teams 0-29 (0x831749E0 / 0x83174A28, a list of 30 on the
  stack with room for exactly 32) and, at its end, the season stats of NHL teams 0-29 and AHL clubs 32-61
  (0x83172AEC / 0x83172B8C).
- The roster's Seattle and Vegas players are unsigned (`contStatus` -1). In the template they were kept that way
  and the league's first day took them all off their teams (rosters of 0, then the farm clubs called up whole);
  the template signs them (0).
- A team's league members (0x8312F410, `member/list?teamId=T`, and its cache 0x831783C0) answered any team of 30
  or more with no members, without asking the service. Seattle's and Vegas's GMs were CPUs to everyone: the
  schedule showed CPU, nobody could challenge them, their own team checks said CPU (no invites), and they could
  only play each other. Stage `members` counts 32 at both (player reports 2026-12-07).

Found by reading the code (2026-12-21; compiled, not yet run in the game):

- Stage ADV: an advance's roster clean-up (0x831726F8) stopped at team 29, so Seattle's and Vegas's clubs got no
  call-ups, signings, lines or roster posts. It counts 32 now, with the steps around it: the changed flags (0x831746E0,
  0x8316EA08, 0x83170DA0, 0x83174098), the RFA offers (0x83171778) and the roster states it saves (0x83159B20). The
  advance's object (80 bytes) has a flag per team at +48 and two bytes of padding after 30, so 32 fit.
- Stage M: the league team table sorted 30 entries of each list, and the farm list where it was before it moved to
  r1+800 (0x82B2DB88: two garbage entries, the last clubs unsorted, in 30-team offline leagues too); 0x82B698F0 looked
  through keys 0-59.
- Stage GMREC: a team's GM record (0x82BED038, table `*0x83BDEB00`: +4 rows of 104 bytes, +12 their count) gave rows
  30 and 31 row 29. The limit is the table's own count: 32 with the widened `nhlng-meta.xml`, 30 in a save made before it.
  A row past the count is not written (0x82BED0A0).
- Stage FLAGS: per-team flags cleared for 30 teams (0x82B77488, 0x82B58AC0, 0x82B600C8); each has room for 32.
- Stage TRACK: a career's per-team bytes (0x30000 + 9744, 11073, 11103, 11133 and 11329 of the block at tracker +4) are
  30 long, packed and saved with the career (best playoff round, a club's interest, best level, level, cups). Teams 30
  and 31 wrote into the field after them. Their bytes are now in the saved block's unused end, at 0x30000 + 11400 (the
  last field used ends at +11398, the block at +11416): u16 0x3332, then two bytes for each array
  (`nhl_bagm32_track` in `offline/franchise/bagm32.cpp`), and every reader, writer and loop counts 32. A new career
  resets them (0x82B9DEE8); one saved before has no 0x3332 and gets the two clubs on first use: no round or cup, level 2
  with the middle of its range as the interest, his own club -1 (`[bagm32] career: Seattle's and Vegas's bytes set`).
  The tracker object is larger (9,416 bytes, 0x82B8D6EC) for the two lists that hold a row a club. The career's four lists
  of clubs by standing (+9774, +9804, +11176, +11296) still hold 30. Played on 2026-12-21: a new Be a GM, saved, simmed to 2 October and saved again, came back from its save with the two clubs' bytes unchanged; the first save, without the 0x3332, got them on load.
- Stage `replies` (every league size): the buffers for `player/<id>/info` (0x82B2E998: 5,120 to 16,384 bytes; a goalie
  is up to 5,136) and `stats/player` (0x82B317D0: 350 to 512 bytes a player; a record is about 360). A reply longer
  than its buffer is an error after three tries. Both are heap blocks for the one request, and the same helper
  (0x82B08B40) takes far larger ones for other lists. `retirement/list` asks for 100 records a page (about 17 KB of
  30 KB) and `awards/player/list` holds about 550 records (102,400 bytes); both are as they were.
- Stage LINES (#448): the clean-up kept a club's lines only when nothing in its roster changed and the lines state
  (0x82B7D9E8) was 6; else the CPU made new ones, for a GM's club too. A GM's club with no roster problem now keeps
  them in state 5 or 6, the states the check before a game (0x831A3360) accepts: every slot holds a dressed, healthy
  player, 18 skaters and 2 goalies (5: letters other than one C and two As). A dressed player who left or got hurt
  still means new lines. `NHL_GMC32_PROBE=1` logs the state (`note 83173750: <team> <state>`).

## Leagues made before (30 teams)

At start the service restarts every league made on the 30-team template (`restart_for_template`): its name,
settings, GMs with their teams (keys 0-29 are the same teams), invites and news stay; its season starts again from
the template's first day. The first period and date are written as a new league's Create League screen posts them
(`FIRST_PERIOD`, 26 Sep): entering a league does not post them, and without them the hub showed no dates.

## AHL players' NHL rights (player reports 2026-11-27)

The offline Be a GM league the template is made from cleared AHL players' `proTeamID` (the game's league set-up,
fixed in the game: documentation/game/bagm-32-teams.md "AHL players' NHL rights") and omits prospects without a playing club.
`gmc_template32.py` restores lost rights and all `CONTRACT` fields by `worldPlayerID` when the player's
club is his roster bio's club, his rights team, or its `ahlAffiliate`. The roster club rule includes shared
affiliates and loans to another organisation. AHL slots 32-61 are keys; slots 234/235 map to keys 62/63.
Existing rights assigned to another team are preserved. Missing rights players get unique ids and their
roster contracts. No club, or a club absent from the league, uses `teamID=-1` and no roster entry. A player
with rights, no club and no contract (-1) gets `contStatus` 1 (his team's unsigned pick, as the league makes a
club's unsigned player with rights): with -1 the league's clubs sign such a prospect in the preseason (seen
offline: 29 of 32, documentation/game/bagm-32-teams.md "Prospects with rights and no club"). Missing players on a league AHL club are appended undressed without changing its lines
or captains. Rights players stay out of `freeagent`, `fa/list`, and a second Entry Draft.

For an existing published 32-team template, pass that file as `--template`: only the rights repair runs.
The replay uses `out/rosters-2627b/gmc-template32.json.gz`, preserving every NHL roster and lineup and all
existing AHL roster slots/lines. The older `out/gmc-template.json.gz` is not an equivalent reconstruction
input: rebuilding it with the current database fails in team 37's lineup (missing goalie Ilya Nabokov,
world id 1860). Adding players or rebuilding NHL lineups in `ahl_from_roster` is outside this repair.
The published template and its rights-only repair both pass `check()` without those changes.

Existing leagues get `gmc_fixes` name `ahlrights`, after a corrected template with `ahlRights=1` is loaded.
The repair requires a unique world-id match, lost rights, an allowed club as above (the template's `teamID`
is the roster club), `contStatus` 0 or 1, and every current/extension contract field unchanged. Any free-agent
record, even marked signed/unavailable, blocks repair. Seasons other than 0 are skipped because complete
release/signing history is unavailable. An active advance defers repair until its snapshot is finished/restored.
It runs before free-agent/draft repairs so those see the restored rights. Missing players are not imported into
existing leagues: the service cannot distinguish an omission at creation from a deliberate historical removal.

Verification: signed AHL rights lost **616 -> 3**, unsigned AHL rights lost **8 -> 1**, no-club prospects
missing **100 -> 0**, and total players **4,401 -> 4,518** (117 added). The four remaining differences
already have another team's rights; they are preserved and listed in the report. NHL roster world-id sets
are identical for **32/32** teams, with NHL lineups unchanged; AHL clubs gain only four missing rights players,
all undressed. The template passes `check()` (64 teams, 4,518 players, 1,344 games); all **161 server tests** pass
(including 45 GM Connected tests).
Artifacts and the repeatable `replay.ps1` are in `out/gmc-ahl-rights/`; verification is also available directly:
`PY_PYTHON=3.14 py tools/content/verify_gmc_ahl_rights.py --before <published.gz> --after <repaired.gz>
--db <nhlng.db> --meta <nhlng-meta.xml> --out out/gmc-ahl-rights/verify.txt`.

## Not done / to watch

- Offline Season / Be a GM / Be a Pro keep 30 teams (by choice for now). Doing them needs more than the code: the
  shipped roster's calendar has room for 1,231 games (32 x 84 is 1,344, a change of the roster save's layout, as
  Puck Peak's stage S), the roster's league fields for Seattle / Vegas / their farm clubs, and the offline-only
  stages (F, H, I, J, K, O, Q, R, U, V, W, X, Y).
- Coachella Valley and Henderson have no art of their own: they show their parent club's logo.
## The Entry Draft

GM Connected's draft was never served (the league service had none, with 30 teams as with 32). Now:

- The game: the draft object, its lottery and order for 32 teams (stage K: 16 teams miss the playoffs; in GM
  Connected no team is flagged "in the playoffs", so the 16 worst of the standings are the lottery's and the 16
  best pick 17-32), 7 x 32 picks, pick keys (year mod 6) x 224 (stage U), every team's draft list of 32. A guard
  fills a draft order's empty places (`gmc_fixes.cpp`, sub_82A2ED68: such a place wrote past a table and crashed).
- The draft board (sub_82B57038, run by the draft day's CPU draft sub_82B6F488 and the draft screens) rebuilds the
  draft from the year's picks in sub_82B4D060, which set the team count (+336) back to 30 and made the orders and
  the 7 rounds' tables for 30; the picks (sub_82B686C8) index them by overall pick mod the count, so a pick wrote
  8 bytes past a table and over the next heap blocks (the league event log, the allocator's lists: 15 of 41
  crash reports, 2026-12-08). Stage K now makes that count and sub_82B4D278's limit 32 in a 32-team league.
  Rig: `bagm_rights_check.ps1 -Env "NHL_TEST_NEW_DRAFT=1;NHL_TEST_CPU_DRAFT=1;NHL_WATCH=4:4,30:4"` runs a new
  draft and the CPU draft at the first league event: before the fix the watch caught sub_82B686C8 writing guest
  0x4/0x30 and the count ended at 30; after, no write and 32.
- The [league services](gm-connected.md#112-entry-draft) preserve the game's projected order and GM edits
  through the last priority period. The commissioner's game makes the picks on the next advance.
  Older servers made all 224 picks one period early. On those saves, check the loaded picks in
  sub_82B4D060 before it clears the player IDs at +8 in each 16-byte record. If all 224 are assigned,
  sub_82B6F488 skips the selection loop and continues normal post-draft processing.
- On a successful draft list read outside an advance, sub_83139AA0 loads unowned players through
  sub_82B347B0. On a 32-team replay immediately after the last preparation sim this took 26 pages
  instead of 1,385 blocking player info requests. A loaded roster is reused. Missing players still
  fall back to the game's lookup.
- The same replay needed 234,781 bytes for `rookies/list`. The old 204,800-byte buffer rejected even
  HTTP 200 replies and the game retried twice before showing a connection error. Stage `replies` gives
  sub_82A32440 a 0x82000-byte reply buffer. Copy at most 1,500 records into the game's 33,000-byte
  destination, then free the entire temporary vector.
- Rig: a 32-team season played to the end of the playoffs, Draft Priority and View Draft Order opened (lottery,
  Cup winner last), the draft day advanced (224 picks, 7 each, Seattle and Vegas too), then the off-season.
- A new season's prospects (the game makes them at the season's rollover: `player/skater/add`, `player/goalie/add`
  with playerId 0) each get the next free id, read back as `{"playerIds": [...]}`; the service stored them all
  as player 0 before (overwriting him) and the rollover's advance failed on an id of 65535.
- Rig: the off-season after the draft and the rollover into season 2 (15 Sep: 32 teams' new picks, rosters
  20-26) advanced.


## Free agents (player reports 2026-11-12)

- A free agent record's `posType` is 0 centre, 1 wing (`rightSideFlag` 1: the right), 2 defence, 3 goalie
  (`leaguefreeagentdata.postype` is 0-3). The service sent 0 / 1 / 2 for forward / defence / goalie: Free
  Agents' C tab listed every forward, LW the defencemen, D the goalies, RW and G nobody.
- `restrictedStatus` is the game's contract status, as bio `contStatus` (sub_82A8F938's status column: -1 and 5
  UFA, 0 under contract, 1 unsigned rookie, 2 RFA tendered, 3 and 4 RFA). The service sent 0: every free agent
  listed as an RFA, none as a UFA. Leagues made before get both fixed once (`fix_free_agent_kinds`).
- `fa/list` and a new pool leave out an unsigned player a team holds the rights to (a drafted prospect) and one
  the Entry Draft can still pick: every team's unsigned prospects were open to sign.
- The game's own mail ("I am happy to accept your offer") comes without its creation time; it gets now, as the
  service's trade mail (the mailbox showed -1073742226). A mail added after one was deleted no longer replaces
  another (log keys were numbered by count).
- ROLE column (every forward "1st", D "Top 2", goalie "Elite"): the game works a player's role out from the
  league's role thresholds (leagueplayerworth, 48 values), which it posts itself at a season's end
  (`playerworth/add`, and `gmlogic/add` with them). The service dropped both, so `playerworth/list` came back
  empty and every player took the first role of his position. Both are kept now, and a league that has none yet
  gets the thresholds a rig league's game posted at its first draft (`PLAYER_WORTH`).

## Draft class and Scouting Report (player reports 2026-11-12)

- Draft Priority stuck loading: the service had no `player/draftable`; fixed by the Entry Draft work above (0.25.0).
- The class (`player/draftable`) is every eligible prospect that fits the game's 8,000-byte reply, not the top 1,000:
  a 32-team league's first class is 1,096, and the Scouting Report showed a prospect left out as a blank row (no
  name, 0.00 m, age 2016).
- The template marks 16 players draftable that no draft can take (Seattle's and Vegas's prospects, juniors with a
  draft team, one born in 1994). A league clears that once (`gmc_fixes` 'draftable', with their undrafted rookie
  records and scout visits), and each draft clears it for the undrafted whose last draft it was.
- The other blank rows (35 of 162 on a rig league's Right Wingers tab) and the Right Wingers tab listing centres:
  the rookie list was sent without its zero fields to save room, and the game does not read a missing field as 0.
  A WHL prospect (`juniorLeague` 0) took another league's, and most likely a centre (position 0) another position. Rookies
  and draft picks now go out whole. See the Entry Draft above for the larger rookie reply.
  Rig: every Right Wingers row has its name.

## Scouting and junior clubs (player reports 2026-11-14)

- Scout Assignment showed every WHL prospect under the QMJHL (WHL: 0 prospects): the same left-out `juniorLeague`
  0 as above. Its locations are the rookie record's `juniorLeague`: 0 WHL, 1 OHL, 2 QMJHL, 3 United States, 4 DEL,
  5 Extraliga, 6 Swiss, 7 Liiga, 8 SHL, 9 Russia, 10 Rest of World. Rig: WHL 108 defencemen, QMJHL 82, OHL 93.
- Scout assignments were never kept: the game posts `scoutstaff/update/target` while a GM picks one and
  `scoutstaff/update/assignment` when he confirms it, and the service dropped both. Both are kept now; a `target`
  post changes only the scout's targets (its assignment fields are placeholders, and kept whole they undid the
  assignment just saved). Rig: an assignment stays after leaving the screen, and the next advance scouts with it.
- Scout Assignment said the server was not available whenever the league had an injured player:
  `player/injured/list` (GetAllInjuredPlayers) reads flat injury records (`players`: playerId, teamId and the
  injury fields; sub_83198208), and whole player records failed the read. Now flat records.
- A CHL prospect's Team (Player Info) showed a European club (Mannheim, SaiPa): the game shows the roster's club
  at index `juniorTeam` (OHL 154-173, QMJHL 174-191, WHL 192-213), and the template's CHL players had the Be a GM
  league's keys (64-123, the same order). A league fixes them once (`gmc_fixes` 'juniorteams'), and a player the
  game adds or updates later with such a key is stored with the roster's club.

## Draft picks and free agent salaries (player reports 2026-11-14)

- The trade screens listed 2020's and 2021's picks before 2016's, with no way to sort them. The game keeps a year's
  picks at (year mod 6) x 224 in its league table and lists a team's picks in table order (sub_82A2DB40 fills the
  list: 16 bytes a pick, u16 year at +0, round +2, overall pick +3), whatever order the service sends. In GM
  Connected that list is now sorted by year, round and pick (`online/client/gm-connected/gmc_fixes.cpp`; a game release), and
  `draftpick/list` is sent in the same order. Rig: Trade Players lists 2016 1st to 2021 7th, and picking an entry
  puts that pick in the trade.
- The off-season after the draft, the game reads every team's picks of that draft and then posts
  `draftpick/deleteolddata` (`maxyear=6`); the service kept them, and the next season's trade screens would still
  offer the used picks. The drafts already made (the years before the coming one) are deleted now.
- `scoutmisc/update/seasoncompletevalue?pct=N` (how far the season is, per mille, as `seasonCompletionPct`) is
  kept; scouting's accuracy follows it.
- Free agents asking $7-10M at 65 overall: the game works out an ask from the player's role, and with the role
  thresholds missing every player had the top role of his position. With the thresholds served (above) the game
  works the asks out again at the next advance. Rig, the same advance from 27 May: before, all 997 free agents
  still asked $8-10M; after, the 941 available ones were repriced (median at 60-74 overall: the $0.575M minimum;
  at 80-84: about $8.9M).

## Awards and team updates (2026-11-14)

- At a season's end the commissioner's game posts each award (`awards/player/add`, `awards/team/add`, one record
  each, `leagueAwardId` -1) and Stats Central > Awards lists them (`awards/<player|team>/list`, `?awardId=&year=`,
  `&count=true`, or `awards/team/awardId/<a>/year/<y>/list`). The service dropped them. They are kept now, one per
  award, season and league (the advance posts some more than once), and listed under `awards` (sub_8319C048:
  leagueAwardId, competitionId, awardId, firstname, jerseynumber, lastname, league, playerartid, playerId, team,
  year). The `global/awards` lists (the real NHL's history) stay empty.
- `team/<n>/update` (the playoffs' finalists, as their `playoff` rounds go up) was dropped too. Its numbers are kept
  now; its text is not, because the names come back with the trademark signs lost (`DALLAS STARS\ufffd`).

## The free agency crash (#182)

- The commissioner's game died in the first free agency advance after the Entry Draft (29 Jun) with "Call to
  invalid or unregistered function at guest address 0x00001101" when the same game had been running since before
  the draft (5 of 5 such rig runs; a game started at 29 Jun got through). Traced on the rig: the CPU GMs sign their
  drafted prospects (sub_82B9B108) and commit each signing to the league's event log (sub_82BB88A0 ->
  sub_82BB7480), which calls every listener's method 1. Its six listeners (entries of 8 bytes from +16, their
  number the global 0x83BDCAB4) register when the league loads; by 29 Jun the entries were empty while the count
  still said 6, so it called methods of null objects. What empties them is not known: not the log's clear or
  set-up, not a memset, and one later run kept them.
- Fix (`online/client/gm-connected/gmc_fixes.cpp`, a game release): a commit notifies only the log's leading callable listeners
  (the count is lowered for that call and put back) and logs it ("[gmc] event log ...: n of its m listeners
  callable"). Rig: runs from 27 May in one session advanced past 29 Jun and one on into season 2. In such a
  session the lost listeners stay unnotified until the game restarts, as they already were.
