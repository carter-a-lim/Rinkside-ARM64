# GM Connected (online franchise / league service)

[GM Connected source map](../../online/client/gm-connected/README.md) · [Draft crash guards](../../online/client/gm-connected/team_source_guards.cpp)

GM Connected is the game's online franchise mode. In the original game EA ran a web service for it; RinkSide replaces
that with its own league service. Two halves exist: (1) a Python HTTP service, `online/matchserver/gmconnected.py`, that
stores leagues and answers the game's REST-like requests; (2) game-side C++ hooks in `online/client/gmc*.cpp` (plus a
generated file of patched game functions) that make the game's league code run with 32 NHL teams and survive the
league service's quirks. The league's logic itself (simulating games, AI GMs, the calendar) runs in the
commissioner's game, which writes results to the server; the server only stores records and answers what is asked.

Related docs: [online/client-online.md](client-online.md), [servers/matchserver.md](../servers/matchserver.md),
[re/hooking-guide.md](../re/hooking-guide.md), [re/function-index.md](../re/function-index.md),
[game/probes-and-diagnostics.md](../game/probes-and-diagnostics.md), [existing-docs-map.md](../existing-docs-map.md).
Source doc: `documentation/online/gmc-32-teams.md` (design notes and history of the 32-team work).

## Where is ...

| Concept / task | File and symbol |
|---|---|
| League service request entry | `online/matchserver/gmconnected.py` `GmConnected.handle` |
| Route table (endpoint -> code) | `GmConnected.route`, `league_route`, then `schedule_route`, `member_route`, `tick_route`, `stats_route`, `player_route`, `trade_route`, `collection_route` |
| Who is asking (auth) | `GmConnected.identify_request`; `identify` callback built in `online/matchserver/matchserver.py` (`MatchServer.__init__`, `accounts.user_for_ticket`) |
| HTTP glue (path, body cap) | `online/matchserver/matchserver.py` handler `_league`, `MAX_LEAGUE_BODY`, flags `--gmc-template`, `--league-port` |
| SQLite storage and locking | `Store`, `_Tx` in `gmconnected.py`; db file `gmconnected.db` next to the match server db |
| New league creation | `GmConnected.create`, `fill_league`, `default_states`, `DEFAULT_STATES`, `STATES_32` |
| 30 -> 32 team migration | `restart_for_template`, `STATES_32`, `X-RinkSide-Gmc` check in `handle` |
| Record collections (players, picks, mail, ...) | `COLLECTIONS`, `ROOT_IDS`, `doc_key`, `collection_route` |
| Rosters / lines served to the game | `served_roster`, roster branches in `league_route` |
| Advance ("tick") snapshot / undo | `gmc_advance.py`, Rust `advance.rs`, tables `gmc_tick_*`, `drop_stale_snapshots` |
| League date / period | `set_today`, `today`, `FIRST_PERIOD`, state (0,0) |
| Schedule | `schedule_route`, `make_schedule`, template key `schedule` |
| Stats / box scores | `stats_route`, `GAME_RESULT`, `TEAM_STATS_KEY` |
| Players: ids, merge, ratings | `add_players`, `put_players`, `player_route`, `served_player`, `org_page` |
| Entry Draft | `finish_draft`, `run_draft`, `draft_class`, `standings_order`, `default_draft_list`, `player_route` (`draftable`, `rookies/<y>/promoterookies`) |
| Free agents | `free_agents`, `free_agent_record`, `free_agent_kind`, `fix_free_agents`, `fix_free_agent_kinds`, `signable`, `contract_remaining` |
| Trades and mail | `trade_route`, `new_mail`, `replace_mail`, `process_mail`, `sent_now`, who sees a mail: `own_mail`, `trade_recipients` |
| Members / roles / invites | `member_route`, `as_seen`, `note_invite`, `record_invite`, `league_mates`, `in_league` |
| Team Select panel data | `team_meta`, `team_summary`, `half_stars` |
| Game-side 32-team switch | `online/client/gm-connected/gmc32.h`, `online/client/gm-connected/gmc32.cpp` (`nhl_gmc32`, `GMC32(a,b)`, `nhl_gmc32_enter/leave/series`) |
| Patched game functions (generated) | `online/client/gm-connected/gmc32_patched.gen.cpp`; generator `tools/codegen/gmc32_gen.py`, change list `tools/codegen/gmc32_sites.py` |
| Game-side fixes for advance/draft/errors | `online/client/gm-connected/gmc_fixes.cpp` |
| Schedule periods longer than 2 weeks | `online/client/gm-connected/gmc_period.cpp` (1.8a) |
| Advance speed, reply lookup and timing | `online/client/gm-connected/gmc_perf.h`, `tools/codegen/gmc32_sites.py` performance stage, `tools/tests/gmc_perf.py` |
| GM Connected ice logo | `online/client/gm-connected/gmc_ice.cpp` (`GmcIce`, `IceAd`), `nhl::branding::GmcIceLogo`, `shared/assets/branding/gm-connected.png` (3.3b) |
| Game-side tracing (dev) | `online/client/gm-connected/gmc_trace.cpp`, `NHL_GMC_TRACE=1` |
| Request headers (ticket, XUID, `X-RinkSide-Gmc`) | `online/client/gm-connected/league_transport.cpp` `LeagueHeaders`, `IsLeagueService`, `LeagueTarget`, hooks on `NetDll_send` / connect |
| Find franchise code in the image | `tools/franchise_re/find_franchise_code.py`, output `documentation/re/evidence/franchise_re_strings.txt` |
| Template builders | `tools/content/gmc_template.py`, `tools/content/gmc_template32.py`, `tools/content/gmc32_db.py`, `tools/content/data/nhl_schedule_2026_27.json` |
| Tests | `online/matchserver/test_gmconnected.py` |

## Data flow in one paragraph

The game connects to `<server>:80` and sends `/nhl16_hm/<year>/...` requests, bodies zlib-deflated JSON
(`Content-Encoding: deflate`), replies JSON. `online/client/gm-connected/league_transport.cpp` sends a port-80 connect aimed at loopback or
no address to the configured RinkSide server (`LeagueTarget`), marks sockets connected to that server's port 80 as
league sockets, and splices headers `X-RinkSide-Xuid`, `X-RinkSide-Gmc: 32` and (when `NHL_ONLINE_TICKET` is set)
`X-RinkSide-Ticket` into every request that starts on such a socket. Caddy (production) or `--league-port 80` (local test) hands
`/nhl16_hm/` requests to the match server, whose `_league` handler calls `GmConnected.handle`. The service keeps each
league in SQLite. Every league starts as a copy of a JSON template (`--gmc-template`); the commissioner's game then
plays periods and posts results (rosters, players, stats, states, schedule) back.

---

## 1. `online/matchserver/gmconnected.py` (league service, ~1870 lines)

Module docstring: the game asks `<server>:80/nhl16_hm/2016/...`; field names are the game's own, read from its
serializers. A new league is a copy of the template (`tools/content/gmc_template.py`, the 2026-27 roster pack).

### 1.1 Auth, identity and request pipeline

`GmConnected(store_path, template_path, identify)`; `identify(headers, ip) -> persona id (XUID) or None`.
`MatchServer.__init__` (matchserver.py) builds `identify` as `accounts.user_for_ticket(headers["X-RinkSide-Ticket"])`
then `accounts.xuid(user)`: the XUID of the sign-up name (`id_name`), the one the game itself uses, so a rename
keeps a player's leagues (leagues made after a rename under the old code need the persona migration noted in
servers/matchserver.md). The match server identifies the caller before it reads the body. The league db path is
`<match db dir>/gmconnected.db`. The service is OFF unless
`--gmc-template` is given. `MatchServer` also calls `self.gmc.restart_for_template()` at start and (role != "api")
sets `self.tunnel.gmc = self.gmc` so the tunnel can call `league_mates`, `note_invite`, `in_league`.

`GmConnected.handle(method, path, headers, raw, ip, conn)` returns `(status, obj)`:
1. `identify_request`: no identity -> 401 `{"error":"not signed in"}`.
2. 32-team gate: if the template has more than 30 NHL teams and header `X-RinkSide-Gmc` != the team count -> 426
   `{"error":"update the game"}` (an older game would corrupt a 32-team league; it shows "RinkSide server is not
   available").
3. Records `_active[persona]` (time) for `in_league` (`ACTIVE_SECONDS` = 600 s: used to show "Playing GM Connected").
4. When `Content-Encoding` is `deflate`, inflates the body (`inflate`, zlib or raw deflate, capped at `MAX_BODY` = 32 MB inflated; over the cap -> 413).
   A body over `BIG_BODY` = 1 MB (inflated) takes `_big_body` first and keeps it until its request is answered: one
   big body is parsed and held at a time (a parse costs many times the bytes: 32 MB of `{},` is ~750 MB of dicts).
   Waiting more than `BIG_BODY_WAIT_SECONDS` = 10 s for it -> 503 `{"error":"busy"}` (the game asks again).
   `handle_body` does the rest. Invalid JSON becomes `{}`.
5. Strips the prefix `PREFIX = ^/nhl16_hm/+\d+/+` and repeated slashes, parses the query string, calls `route`.
6. Any exception -> 500 `{"error":"server"}` (logged). Requests taking `SLOW_REQUEST_SECONDS` (3 s) or more are logged
   (the game gives up after 15 s, retries twice, then shows error 2 / "not available").

`identify_request`: games before 0.22 sent the ticket on a connection's first request only; since then `online/client/gm-connected/league_transport.cpp`
(`NetDll_send` hook) adds the headers to every request start on a league socket. Resolution order: ticket in headers
(remembered per connection `ip:port` in `_by_conn`, max `MAX_CONNS` = 4096); no ticket and `conn` known -> the player
whose ticket came on that connection within `CONN_IDENTITY_SECONDS` = 15 min (only a ticket renews it, so an expired
ticket or a banned account loses the connection too); no ticket and no `conn` -> 401. There is no fallback by address
(it was 12 h: everyone behind one address was the last player whose ticket came from there). `conn` comes from
`matchserver.py` `_conn`: the TCP peer, or behind Caddy its `X-RinkSide-Conn` header (`tools/deploy/setup.sh`).

Who may ask what (`league_route`, from the caller's `gmc_members` row in that league):
- Anyone signed in: every request that only reads (Search Leagues, a league's info, settings, members, teams, players,
  lists), and `member/<team>/join`. A request "writes" (`writes()`) when a path part is one of `WRITE_WORDS` (`add`,
  `update`, `delete`, `deleteall`, `approve`, `accept`, `join`, `processtick`, `promoterookies`, `tickprocessing`,
  `gen`, ...: the game's own request names) or it is `team/<id>/roster` with a body.
- A member (any role but `pending`): every write, except the commissioner's below. A GM's game posts its games'
  results, rosters, players, trades, mail, news, offers, draft lists and scouting.
- The commissioner (`role` `commish`; the creator is one): also `commish_only()`: `update` (league info, the period),
  `settings/update`, `tickprocessing/*` (the advance), `schedule/gen/...`, `schedule/delete`, `player/delete`,
  `stats/game/delete`, `stats/player/periodType/latest/delete`, `member/<id>/approve`, `trades/<id>/approve`,
  `member/<id>/delete` and `member/<id>/team/<t>/update/role/<r>` of another member (a GM may remove or move himself,
  but not make himself `commish`), and a collection's `deleteall` / `drop` (`collection_route`).
- Refused: 403 `{"error": "not a member of this league"}` or `{"error": "commissioner only"}`, logged.
A public league (`ispublic`, the default) takes anyone who joins as a GM, so its members' writes are open to any player
who joins; the commissioner can remove them.

Body size at the HTTP layer: `MAX_LEAGUE_BODY` = 16 MB (matchserver.py, compressed), then 32 MB inflated here.
`TRIM_AFTER_BYTES` = 256 KB (compared with the raw, compressed body in matchserver.py `_league`): after a request
this big `release_memory()` (glibc `malloc_trim`, no-op elsewhere) runs.

### 1.2 Routing (`route`)

Paths after the prefix:

| Path | Handler / reply |
|---|---|
| `protected/global/yeartunable` | `{"values": LEAGUE_LENGTHS, "defaultvalue": DEFAULT_LEAGUE_LENGTH}` (0) (Create League length: values 1,2,3,4,0 = 5,10,15,20,25 seasons) |
| `protected/global/TemplateTeamMetaInfo` | `{"templateteammetadata": team_meta()}` (Team Select panel) |
| `global/competition/list` (`?memberOnly=true`) | `{"competition": leagues(...)}`: member-only = leagues the persona is in; otherwise all leagues, invited ones first |
| `protected/global/competition/add` | `{"competitionId": create(b, me)}`; 403 `{"error": "no more leagues"}` when `create` refuses |
| `protected/competition/<league>/<rest>` | league 0: `template_route` (Team Select before a league exists: `team/info`, `team/<org>/players`); otherwise `league_route` inside `store.tx()` |
| anything else | `200 {}` |

`league_route(db, league, rest, q, b, me)` first loads the league (404 `no such league`), checks who may ask (1.1),
runs the once-per-league
fixes (`fix_years`, `fix_free_agents`, `fix_free_agent_kinds`, recorded in table `gmc_fixes`), then dispatches:

| `rest` | Behaviour |
|---|---|
| `info` | `{"competition": info}` |
| `update` | merge body into `info` (except `competitionId`), then `set_today` |
| `settings/info`, `settings/update` | league settings JSON (`ispublic` etc.) |
| `creationcomplete` | `{}` |
| `tickprocessing/<start/end/restore>` | `tick_route` |
| `team/roster/update`, `team/roster/org/update`, or `team/<id>/roster[/update]` with a non-empty body | store rosters into the team record's `roster` (`{"teamIds":[...],"rosters":[...]}` or one roster) |
| `team/roster` (body `listTeamId`) | `{"rosters":[served_roster(...)]}` |
| `team/<id>/roster` | one `served_roster` |
| `teamstrategy/list` | strategies (`strategies` collection) filtered by `listTeamId`, without the Build an AI screen's own `name`, `iscustomstrategyvalid` and `iscpugameAllowed`. A game's start loads both teams' strategies here; with those fields the game could not read the reply, retried three times and showed "server not available (error: reply)", so no game against a team with a saved AI file could start (2026-12-12, rig-verified). `teambyaisettings/info` still serves them |
| `team/<id>/teamsettings/info`, `team/<id>/teamsettings/update` | the flat record `{competitionId, teamId, iscpugameAllowed}` (`teamsettings` collection, key `teamId`; default `false`): "Enable CPU and Sim Games vs. Your Team" in the Play Game popup. The game reads it before it flips it (`GetTeamSettings` `sub_83128E78`, `SetTeamSettings` `sub_8312A3F0`, record `sub_831C8E50`) and gave up silently while the service had no route (player report 2026-12-07: the option only closed the menu). An update needs the team's member or the commissioner (403 otherwise) |
| `team/<id>/teambyaisettings/info`, `team/<id>/teambyaisettings/update` | the team's "Build an AI File" strategy (the fields `teamstrategy/list` serves, stored in `strategies`, key `teamId`). The game loads the screen from `info` and saves it from `update`; both were unhandled, so the upload was never stored nor served and the screen opened on defaults every time (player report 2026-12-08: "Can't upload Build an AI File to the team"). An update needs the team's member or the commissioner (403 otherwise); `info` of a team nobody saved is `{}` |
| `arena/info` | one arena (record alone when `?arenaId=`) or `{"arenas":[...]}` |
| `schedule/...` | `schedule_route` |
| `states/list`, `states/update` | league states, rows `(type, tier, value)` |
| `member/...` | `member_route` |
| `team/info` | teams without `roster` (the game reads replies into a 50 KB buffer) sorted by `teamId` |
| `team/<org>/players` | `org_page` |
| `player/...` | `player_route` |
| `stats/...`, `.../boxscore/...` | `stats_route` |
| `trades/...`, `waiver/add`, `waiver/<id>/accept`, `*/processtick` | `trade_route` |
| `fa/list` | `free_agents` |
| `mailboxitem/<id>/delete` | delete exactly one mail item by `mailBoxItemId` |
| everything else | `collection_route` (generic) |

Unhandled paths log `gmc: unhandled ...` and return `200 {}`. An empty list is returned as `{}`, not `{"x": []}`
(`{"newsItems": []}` crashed the game's hub).

### 1.3 Storage (`Store`, `_Tx`)

SQLite (WAL, `journal_size_limit` 64 MB), one connection `db` (autocommit, `check_same_thread=False`) guarded by one
`RLock` (`store.lock`) that every league request waits on, plus a second connection `reader` for tunnel reads (WAL lets it
read while a league request writes, so an invite never waits on the lock). Tables:

| Table | Content |
|---|---|
| `gmc_leagues(id, info, settings, created)` | `info` = competition JSON (name, creationDate, competitionId, `mbrs`, `teams`, `season`, `tick*` period fields); `settings` JSON |
| `gmc_members(league, persona, doc)` | member docs, PK (league, persona) |
| `gmc_states(league, type, tier, value)` | integer league states |
| `gmc_docs(league, coll, key, doc)` | every other record as a JSON document in a collection |
| `gmc_tick_docs`, `gmc_tick_states`, `gmc_tick_info(league, info, at)` | snapshot taken at advance start |
| `gmc_fixes(league, name)` | one-time fixes applied: `years`, `freeagents`, `freeagentkinds`, `releasedfreeagents` |
| `gmc_tick_run(league, persona, session, seen, dead)`, `gmc_tick_writes(id, league, persona, rest, query, body, mail)` | the running advance and other members' saves during it (1.8) |
| `gmc_counters(league, name, value)` | last mail and member id given |
| `gmc_mail_hidden(league, mail, persona)` | mail a member deleted that others still see |
| `gmc_seen(league, persona, at)` | when a member last played |
| `gmc_results(league, game, home, home_gm, away, away_gm, home_score, away_score, overtime, created)` | the games people played, for the website's results (Rust `gmconnected/results.rs`): noted from a box score's `gameresult` unless the sender's advance runs (those are simulated), once a day per league, game and teams. `gamestats` cannot tell the two apart, so games from before this table are not shown |
| `gmc_votes(league, mail, persona)` | the yes votes for a new commissioner, by the mail that asks for them |
| `gmc_invites(league, persona, sender, at)` | friend invites |

`_Tx` (`store.tx()`): `BEGIN`/`COMMIT` under the lock; rollback on error, and the whole cache cleared only when the
transaction wrote something (`total_changes` moved: a bad read once dropped every league's parsed records); the lock is
always released (a raised BEGIN/COMMIT once held it forever and GM Connected stopped answering until a restart).

In-memory cache: `Store.cache[(league, coll)] -> {stored key: record}` filled by `doc_map`, updated by `cached_put`;
at most `CACHED_LEAGUES` = 6 leagues stay parsed (a league is 20-30 MB parsed), the others are evicted by `used()` and memory
is returned with `release_memory()`. A league unused for `LEAGUE_IDLE` (5 minutes; `RINKSIDE_TEST_LEAGUE_IDLE_MS` for tests) goes
too (`Store::drop_idle`, from the `gmc-idle` thread); its next request reads it again (80 ms for 4,400 players). Before
2026-12-26 six stayed for good, ~100 MB of the match server's 155 in production. Callers of `doc_map`/`docs` get SHARED records and must copy before changing one.
`drop_stale_snapshots` (at start) deletes advance snapshots older than `TICK_SNAPSHOT_DAYS` = 7 (and adds the `at`
column to old dbs).

Template: `GmConnected.template()` parses the JSON (`.json` or `.json.gz`) lazily (~0.3 s), converts years
(`player_years`, `pick_years`), keeps `_nhl_teams` (`nhlTeams`, default 30) and drops the parsed template after
`TEMPLATE_IDLE_SECONDS` = 600 s unused (`nhl_teams()` keeps the count). Only league creation, Team Select and a new
season's schedule read it. Template top-level keys: record lists named like the collections (`players`, `teams`,
`draftpicks` -> `draftPick` via `TEMPLATE_COLLECTIONS`, ...), `schedule`, `nhlTeams`.

### 1.4 League creation and states

`create(b, me)`: inserts a league row, `settings` = body settings + `competitionId`, `info` = `{name, creationDate,
competitionId, mbrs: 1, teams: template nhlTeams, season: 0}`, the creator as member `{id 1, teamid, personaid, role
"commish", counts 0}`, then `fill_league`. It returns None (refused) when the name is not a text of at most
`MAX_LEAGUE_NAME` = 64 characters or the caller is already the commissioner of `MAX_LEAGUES_EACH` = 10 leagues
(each is megabytes; deleting one frees a place, 1.4b). `fill_league` writes `default_states()` into `gmc_states` and every
template record list into `gmc_docs` (key from `doc_key`) except `schedule` (made on the first `schedule/list`), and
marks fix `years` done.

Repairs (`gmc_repair.py`, Rust `repair.rs`), on every template as it loads (`prepare_template`) and once on each
league (fix `players`, not during an unfinished advance): player 0 gets the next free id (the game takes a slot
holding 0 as empty even on his own team, so he could never be dressed: Leo Carlsson in the official template), in
`players`, team rosters (list and slots) and `rookies`, `freeagent`, `rfa`, `contractoffers`, `playerstats`; and a player
on a league team (0-63) with `contStatus` 1 and no contract years (an unsigned prospect a custom roster placed) is
signed: `contStatus` 0, 3 years, at least the league minimum (other statuses are the game's own: 2-4 restricted free agents). The game left such players off their teams, so custom-roster players went missing.
A signed player (`contStatus` 0) on a league team paid under the league minimum (`MIN_CONTRACT_UNITS`; 19 in the
official template, 6 of them AHL-only players with no years and salary 0) gets the minimum, and one year, two-way, when
he has no years: on an NHL roster or once the league called one up, problem 4 of
`sub_82B5F0E0` (the lowest salary, `sub_82B94370`, under the league minimum while the team has players) made the game
refuse every game of that team ("Your team has problems with its roster") although Roster Moves showed nothing wrong
(rig 2026-12-07: Vegas after the first advance).
An NHL team over the salary cap by the game's count gets the same refusal outside the regular season: problem 1 of
`sub_82B5F0E0` is a payroll (`sub_82B5F038`) over the cap (71,400,000) + 4,000 while the phase (`sub_82AF9928`) isn't
4, or over the cap + ~3,000,000 in any phase. The payroll, in dollars, is the NHL team's `contStatus` 0 salaries,
plus the part over 950,000 of each one-way `contStatus` 0 contract on its AHL affiliate, plus 250,000 (matched to the
dollar on the rig with a trace of both functions, 2026-12-07). New Jersey (71,550,000) and Anaheim (71,780,000) are over
it in the official template, so their GMs could play no game (the 32-team league's Devils report); in a league the
minimum-salary repair can push a team at the cap over it too. Fix `cap` (after `players` and `unlisted`, and on every
template): each NHL team over the cap has every counted salary lowered 1% (never under the minimum), repeatedly, until
the payroll is at most the cap less one minimum salary, so the GM can still call a player up.
A player whose `teamID` is an NHL team that the team's roster list (`roster.playerID`) leaves out goes to the team's
AHL affiliate (`teamID` := `ahlAffiliate`; `proTeamID` stays the NHL team): fix `unlisted` (after `players`, before
`cap`), and `send_down_unlisted` on every roster the game posts (1.7). The game's first advance posts lists without some
of a custom roster's players and never moves them (leagues 122-124 on 2026-12-08: 11-13 each), and Trade Players then
showed another player's record in their place: skaters in a team's Goalies tab, a player twice under Rookie Skaters
(rig 2026-12-08 with league 122's records: Montreal's Goalies tab listed two defencemen in place of two goalies). A team
with an empty list or no affiliate is left alone.
Stats Central's Rookie Skaters lists every player whose `bio.rookie` is 1, and the roster flags veterans too (60 NHL
players 26 and over in the official template, e.g. a 28-year-old second-line center; no career-games field is filled
to tell them apart). A player 26 by September 15 of the first season (2015 on the game's calendar, the Calder Trophy's
age rule) loses the flag: on every template, and once on each league as fix `rookies` (after `cap`). The younger
flagged players are real rookies and keep it.

`DEFAULT_STATES`: dict `(type, tier) -> value` (tier 0 = NHL, 1 = its AHL side) copied from what the game's own league
creation sets (read with `NHL_GMC_TRACE=1` "state set" on 2026-11-02). Notable: (0,0) = league date day number (42256 =
2015-09-11), (1,0) phase, (15) league minimum 575000, (20) NHL team count (30), (21) AHL first key, (23)/(24) games
per season (78/72), (79,*) = 1 (without it the salary logic crashes every advance). `STATES_32` overrides for 32
teams: (20,0)=(20,1)=32, (21,1)=32, (4,1)=53, (55..58,0)=64..67, (23,0)=(24,0)=84. `default_states()` applies
`STATES_32` when `nhl_teams() == 32`.

Day numbers: `day_number(date)` = days since 1900-01-01; `game_date(year, month0, day0)` (the game counts months and
days from 0). `FIRST_PERIOD` = tickStart 2015-09-26 (month 8, day 25 zero-based) .. tickEnd 27 Sep.

### 1.4a Custom rosters (`gmc_custom.py`, `gmc_roster.py`)

A commissioner can start leagues from a roster of his own (a fantasy draft or trades made in Edit Rosters, saved
with Customize > Save > Rosters, or a PS3 `SYS-DATA` from roster tools). The launcher's Rosters card lists the
game's roster saves and sends one to `POST /api/gmc/roster?name=<name>` (signed in; GET shows it, DELETE removes
it). `CustomRosters` (table `gmc_custom_rosters`, one row per persona = `xuid_for(username)`, as `identify` keys
the player) keeps the result as a gzip'd template. `GmConnected.template_for(me)` is that template while the player
has one, else the official one; Team Select before a league exists (`template_route`, `team_meta`) and `create`
use it, so the league starts from it and its joiners get its players from the league as usual. A custom league
gets fix `ahlrights` at creation (the official template's rights repair is not for its players). Leagues already
made never change; a new upload or a removal only affects the next leagues.

`gmc_roster.overlay(official, roster tables)` makes the template: a roster save has no league records (GM data,
staff, scouts, draft class, picks: the game's Be a GM set-up makes them, and a 32-team offline save's AHL roster
rows were unusable), so those stay the official league's and each league team (keys 0-63; 62/63 = roster slots
234/235) gets the players of its roster slot:
- a player the official league has keeps his record (ids, contract, waivers) with the roster's looks and ratings
  (`LOOKS`, attributes, equipment); one it lacks (made in Edit Players, or from a club outside the league) is a new
  record (`gmc_template32.player_record`) with a new id. Which league player a roster player is (`Matcher`): the
  one of his id when it has his name or his birth date (a roster made from RinkSide's has the league's ids),
  else the one league player of his name (accents, case and punctuation aside; by birth date among namesakes),
  each league record taken once. A PS3 roster from elsewhere numbers its players its own way: matched by id
  alone, 2026-11-29's first such upload gave 511 league records another man's name and contract and doubled
  1,038 players (the league's copy a free agent or on the same club, the roster's with its own junior club);
- a league player among the roster's own free agents gets its looks and ratings as well, and is a free agent. Until
  2026-12-23 he kept the official ratings (player report: free agents rated up to 8 off the uploaded roster);
- the same man under a second id (his name and birth date, a league record already taken) keeps the first row;
- skater records get the [same overall as the client](../game/skater-overalls.md) from their current attributes.
  The roster importer uses the new value before assigning overflow players to farm teams. Both servers refresh
  the official and custom templates, cached league records on first read, and merged updates before storage.
  Only goalies retain the five-point stale rating check against the official template fit.
- an NHL player's rights (`proTeamID`) are his team's; an AHL player's are the roster's;
- a league team's player on no league team in the roster: a free agent (no deal) when the roster has him in its
  free agents or not at all (`Matcher.roster_ids`: his id when it is him, else his name's); else (a junior or European club, or no row: the official set-up put Seattle's and
  Vegas's prospects on their farm clubs) he stays where the official league has him;
- an NHL team over 23 sends the weakest (three goalies kept) to its farm club; a team over 40 releases the rest;
- lines, dressed players and captains are the roster's when whole (`roster_from_rows`), else made up; a team short
  of 6 defencemen or 12 forwards gets made-up lines with forwards on defence (or the reverse, `relabelled`);
- a team without 2 goalies and 18 skaters refuses the upload (400 with each such team); the GM data's salaries
  are counted again (a fantasy draft can put a team over the cap: no limit, the commissioner's choice);
- `gmc_template32.check` must pass.

Team names, logos, arenas and divisions stay the official ones. Checked 2026-11-29 against the live template: the
shipped roster changes no player's team; a by-position random redraft of all NHL players passes `check` with valid
lines everywhere. Rig (2026-11-29, online_test.ps1 -Tunnel): a roster save with every NHL team's top three forwards moved one team on (Columbus and Ottawa over the cap) uploaded through `/api/gmc/roster`; Team Select showed the moved players, the league was created from it and two advances ran (82 games simulated, every NHL team still dressed 20). Not checked in the game: players made in Edit Players (unit test only). The server package ships `skater_overall.py`, `skater-overall.csv`, `gmc_template.py`, `gmc_template32.py`, `gmc_overall.py`, `roster_xbox.py` and
`tools/content/data/nhlng-roster-meta.xml` (the roster tables' part of the 32-team `nhlng-meta.xml`,
`python online/matchserver/gmc_roster.py meta <nhlng-meta.xml> <out>`) next to `matchserver.py`.

### 1.4b Deleting leagues (`delete_league`, `drop_unused`)

The game has no Delete League, so the launcher does it: its Rosters card lists the leagues the account is the
commissioner of (`GET /api/gmc/leagues` -> `commissioner_leagues(persona)`: id, name, members, season, created,
advanced, `deletes_at`) with a Delete button (a second click within 4 s deletes: `DELETE /api/gmc/leagues/<id>` ->
`delete_league(league, persona)`; 403 for anyone but a member whose role is `commish`, 404 for no such league).
The persona is `Accounts.xuid` (the sign-up name), as for custom rosters.

`gmc_leagues.advanced` is when the league last advanced (`tickprocessing/start` sets it; `create` sets it to the
creation time). `drop_unused()` deletes every league whose `advanced` is older than `UNUSED_DAYS` = 90, one league
per transaction; it runs when the service starts and every `UNUSED_CHECK_SECONDS` (a day) on a timer. A database
from before the column gets it set to the time of that first start, so leagues made before have the whole 90 days
from the deploy (nothing recorded their last advance).

`Store.drop_league(db, league)` deletes the `gmc_leagues` row and the league's rows of every `LEAGUE_TABLES` table
(members, states, docs, the advance snapshot, fixes, invites) and its parsed records in the cache. Ids are
`AUTOINCREMENT`, so a later league never reuses one. SQLite keeps the freed pages for the next leagues' records:
`gmconnected.db` stops growing but does not shrink (a `VACUUM` would need as much free disk again).

### 1.5 The 32-team migration (`restart_for_template`)

Run once at start. If the template has 32 NHL teams, every league whose `info.teams` != 32 is restarted: states, docs,
tick snapshots and fixes deleted; `fill_league` re-run from the 32-team template; news items (`newsItems`) kept; name,
settings, members and their teams kept (NHL keys 0-29 are the same teams); `info` loses `tick*` fields and gets
`FIRST_PERIOD`, `teams`, `season: 0`; state (0,0) set to 2015-09-26. The season so far (results, trades, signings,
mail) is lost. Returns the league ids. Old games are kept out of such leagues by the `X-RinkSide-Gmc` check in `handle`
(HTTP 426). Template side: `tools/content/gmc_template32.py` (section 2.3). Key layout of a 32-team league: NHL keys 0-31 (Utah
in slot 22, Seattle 30, Vegas 31), AHL 32-63 (62 Coachella Valley, 63 Henderson), other leagues' clubs from 64.

### 1.5a A head-to-head game's teams

Each console reads both teams from the league for itself (`sub_82A35DF0`), so the two readings can differ: the host reads
them when it opens the lobby, the other GM when they join, and a line change, a trade or an advance may come between.
**That is not a desync.** Before the match each console sends its own team's record to the other (`sub_832148F0`;
`sub_82C37508` through `sub_832120B0`), and both play with the owner's copy. Seen in the real game: lines and
ratings of both teams were changed on the server after the host had opened the lobby. The host's Starting Lineups showed
the old lines and the other GM's the new ones, but in the match both 38,520-byte records were the same apart from two
words of heap addresses (+72, +38508), and no sync record differed. So a GM's own latest reading is what their
team plays with, and the Starting Lineups screen may show the opponent's older lines. `[match-teams]` in the log has a
digest of both records for every online match, without the words that always differ (`TEAM_PER_COPY`): it must be the same in both players' logs.
A spectator's copy reads no team from the league: it gets both finished records from the first player's game
([spectate-and-drop-in.md](spectate-and-drop-in.md)).

### 1.6 Collections and the generic route

`COLLECTIONS`: endpoint name -> (root key, identity fields). The root key is the JSON container name in the game's
descriptor and also the stored `coll`. Identity fields decide which record an update replaces; `None` means a log
(every record is new). Entries: `gmdata`(teamId), `scoutstaff`->`staff`(teamId), `scoutmisc`, `rookies`(playerId),
`leaguetasks`->`tasks`(id), `scoutvisit`(consolekey), `draftpick`->`draftPick`(consoleKey), `freeagent`(playerId),
`freeagentmisc`(index), `cbainfo`/`cbainfos`, `contractoffers`(playerId, teamId), `leaguetransaction`(log),
`playerstreak`, `retirement(s)`, `rfa(s)`, `tradeblock`, `draftlist`->`draftList`(teamId, consoleKey),
`newsitem`->`newsItems`(log), `leaguetweet`->`tweets`(log), `mailboxitem`->`mailBoxItem`(log). Other stored
collections with their own identity in `doc_key`: `arenas`(arenaid), `teams`/`strategies`(teamId), `players`
(bio.playerId), `teamstats`, `playerstats`, `gamestats`, `draftOrder`(year); `schedule` is keyed by gameId.
Only `scoutvisit` and `freeagent` use `COMPACT` to drop zero-valued fields. Keep zeroes in
`rookies` and `draftPick` because the game distinguishes a missing value from zero.

`leaguetransaction/list` gives each record its place in the log as `leaguetransactionId`. The game posts them all with
the id 1000, and sorts what it reads by that id, the highest first (`sub_8312BD00`, compare `sub_83121B38`), with a
sort that scrambles equal ids: the hub's Transactions tab showed blocks of dates out of order. Harness
`gmc.transactions_in_order`.

`FILTERS` (`filter_keys` in Rust) names the query keys a list is filtered by; **a key it does not name is ignored**, so a
new one must be added there. Two matter to the advance:

- `leaguetasks/list?tier=<n>` (0 NHL, 1 AHL): the game runs each task of the answer whose day has come, for the league it
  asked for, and does not look at the task's own `tier` (`sub_82AF6260`). Unfiltered, every NHL task ran a second time
  as the AHL's: two years off every contract, and advances that took about 60% longer (31.6 s against 18.7 s for one).
- `rfa/list?status=not_void`: every offer sheet but the withdrawn ones. `not_void` is the game's word for `active` or
  `resolved` and is in no record; compared as it is, the advance saw no offer sheet.

`collection_route(db, league, rest, q, b, me)`: the name is the first path part (case-insensitive) and must be in
`COLLECTIONS`. `team/<n>/draftpick/<verb>` is rewritten to `draftpick/<verb>`; a `draftpick .../update` also records the
draft order (`draftOrder` by year, so `run_draft` knows the game posted its own order). Verbs:
- `list`: filtered with `matches` (query keys `owner`, `origteam`, `year`, `round`, `player`, `team`, `teamid`,
  `playerid`, `status`, `league`, `mailboxitemtype`, case-insensitive); `<name>/<team>/list` filters by team;
  `count=true` returns `{"number": n}`; paging via `firstResult` plus `maxResults`/`maxRecords`/`numrecords`; an empty
  draft list for a team falls back to `default_draft_list` and lists are sorted by rank before paging; an empty result is `{}`.
- `add`, `update`, `addupdate`, `addOrUpdate`, `Update`: items from `b[root]` (or the first list in the body, or the
  body). For `draftPick` the stored `consoleKey` of the same (year, round, origTeamId) is reused. Records with identity
  fields are merged over the stored record. `newsItems` add: `stamped_news` (gives each an id, sender, creation time).
  `mailBoxItem`: assigns ids to items with `-1`, and a creation time to ones whose time is invalid (`sent_time_ok`).
- `delete`, `deleteall`, `drop`: a `delete` with an empty body and a team or player in the path
  (`tradeblock/<team>/delete`, `draftpick/player/<id>/delete`) or a filter in the query removes what the same `list`
  would show; otherwise `deleteall`, `drop` (commissioner only) or an empty body removes the whole collection; otherwise
  records named by `listPlayer*` ids or by identity fields in the body. Only the records that go are deleted (by key).

`put(db, league, coll, items)` stores records (logs get key `#n` past the highest existing key; others use `doc_key`).

### 1.7 Rosters (`served_roster`)

The game refuses to start a GM's game ("Your team has problems with its roster", `sub_831A3360` -> `sub_82B7CE50`,
`sub_82B7D9E8`) unless every line slot holds a dressed team player and the team has exactly 18 dressed skaters and 2
goalies. `served_roster(roster, injured, positions)` fixes what is served: empty, foreign or duplicate slots in the
regular lines (`REGULAR_SLOTS`: `l1ld..l3rd`, `l1c/lw/rw..l4*`, `g1`, `g2`) get a free usable player (preferring the
slot's position group, `POSITION_GROUP`), `rosterStatus` is rewritten to the 20 regular-line players when the count is
wrong (`DRESSED` = 20), and the other slots (special-teams units, shootout `s1..s5`, `x1`, `x2`; via `slot_unit` /
`slot_position`) get a dressed player of their position not already in that unit. Player 0 counts as an empty slot.
Injured players (`injuryDaysLeft` > 0 and not `isInjuryPlayable`) are never used. Injuries heal by date (`heal_injuries`, Rust
`gmconnected/injuries.rs`): at the game's own end-of-tick `injury/update` (unanswered until 2026-12-12) and again at
`tickprocessing/end`, a player whose end date (`imsInjuryStatusEndDate`, else
`injuryDate` + `injuryOrigDays`; day numbers as `game_day`) is on or before the league's day gets the healthy template
values (all injury fields 0, eye and scar fields kept); one still hurt has `injuryDaysLeft` cut to the days to his end
date, never raised above the game's own count. The advance counts days down only now and then: in production on
2026-12-08, 41 of league 70's 49 injured players were past their end date and still out (player report 2026-12-12:
an 8-day injury out for 20+ games). A league that had not advanced since then kept them out, so each league also
heals once when it is next opened (`gmc_repair.fix_injuries`, Rust `repair::injuries`, fix `injuries`). Rosters
posted by the game are merged
into the team record's stored `roster` unchanged; the fix is applied on read. After a posted roster is stored, the
team's players it leaves out go to the AHL affiliate (`send_down_unlisted`, 1.4).

A GM's lines (`gmc_lines.py`, Rust `lines.rs`; rig 2026-12-21):
- Edit Lines posts half of a swap with another line: the chosen player is in both slots, the one he replaced in none, and
  the game reads the roster back at once. `served_roster` then kept the first slot, so a player moved down a line went
  back up. `finish_swap` puts the replaced player in the slot the other came from.
- An advance makes all of a team's lines anew when one dressed player was hurt or left. For a team with a GM, `keep`
  puts his lines back into what the advancing game posts: each player still dressed keeps his slots and special units,
  the newly dressed get the rest (the game's own slot for them, else one of their position). The lines kept are the
  stored ones, so a GM's save during the advance counts. A CPU team plays what the game made.

Checks: `gmc.lines_*` (harness `gmc_lines.rs`).

A roster is posted whole, and could be older than the league's (`merge_unseen`). The server remembers who moved a player onto
or off a team, and when each member last read its roster (in memory). A post keeps the moves others made since its poster's
read, and never lists a player of another organisation who is on that one's list. The advancing game's posts are taken as
they are. A player sent down goes on his AHL team's list too, when that has room.

The game posts the club's list first and the player's own record after it. So (`follow`) a player whose record takes him
off an AHL team leaves that team's list: he was put there when the list came without him, though he was traded or
released. And one left off a list as sent down meanwhile comes back onto it when the same member's next record puts him
on that club: a call-up, by a GM who had not read the list again.

### 1.8 Advance (tick) handling (`tick_route`)

An "advance" = the commissioner's game simulating the next schedule period (Rust `advance.rs`, Python `gmc_advance.py`).
`tickprocessing/start`: copy the league's `gmc_docs` and `gmc_states` into `gmc_tick_*`, store `info` in `gmc_tick_info`,
and who advances it in `gmc_tick_run`. `end`: heal injuries, delete the snapshot, keep the newest 1000 news, transaction
and tweet records. `restore`: undo (below). The server does not move the period itself: the game posts the next period (`update` with `tickStart*`) and its date (state
0). An earlier version moved it too and every advance after the first skipped a period. `set_today` (on `update`):
state (0,0) := start of the current period from `info.tickStart*` (a new game writes -1 there). `today()` reads state
(0,0) when > 0, else the period start.

#### An advance that does not end

Only the commissioner's running game sends `end` or `restore`. When it crashed, the league stayed half advanced, and the
next `start` copied that over the good snapshot. The server now undoes an unfinished advance (`undo`: docs, states and
info from the snapshot) when:
- its commissioner asks anything with another ticket (`gmc_tick_run.session`, a hash of the ticket: the launcher gets one
  per game start), or lists the leagues (`global/competition/list`, a menu request; no direct call from the advance
  `sub_831746E0` reaches it);
- a new `start` comes: undone first, then copied. The game's own retry of `start` has written nothing in between. While
  another commissioner's advance runs, `start` is 409, and that game's `restore` does nothing;
- another member asks and the advancing game has been silent for 30 minutes. That game may only sleep, so its later
  writes are 409 (`dead`) until it sends `start` or `restore` (what it does when an advance's request fails). Not covered:
  another commissioner starts an advance after those 30 minutes, and then the first PC wakes up in the middle of it.

When `end` itself is lost, the game says the advance failed, and the server agrees: the next `start` undoes it, with what
the commissioner changed after it.

An older server ends an advance, or starts the next, without touching `gmc_tick_run`. After a rollback and a new upgrade
`run` therefore drops a row whose copy is gone or was made after `seen`. It cannot tell when the older server played on
without either: before such an upgrade, `DELETE FROM gmc_tick_run; DELETE FROM gmc_tick_writes;`.

Other members' saves during an advance are answered as usual and noted in `gmc_tick_writes` (not `member/`, which the
snapshot does not hold). An undo does them again in order, each in a savepoint, with the mail ids they had the first
time: a game may already name them. One that fails is logged and left out. Then the join mails are matched to the members
waiting now. A snapshot without a `gmc_tick_run` row is from a server before 2026-12-21: how much was played since is not
known, so it is never undone by itself, and the next `start` replaces it (logged).

Log lines: `advance by <xuid> from day N`, `advance by <xuid> done`, `advance undone, <why>: restored to day N, a of b
saves by other members done again`. `gmc: <name> is <xuid>` ties the numbers to names (once per connection).

Checks: `gmc.advance_*` (harness `gmc_advance.rs`). The game's side of a 409 has not been run in the game.

### 1.8a Length of a schedule period (`gmc_period.cpp`)

"NHL Schedule Period" in the league's settings is `gametimeticklength`: a number into the game's days table {3, 7, 14}
at `0x8216BF04`. The settings menu takes its choices from the row of setting 247 at `0x82052910` (id, label, type,
lowest, highest, default, count, labels). RinkSide adds three behind the game's own:

| Stored | Choice | Days | Key dates within the season |
|---|---|---|---|
| 0, 1, 2 | 3 Days, 1 Week, 2 Weeks | 3, 7, 14 | end the period (the game's own) |
| 3 | 4 Weeks | 28 | end the period |
| 4 | Half Season | 92 | passed |
| 5 | To Season End | to the season's end | passed |

Both the Windows and Mac clients call `AddGmcPeriods`
before guest execution. On Mac, `OnTitleLaunch` does this for both local and
online rosters. `nhl::mac::WriteData` temporarily enables writes to the read-only
setting and days table and restores their original page permissions. Look for
`[gmc] period: 6 lengths to choose from` in the game log. Without initialization,
the hub treats values 3–5 as indices into the original three-entry table and can
stall on “Downloading competition data from server”.

An advance ends in `sub_8316F098`, which makes the next period: day by day until the length is reached or the day is one
of the league's key dates. `sub_8316E098` lists them as day number and kind; in the first season
(and kind 14, the June before it):

| Kind | Day | Kind | Day |
|---|---|---|---|
| 19 | 27 September, before the season | 18, 2 | 22 and 23 June, the draft |
| 15 | 30 November, the signing deadline | 12, 13 | 25 to 28 June, 30 June |
| 5 | 2 March, the trade deadline | 0 | 1 July |
| 16 | 11 April, after the regular season | 1, 17 | 31 August, 2 October |

Half Season and To Season End pass kinds 15 and 5 and no others. Playoff periods are a round each, whatever the setting.
The added lengths count in the regular season only (the next key date is kind 15, 5 or 16); the summer goes date by date
in steps of two weeks at most. The clubs sign the players they lost on 1 July a few with every advance: after one advance
of 61 days (1 July to 31 August) some farm clubs still had 11 players, too few for a simulated game (`[gmc] simulation:
side 0 has nobody on the ice`). In steps of two weeks they are filled up by the season's start. `sub_8316F098` refuses a number above 2: the hook on its settings read
(`sub_83113590`, lr `0x8316F0E0`) answers 2 with the table's third entry set to the choice's days, and for the last two
passes a list without those two dates.

The game's code counts on two weeks in more places, each fixed in `gmc_period.cpp`:

| Where | With a longer period | Now |
|---|---|---|
| `sub_82A26050`, the task that plays the games, through `sub_82BF2570` | asked for the games by first day, first month and last day, the last month being the same or the next: later games were left without a result, and the next advance failed | with more than 28 days the request (`sub_83114DC8`, lr `0x82BF2AC4`) has the real end; never else: at the turn of the year the game asks for the same days a year ago, where no games are |
| `sub_82BE3898`, adds to an advance's task list (two a day) | wrote past its 64 places: crash in `sub_82BE38B8` | the list grows |
| `sub_831C1100`, the hub's last results | read past its own table of days (`0x82174C9C`): the hub stayed on "Preparing Hub Screen" | the last 28 days |
| `sub_831723B8`, the computer clubs' trades and signings, a round per day of the setting, all on the last day | 92 rounds took 100 s | 14 rounds, the game's most |
| `sub_83134520`, books the days' pay in the GMs' records: payroll x days / season days | the product passed 32 bits from about 61 days on (69,765,000 x 197 was booked as 4,359,406): clubs seemed to have paid next to nothing, could not reach the lowest payroll, and the next advance failed | what the game's sum is short of is added first (`sub_83131000`, lr `0x83134548`) |

- A new length counts from the next period on: the period under way keeps the end it was given.
- Trades, waivers, offer sheets and the roster clean-up run once per advance. With a long period they wait that long,
  and GMs get no notice of the deadlines passed on the way.
- The league service stores the number as it comes; no server change. A commissioner needs a game with these choices: an
  older one cannot advance such a league (the advance fails and is undone). An older game of another member shows a wrong
  text for the setting.
- The three labels have keys of their own (`TXT_RS_PERIOD_*`). No text database has them, so the hook on the text lookup
  (`sub_8296B2A8`) gives the English text in every language.

Log: `[gmc] period: ...`. Rig: `gmc_advance.ps1 -Period 3|4|5`.

### 1.9 Schedule (`schedule_route`)

`schedule/list` (optional `startYear/startMonth/startDay/endYear/...` window): if the league has no games and
`startYear` is given, `make_schedule(db, league, year)` copies the template schedule (months >= `SEASON_FIRST_MONTH` =
7 (August) get `year`, others `year+1`; `status` 0; `gameId` = index). `schedule/gen/year/<y>` rebuilds;
`schedule/delete` clears; both (`clear_schedule`) also clear `gamestats`, which is keyed by game id alone: the new
schedule's ids start at 0 again, and last season's results made its box scores "already in" (1.10); `schedule/update/game/<id>/status/<n>` sets a status; `schedule/add/game*` and
`schedule/update/game` store games (an update without real teams is dropped: as a season starts the game updates a game
it no longer has, teams -16, `gameId` 0, and that record took the place of the new season's first game; the game sends a season's games with `gameId` 0 once a season starts: a game with
the same `game_slot` keeps its id, new ids come after the highest, those of the same request included). Sorted by (year, month, day, gameId).
Both league services also accept an object containing a `schedule` array on the same add route.
They assign IDs in input order and return the games in that order.

### 1.10 Stats (`stats_route`)

`periodType/<season|playoffs>/game/<id>/boxscore/update`: splits the body into `*teamstats` (dict), `*playerstats` /
`*goaliestats` (lists), `gameresult` (mapped through `GAME_RESULT` to a `gamestats` record, e.g. `engoalsaway` ->
`engaway`) and `gamestats`; stored with the `periodType`. A box score whose `gameresult` names a game already in
`gamestats` is ignored: every copy of a played game sends one, each with season lines it worked out, and the second
counted the game again (one loss showed as 0-2). `stats/team/key[/<key>]/periodType/<p>`: console key = team x
`TEAM_STATS_KEY` (150) + season x `TEAM_STATS_SEASON` (6) + league. `stats/player[/<id>]/periodType/<p>[/year/<y>][/type/<t>]`
(optional `?league=`, body `listPlayerId`). `stats/game/list` (body `gamestats` gameIds), `stats/game/delete`,
`stats/player/periodType/latest/delete`.

`stats/player/<skater|goalie>/periodType/<season|playoff>/year/<y>/league/<l>` (the game's `GetPlayerStats`,
`sub_8312D0E0`; `leaders` in Python, Rust `gmconnected/leaders.rs`): the hub's leader tabs. The reply is exactly
`{"stats": [{"playerId": n, "value": n}]}`, best first, or `{}` (descriptor `sub_831C6A98`, reader `sub_831D05B8`);
any other key fails it ("error: reply"). The stat is the one the query's minimum is on: `minGoals`, `minAssists`,
`minPoints`, `withWins=true` (wins), else `minGames` (games). The tabs print `value`; Save Percentage and Goals
Against Average rank the goalies the `minGames` list names by lines the game then asks for itself. `maxRanked` is
applied, the minimum is not: it is the last value of the game's previous list (states 71-74), so last season's
would empty the new season's tabs. The advance asks the same lists (`sub_82B71128`). Harness `gmc.league_leaders`.

### 1.11 Players (`player_route` and helpers)

- `player/<id>/info`: one `served_player`.
- `player/<x>/add`: new players (playerId 0 / 65535 / -1) get the next free id below `NO_PLAYER` = 65535; reply
  `{"playerIds":[...]}` in the order sent (a new season's prospects; before this fix they were all stored as player 0).
  The same body from the same player within `MAIL_REPEAT_SECONDS` gets the same ids: the game's retry made each twice.
- `player/<id>/update`, `player/update/<x>`: `put_players` merges each section over the stored record. The game sends
  `p_overall`/`g_overall` as 0 (it computes them); a previous non-zero value is the fallback until the merged skater attributes are scored.
- `player/delete` (body `listPlayerId`), `player/contract/remaining/<years>/list` (`contract_remaining`, Upcoming Free
  Agents screen, `sub_82B26AC8`; the summer's advance asks for `0`, the contracts that have just run out),
  `player/injured/list`, `player/draftable/<year>`, `player/rookies/<year>/promoterookies`.
- `team/<org>/players`: `org_page(players, org, q)`: players with `bio.proTeamID == org` (an NHL team's players, its AHL
  affiliate's and unsigned prospects; -1 = nobody's), sorted by id, paged by `firstResult`/`maxResults` (default 100).
  Every player of a page must belong to the organisation asked: the game derives the next page's organisation from
  the page's last player.
- `served_player(p)`: a player record keeps four 33-byte rating sets from +130 (overall + 32 ratings, `sub_82B003C0`);
  the game reads `delta_p_*` (skaters) / `delta_g_*` (goalies) into the first set. If every `delta_` is 0 they are
  filled from `p_*`/`g_*`; `traits` stored as an int bit mask is served as 32 flags. The game side recomputes
  overalls in `sub_82B1FAC8` (section 3.4).
- Years: records keep years since 1900 (`GAME_YEAR_BASE`); `BIO_YEARS`, `player_years`, `pick_years`, `record_year`. The
  game adds 1900 on read (`sub_831D0FF8`) and subtracts on write (`sub_831E0800`). `fix_years` converts older leagues
  once (`gmc_fixes` name `years`).

### 1.12 Entry Draft

Game side: draft object, lottery and order for 32 teams (16 non-playoff teams; in GM Connected no team is flagged "in
the playoffs", so the 16 worst of the standings are the lottery's and the 16 best pick 17-32), 7 x 32 picks, pick keys
(year mod 6) x 224. See `tools/codegen/gmc32_sites.py` stages K/U and `documentation/online/gmc-32-teams.md` ("The Entry Draft").

View Draft Order lists pick **owners**. Each round has 32 original slots, but a trade can give one club several
picks and leave another with none. `GetDraftTeamIDsByRound` supplies the owners. At startup
`shared/frontend/branding_assets.cpp` changes `MudLegacyDraftOrder.MAX_TEAMS_PER_PANEL` from 15 to 16 in
the generated `mudlegacydraftorder.big`. This sets both the row count and the right column's starting rank (17).
After launching the client, run `python tools/re/test_gmc_draft_order.py --game-root <game> --cache-root <cache>`
to check the generated movie.

![GM Connected Round 1 with picks 1 through 16 on the left and 17 through 32 on the right](../images/gmc-draft-order.png)

In this simulated season Seattle held its own pick at 10 and Tampa Bay's at 23. The Rangers won the Cup and picked 32nd.

The 30-to-32 league conversion shifts farm keys by two. A traded pick can already use NHL slot 30 (Seattle)
or 31 (Vegas) in the source data. Applying the farm shift to the owner put Tampa Bay's traded first-rounder
under 32 (Utica). Both league services correct unmade picks in memory when loading a 32-team template and
once per existing league (`pickowners` in `gmc_fixes`, after any active advance). Owners 32 and 33 map back to
30 and 31. Other out-of-range owners revert to the original NHL club when available. If an old client posts
a farm owner, an existing NHL owner takes precedence. Completed selections and the roster files stay untouched.
Run the match harness with `--only gmc.draft_32` to check creation, reopening, a stale order post and the rights
awarded on all 224 picks.

The game and both match servers follow this sequence.

- `player/draftable/<year>` returns eligible, unowned prospect IDs for the draft year (years since 1900)
  and up to three previous years. The class is ordered by overall and limited to `DRAFT_CLASS_BYTES`
  (7,900 bytes in an 8,000-byte reply). Scouting uses that class separately from the team's priority list.
- The game posts each team's projected order in `draftList`. Read it by `rank`, including manual changes.
  Only a missing board uses the next open class ordered by rookie `adjTradEval`, then overall.
  `team/<n>/draftpick/update` records the pick order (see 1.6).
- During an advance, `player/rookies/<y>/promoterookies` precedes the last Set Draft Priority period.
  Making picks here erased the boards and displayed next year's class. Acknowledge the request and leave
  the selections to the commissioner's game on draft day. It posts a rookie, a player and a pick per selection.
  At `tickprocessing/end`, `finish_draft` compares the snapshot and current picks. A transition from
  `playerIndex = -1` to an assigned player retires the lists and ages out ineligible prospects.
  Restoring an interrupted advance keeps the previous rankings. Run the match harness with
  `--only gmc.draft_priority` to check both periods, including a restore and retry.
- Outside an advance the standalone promotion request retains `run_draft(db, league, y + 1 - 1900)`. It does nothing if no picks
  exist for the year or any has a player (`playerIndex >= 0`, i.e. already made). Without the game's order
  (`draftOrder` has no year) `standings_order` numbers picks by the standings of the season just played (`teamstats` years
  count from 0: the 2016 draft follows season 0), worst first (points = 2 x wins + OT/SO losses). Each pick (by `pickOverAll`) takes the first still-available player on its owner's draft list, else the
  best left. Goalie limits: `DRAFT_GOALIES` = 1 per team per draft, `ORG_GOALIES` = 5 per organisation. A drafted player
  gets `proTeamID`/`draftTeam` = owner, `draftYear`, `draftRound`, `draftPosition`, `isDraftable` 0, `contStatus` 0, an
  entry deal of `ENTRY_LEVEL_SEASONS` = 3 at least `MIN_CONTRACT_UNITS`, `contCurr2Way` 1, `wiYearFirstSigned`; his
  `rookies` record gets `draftTeam`; draft lists are cleared. (A prospect without a contract failed the off-season roster
  check and every later advance was undone.)

### 1.13 Free agents

`fa/resign/list?dummy=1&firstResult=&maxResults=90`: whose contract the summer's advance takes a year off (`contract_year`;
the game's side is `sub_82B49E28`, run by the league task of the draft's end). As the offline game's own query picks them
(`sub_82B383B0`): `contStatus` 0 with `contCurrLen` above 0, or `contStatus` 2 with 0. The game posts the players back with
a year less, starts the extension (`contEx*`) of one whose deal is over, and makes the others free agents (`contStatus` 4
restricted, 5 unrestricted, until 1 July). Players of no NHL organisation are left out (an AHL club's own, the European
leagues'): the game frees an organisation's players only, so 148 of them were left neither signed nor free. A player on an entry-level deal with under ten NHL games keeps his year. Without
this route no contract ever ran out: no re-signing, no restricted free agents and no offer sheets.

`fa/list?ufa=-1&rfa=2&firstResult=&maxResults=`: players whose `bio.contStatus` is in the asked set (`-1` UFA, `2` RFA),
sorted by id, only `signable(bio)` (an unsigned prospect with `proTeamID` >= 0 or `isDraftable` is excluded), paged
(default 100). `fix_free_agents` creates the `freeagent` pool once (EA's template had one; ours did not).
`add_free_agents`: the game never adds to the pool, so every player update (`player/<id>/update`,
`player/update/...`, `player/.../add`) gives each updated player who is unsigned and `signable` but has no record one
(`sortPosition` after the pool's last). Without it a player the game released as it advanced (a team over the
50-contract limit lets AHL players go; or one a CPU team signed, whose record the game deletes, and let go) was missing
from Free Agents (player report 2026-12-18: 27 such players in one league). `fix_released_free_agents` (name
`releasedfreeagents`) does the same once for every player of a league released before this.
`free_agent_record` builds one record (asking = last contract or the league minimum, `availableStatus` = `AVAILABLE` 1,
`playerInterestRank/InTeam` for `NHL_TEAM_COUNT` = 30 teams, ...). `free_agent_kind`: `posType` 0 centre, 1 wing
(`rightSideFlag` for RW), 2 defence, 3 goalie (`POS_TYPE`); `restrictedStatus` = the game's contract status (-1 UFA, 2-4
RFA; `sub_82A8F938` labels -1 and 5 UFA). `fix_free_agent_kinds` corrects pools made before this (name
`freeagentkinds`). Ages are those of the current season (`season_year`: state (13,0), else the league's day; they stayed
at 2015). `freeagent/topranked/list` (the hub's Top Free Agents, read into 10 KB) is `{"freeagents": [{firstname,
lastname, overallRtg}]}`, the best 20 signable. A custom roster's players without a team had contract status 0, which no
list shows: they get -1 now, and existing leagues once (repair `unsigned`). Constants: `UNSIGNED` -1, `RESTRICTED` (2,3,4). Known gap: the ROLE column (section 6).

### 1.14 Trades and mail

A trade is a `mailBoxItem` whose `metaData` lists traded items (player or pick). Types: `TRADE_REQUEST` `trade_request`,
`TRADE_ACCEPTED` `trade_gm_accept`, `TRADE_DONE` `trade_accept`. `trades/add` (GM offer), `trades/cpu/add` (accepted at once), `trades/<id>/accept|approve` (-> accepted). The advance posts
`mailboxitem/processtick` with `trade_gm_accept` among `listString`; `process_mail` turns accepted trades into
`trade_accept`, which the game lists and carries out itself. Contract offers (`contractoffers`): `list` filters by `isQualifying` and the inclusive range `rejectAcceptStatusStart` /
`End`; `delete` takes plain player ids, `{"contractoffers": [100, 101]}`, within the query's filters. `new_mail`
assigns `mailBoxItemId` from a counter that only grows (`gmc_counters`, as for member ids: a deleted offer's id went to
the next one, and an old accept or a new member got it), the current time (`sent_now`, UTC, month/day zero-based), the asker's member
`id` as sender (the mailbox names a sender by member id, as in the game's own mail; a persona showed "Unknown User",
rig 2026-12-12; older mail with a persona sender is still read as its sender) and `status` `unread`: the hub only fetches mail through `mailboxitem/list?status=unread&count=true`, and every
trade mail the service stored had an empty status, so none ever showed (player report 2026-12-08: "Trades sent to
another user doesn't fall in their mailbox"; all 16 GM-to-GM trade mails in production carried `status: ""`). The
recipient stays the member id the game sent. The game lists the mailbox with only `mailBoxItemType` and `status`
filters (sub_83139248, sub_83139FB0) and does not match the recipient itself, so the service filters each list
(`own_mail`): a GM-to-GM offer (`GM_OFFERS`: `trade_request`, `trade_request_mobile`) is listed only to its
recipients (`trade_recipients`: the member whose `id` (or persona) is `recipientId`, else the GMs of the other teams in
`metaData`); an accepted or processed one (`trade_gm_accept`, `trade_accept`) to its two GMs and the commissioner; one
the commissioner turned down (`trade_commish_reject`, the game's own type, TXT_TRADE_COMMISH_REJECT) to its two GMs;
a waiver to every member (any GM may claim it); a GM's claim (`waiver_accept`) to its sender and the commissioner; a join request to the commissioner; a free agent's answer
(`fa_offer_accept`, `fa_offer_reject`, posted by the advance: the game names member 1 for every team) to the GM of
the team in its `offerteamid`, a CPU team's to the commissioner; a trade the league or a GM turned down
(`trade_league_reject`, `trade_gm_reject`) to its `trade_recipients` (the member it names; a GM's decline names -1,
so the other team's GM); everything else to everyone. `trades/<id>/accept` on an offer from anyone but a recipient, and `mailboxitem/<id>/delete` on an offer from
anyone but its two GMs or the commissioner, are refused (403). Player report 2026-12-11: an offer fell in every GM's
mailbox, and its sender could accept it for the other GM. The Rust server keeps these rules in
`gmconnected/mailbox.rs`; until 2026-12-12 only the Python server had them, so production (Rust) still listed every
offer and waiver to every member.

Commissioner veto (player report 2026-12-12: "accepted trades are supposed to give a notification to the commissioner's
mailbox, with an option to deny"): the GM's `trades/<id>/accept` stores the trade as `trade_gm_accept` with `status`
`unread`, so it is a new notice in the commissioner's hub (the GM who accepted had read it, and the hub fetches only
unread mail). Until the next advance's `processtick` carries it out, the commissioner approves it
(`trades/<id>/approve`, no change) or turns it down by deleting it: `mailboxitem/<id>/delete` from the commissioner
makes it `trade_commish_reject` (unread), which no advance processes. A GM's delete of an accepted trade answers 200
and leaves it, so reading the notice never undoes a trade both GMs agreed to. In the game the commissioner's notice
offers View Trade Details / Delete / Cancel; Delete gives both GMs "Trade Declined - Commissioner Veto" (rig
2026-12-12).

The accepting GM's game also posts its own `trade_gm_accept` for the trade (`mailboxitem/add`, sender his member id,
recipient -1, the same `metaData`). The service drops it when it already holds that trade as `trade_gm_accept`
(`is_accept_copy`): kept, the commissioner had two notices, and the advance carried out both, so the second failed
(its players had moved) and the sender got a `trade_league_reject` ("Trade Declined - Salary Cap or Roster
Limitation") for a trade that went through (rig 2026-12-12; 41 such mails in production).

The game reads the answer to `trades/add` (and `trades/cpu/add`, `waiver/add`) into a buffer of about 1 KB. A trade
of 6 or more pieces made a mail item of over 1100 bytes, which the game read as a failure: it posted the trade three
times, then said "This trade has failed" and "(error: connection)" (league service error 2 after three
`league request -> 200` lines). Every 6+ piece trade on production came three times; 5 pieces (~980 bytes) never
did (player reports 2026-12-15..17). The answer now leaves out `metaData` when the whole would pass
`MAIL_ANSWER_BYTES` (1000); the stored mail and the mailbox keep every piece. The same add from the same sender
(type, recipient, `metaData`) within `MAIL_REPEAT_SECONDS` (60) answers the mail already held, so a retry is not a
second offer.

Trades with CPU teams (`metaData` pieces name the team they leave; body fields read from the game's code):
- `trades/cpu/add` from a member: 403 unless his team is in it. When it takes from another GM's team it is an offer to
  him (`trade_request`), not accepted.
- `trades/cpu/user/add` (an advance; `senderId` the CPU team, `recipientId` the GM's team): an offer to that GM, stored
  with sender -2, the game's own "no member" (`sub_83134D10` sends such a sender nothing), and his member id. A newer
  offer of that CPU team to him replaces it. A team without a GM: accepted.
- `trades/cpu/cpu/add`: accepted, sender and recipient -2. This one and `cpu/user` are the commissioner's only (403).

Whose trade it is (outside an advance): the server sets `senderId`. `trades/add` is between the member's team and one
other, and goes to that team's GM whatever `recipientId` says; else 403. `trades/cpu/add` has his team and at most one
other. A piece whose `teamid` is no number is refused. Only a GM who still runs the other team accepts. `rfaoffer/add`:
`offerteamid` is his own team, for one player of another club's; the mail goes to the GM of the player's `proTeamID`, or
only to the advance when that club has none. `waiver/add` from a GM: his own team's player. `mailboxitem/add|update` from
a GM keeps only what his game posts itself (`members_own`: `member_mail`, `trade_gm_reject`, `rfa_offer_accept`,
`rfa_offer_matched`, `rfa_offer_not_matched`, and `trade_gm_accept` on an `add`), signed with his id. Refusals are logged
as `refused` or `dropped`.

`trades/<id>/accept|approve` needs an open offer or an accepted trade; one withdrawn, turned down or carried out is 404.
A posted `trade_gm_accept` alone accepts an open offer to its poster with the same `metaData`; without one it is dropped.

Offer sheets (`rfaoffer/add`, `metaData` `[{"offerteamid","playerid"}]`; the terms are the `rfas` records): two
`rfa_offer_request` mails. One (`recipientType` `gm`) is the player's GM's, who matches it or not. The other (`commish`)
is listed only to the commissioner's game during an advance, which settles it and deletes it (`sub_83171778` takes only
`commish` ones); the GM's goes with it. Not yet run in the game: whether a Match is followed by a second "matched" mail.

Deleting mail: one record serves everyone who sees it, so a delete hides it for that member (`gmc_mail_hidden`) and removes
it once nobody is left who sees it. A waiver is removed only by the advance. Mail that names a player goes with him when
the advance removes him (`player/delete`, `players_gone`: he retired at the season's end): the advance reads the player of
every waiver, claim, trade and offer sheet, and one it could not find failed the whole advance, on every try, so a league
with an old waiver for a retiring player never got past June (seen in the game on 2026-12-21). A member may not delete mail he does not see
(403). `member_mail` to one member is his and its sender's; to -1, everyone's.

Lists the game reads whole into fixed buffers give the newest records that fit (`newest_that_fit`): news and awards
102,400 bytes, transactions 307,200 (at most 500), mail 122,880.

`replace_mail` updates in place (the mailbox is a log). Mail from the game gets an id and creation time when missing or
invalid.

A waiver is a mail item of the same shape (`waiver/add`, `locString` `TXT_UNICORN_WAIVER`, the game posts it at the
end of a tick, `?endoftick=true`): it goes into the mailbox of the member the game names (the commissioner, `id` 1 in
every league), of the type the game's own `processtick` lists (`waiver_request`). It was unhandled, so no waiver ever
reached a mailbox. It is listed to every member: the game names member 1 for every waiver, and any GM may claim it.
From 2026-12-12 to 2026-12-20 it was listed only to the commissioner, so no other GM could claim one.

Game setup (`sub_82A35DF0`) also checks both rosters (`sub_82A281C8`). A salary cap problem or too few healthy
players can trigger automatic roster moves. Sending a player down can call `sub_82967BA8` → `sub_8312C9D8` →
`sub_8312A1F0` (`waiver/add`) under the opposing GM's ticket. The game retries a 403 three times in total and
shows connection error 2 (`82B08D94` / `82B08ED8`). Those addresses are shared by several requests.

When a non-commissioner GM posts a single waiver for a player whose `bio.proTeamID` matches a CPU team, the
service answers `200 {}` without creating mail or changing the roster. This lets the game finish local cleanup
without making the player available for claims. The last active GM leaving or being kicked makes the team CPU.
A pending join leaves it CPU. A remaining co-GM or a new GM keeps the other team's waiver request at 403.
The GM's own waivers and the commissioner's advance still create normal mail. The HTTP regression check is
`gmc.waiver_cpu_game` on both servers.

A GM claims a waiver with `waiver/<id>/accept` (empty body). It was unhandled, so claimed players stayed on their
teams (player report 2026-12-20; four claims in the prod log that day, each `gmc: unhandled waiver/<id>/accept`). The
service now stores a claim: a `waiver_accept` mail (the game's own type, mailbox type 8) with `senderId` and
`recipientId` = the claimer's member id, the waiver's `locString` and `metaData`, status `read`; one per member and
waiver. A claim on no waiver is 404, from a member without a team 403.

What the advance does with them (RE 2026-12-20, from a `NHL_DUMP_IMAGE` dump):
- The advance's waiver step (`Tick - waivers`, sub_831746E0 calls sub_83174250) runs on every day of the advance
  (one advance is about 14 days). It lists `waiver_request` and `waiver_accept` mail (sub_83139FB0).
- sub_83173A48 keeps each waiver whose player (`metaData` playerid, mail offset +108) is still on the waiving team
  (+104). For a waiver whose player has left that team it sends `mailboxitem/<id>/delete` (sub_83127BB8).
- sub_83173BD0 lists `member/list?role=gm` and matches each claim's `senderId` (+24) to a member's id. It adds that
  member's team to the waiver's claims. A claim on no kept waiver makes a waiver of its own.
- sub_83170DA0 moves each player (WaiverBrain), then sub_83170E78 posts `mailboxitem/processtick` with both types.
  The service then drops every `waiver_accept`, because a claim kept would be carried out again the next day. It
  leaves the waivers, which the game deletes itself as above.
- Mail field offsets (parser sub_8320DFC0): +0 `mailBoxItemId`, +4 `locString`, +24 `senderId`, +32 `recipientId`,
  +136 `mailBoxItemType`, +152 `senderType`, +168 `recipientType`. Mail type table at 0x83A871E0 (0 any, 7
  `waiver_request`, 8 `waiver_accept`, 12 `trade_gm_accept`), role table at 0x83A75D40 (2 = `gm`).
- Waivers the game posts during an advance are processed by the next day's step, so GMs can claim only waivers
  posted on its last day. That is the game's own design.

Checked by the harness checks `gmc.waiver_recipients` and `gmc.waiver_claim` (both fail on the old server). No in-game
rig run yet: the claim's path into the advance is from RE, not seen in a game.

### 1.15 Members, roles, invites

Member doc: `{competitionid, id, teamid (-1 none), personaid (XUID), countcpugamestarted/ended,
counthumangamestarted/ended, role}`; roles `commish`, `gm`, `member`, `pending`. `as_seen`: a commissioner with a team
is listed twice (commish and gm) because the game needs both roles. Endpoints: `member/list` (`role`, `teamId`
filters; pending members only with `role=pending`; every member on a team is also listed once with role `player`,
and `role=player` returns one of those a team, its lowest member id: the League Members actions ask
`teamId=<t>&role=player` and show Kick / Leave League only for exactly one record, sub_831A9EF0),
`member/info` (own records, commissioner last), `member/<id>/info`, `member/<team>/join` (role `gm` if the persona was
invited, else `pending` plus a join request mail to the commissioner,
below), `member/<id>/approve`,
`member/<id>/delete` (kick or leave; also drops the persona's invite, so a kicked player must ask again, and his open
offers, claims and private mail),
`member/<id>/team/<t>/update/role/<role>`,
`member/<id>/team/<t>/isCpugame/<bool>/game(Started|Ended)/update` (id -1 = the asker). `recount` keeps `info.mbrs` =
non-pending members. Approving, and removing or moving another member, is the commissioner's (1.1).

Join requests (player reports 2026-12-07: players joined public leagues at once and could not be kicked). The game
sends `member/<team>/join` and always says "Your join request has been sent and is pending the approval of the
Commissioner" (popup 84 on any success, sub_831AAEA8). The request is a mail: `mailBoxItemType` `join`, `senderId`
the asker, `recipientType` `commish`, `recipientId` the commissioner, `status` `unread` (the hub only
fetches mail through `mailboxitem/list?status=unread&count=true`: an empty status never showed), `metaData` the team id as text (the mailbox reads
it for "I would like to join and become the general manager of the %1s", popup 99). Only the commissioner lists it.
Accept sends `member/<mailBoxItemId>/approve` (sub_8312C098): the asker becomes `gm` and the mail goes, whether or
not someone already runs the team. Sent again it does nothing (it was read as a member id and made the commissioner a GM).
Decline deletes the mail (`mailboxitem/<id>/delete`), which also removes the waiting member. A pending member is not in My Leagues
(`global/competition/list?memberOnly=true`) or `member/list`; he still counts as a league mate for invites.
A request from before 0.32.9 was a pending member without a mail, so the commissioner never saw it (player report
2026-12-08; prod league 28), and asking again returned the old record without a mail. Asking again now mails the
commissioner (replacing any earlier mail of that player's), and the league repair `join_mails` (once a league) mails every
pending member who has none. Rig 2026-12-08: such a request showed in the commissioner's mailbox ("I would like to
join and become the general manager of the Edmonton Oilers") and Accept made the player Edmonton's GM.
Shared teams: a team can have several GMs (friends running one franchise against the CPU). Two members on one team
gave the team two `player` records, which hid Kick and Leave League for both (issue #298). 0.32.10 answered with one
GM a team (a join to a taken team waited until the team was free), which a player report on 2026-12-14 asked to undo,
and listed only the first member's `player` record, and then only he could be kicked (player report after 0.32.10): League Members takes
a row's member id from the member's `player` record and, without one, asks `member/-1/info` and offers nothing (3.3a).
So the plain list keeps a `player` record for each member and only the `role=player` query returns one a team (rig
2026-12-08: three players, two on Anaheim; Kick on both, and kicking the second went through).

Replace as Commissioner is a vote (`gmconnected/voting.rs`, `gmc_voting.py`), as the game's popup says: "The league's GMs
will need to vote with a majority for league approval."
- League Members offers it on the commissioner's row (popup 116) only with at least 5 GMs besides him, active or not:
  the game drops button 29 when `sub_831A9D10` (the `role=gm` records, less the commissioner's own) counts fewer. A
  smaller league never sees it.
- `voting/becomecommissioner` (sub_83127F70): a GM with a team asks. Nothing happens (200, logged with the reason) unless
  every commissioner has been away for 7 days (`AWAY_DAYS`). `gmc_seen` holds each member's last request, written at most
  hourly; for older leagues it counts from the update.
- Every other GM gets one `getcommish` mail (type 9 of the table at 0x83A871E0, "I would like to propose a commissioner
  change for our league"). Accept sends `voting/<mail id>/approvecommissioner` (sub_8312CE68, called from sub_831C2BD0),
  Decline deletes the mail for that GM alone. Its `senderId` is the asker's persona, as in a join request: the game
  looks the sender up by account, and with a member id there left the league with "server is currently not available".
- The asker counts as a yes. It takes more than half of the GMs who played in the last 7 days: the others would hold up a
  league they left. One GM alone therefore takes over at once. Asking again sends no second mail but counts again, as GMs
  may have stopped playing since. A league without any commissioner needs no vote.
- The yes that decides it is answered with `{"teamid": <the new commissioner's team>}`: the voter's game then posts "The
  League has a new Commissioner." The old one becomes a GM.
- The vote ends when the commissioner plays again, when everyone has answered without a majority, or with a new
  commissioner. `gmc_votes` holds the yes votes.
- Checks: `gmc.replace_commissioner`, `gmc.replace_commissioner_vote_ends` (both servers). Rig 2026-12-21, two copies in
  a league of six with the commissioner 8 days away: asked, "Commissioner Changes" in the other GM's mailbox, Accept,
  the news on both hubs and the new roles in League Members.
Leave League by the last member sends `delete`: the league is deleted; with other members left it is 403.

Invites (called by the tunnel in matchserver.py, not over league HTTP): `league_mates(a, b)` (same league; uses
`reader`), `note_invite(sender, invitee, text)` (finds the sender's league named in the invite message, longest name,
or the sender's only league; records via `record_invite`; if the league lock is busy it records on a thread),
`in_league(persona)`. `record_invite` inserts into `gmc_invites` and promotes a waiting `pending` request to `gm`. See
[online/client-online.md](client-online.md) and `documentation/online/community-lobby.md`.

### 1.16 Team Select (`team_meta`, `team_summary`)

`team_meta` builds per-NHL-team summaries from the template (rating, payroll, ages, top three players, farm
affiliate). Stars: `half_stars` maps a mean overall to 0-10 half stars (`STARS_FROM` 65, `OVERALL_PER_HALF_STAR` 2).
Constants: `SALARY_CAP` 71,400,000, `MONEY_UNIT` 5000 (contract values), `RATING_BASE` 36 (stored rating = value - 36).

In the game, joining a league: LT/RT shows dashes and the team's panel loads 500 ms after the last scroll
(`online/client/gm-connected/gmc_team_select.cpp`). The load is several requests (players, `member/list`,
`settings/info`) on the frontend's thread, so it waits for the scrolling to stop; pressing A while the panel shows
dashes loads it at once, and the next A asks to join. How the game does it: the action handler `sub_831AAEA8` (view
`+112` timer handler, `+117` load pending, `+128` index in the team list, `+132` league id) starts a 200 ms timer
(`0x831AAFB4`) in the league menus' list (`sub_82BEB4C0`), and its callback `sub_831A4FF0` requests the team from
`sub_831FA510`. The list is counted down (`sub_82BEA798`) by a stopwatch the frontend update restarts earlier in the
same frame (`0x8299B514`, read at `0x8299B624`), which reads 0 ms in most frames on a fast PC, so the 200 ms took 10 to
16 s. The hook gives this screen's timer a deadline on the real clock and logs `[gmc] team select: loading team ...`.
Four other league screens use the same list and still have the game's slow count: `sub_831A4D88`, `sub_831A6500` and
`sub_831AC2D0` (100 ms), `sub_831AA6B0` (150 ms). A new league's Team Select (`+132` = 0) uses no timer. A load that
fails leaves the dashes, and A does nothing until the next LT/RT, as in the game.

### 1.17 Helpers

`doc_key`, `own` (set `competitionId` to this league), `matches`, `game_slot`, `inflate`, `release_memory`,
`contract_remaining`, `sent_now`/`sent_time_ok`, `average`/`mean_overall`/`overall`. `ROOT_IDS` maps root -> identity fields.

---

## 2. Data tools and generators

### 2.1 `online/client/gm-connected/gmc32.h`, `gmc32.cpp`: the 32-team mode switch

| Symbol | Meaning |
|---|---|
| `extern "C" int nhl_gmc32` | 1 while a league of 32 NHL teams is in use (GM Connected, or an offline league made with the 32-team roster), 0 otherwise |
| `extern "C" int nhl_gmc32_offline` | 1 when those 32 teams are an offline league's (roster slots: Coachella Valley / Henderson are 234 / 235), 0 in GM Connected (keys 62 / 63) |
| `GMC32(a, b)` macro | `nhl_gmc32 ? b : a`; used by the generated code for "count" changes |
| `nhl_gmc32_enter()` / `nhl_gmc32_leave()` | switch on / off (log `[gmc32] 32 NHL teams (GM Connected / an offline league)` / `30 NHL teams`) |
| `nhl_gmc32_series(kind)` | inserted at the start of `sub_82A731E0` (the front end builds its "series"; kind 5 = GM Connected): kind 5 -> enter; another kind -> enter offline when the roster has 32 teams, else leave |
| `nhl_gmc32_roster(ready)` | `shared/filesystem/loose_tree_device.cpp`: `_mods/db/teams32.txt` exists (`tools/content/bagm32_roster.py`) |
| `nhl_gmc32_room(table, rows)` | roster rooms (`sub_82A07E58`): the two calendars get 1,345 rows with the 32-team roster |
| `nhl_gmc32_setup(function, lr)` | logs a league set-up (`sub_82B28FB0`, `sub_82B3DFC8`) |
| `sub_82B1B9D8` hook | a saved league's NHL team count (its state 20): 30 switches the mode off (leagues made before), 32 on |
| `nhl_gmc32_probe(function)` | dev: the first call of each probed function is logged |
| `nhl_gmc32_note(what, a, b)` | dev: log a note |

The mode turns on when the front end opens GM Connected (`nhl_gmc32_series(5)`) and whenever the game connects to the
league service (`online/client/gm-connected/league_transport.cpp` connect hook: `IsLeagueService` -> `nhl_gmc32_enter()`). Offline Season / Be a GM / Be a
Pro have 32 teams too when the roster has them (documentation/game/bagm-32-teams.md); a league saved with 30 keeps 30, and so does
every offline league on the launcher's classic 2014-15 rosters (no marker). Env: `NHL_GMC32=1` / `0` forces the mode
(dev); `NHL_GMC32_PROBE=1` enables probe/note logging. Object sizes are always the 32-team size. Offline-only parts:
`offline/franchise/bagm32.cpp` (simulation guards, the farm-club fill guard, Vegas's human-team bit, the next-season calendar of
a 30-team league) and `tools/codegen/gmc32_sites.py` stages `offline`, `W`, `farm keys`, `farm players`, `records`, `R`, `pro`,
`Z`. Dev: `BAGM32_DEV=1 python tools/codegen/gmc32_gen.py` adds simulation probes (never commit its output).

### 2.2 `online/client/gm-connected/gmc32_patched.gen.cpp` (GENERATED, ~47,000 lines, never edit)

Header: `GENERATED by tools/codegen/gmc32_gen.py from tools/codegen/gmc32_sites.py - do not edit`. It holds copies of recompiled game
league-code functions with single instructions changed (an immediate, a displacement, a counter), each change
annotated `// [gmc32] <reason>` in the copy, as `REX_FUNC(sub_XXXXXXXX)` or `REX_FUNC(gmc32_sub_XXXXXXXX)`
(the generator prints "<n> changes in <m> functions" when run: 429 in 177 on 2026-12-21). The
game's league code is shared by offline modes and GM Connected and has room for 30 NHL teams; the changes give room for
32 always and make the counts follow `nhl_gmc32`. The patched copy is emitted under the function's own name so it
replaces the generated one; the original generated function stays reachable as `__imp__sub_X`. When another source
file in `offline/`, `online/client/` and `shared/` already replaces the same function (`overridden()` in the generator), the patched copy is named
`gmc32_sub_X` and that file calls it instead of `__imp__sub_X`: `gmc32_sub_831746E0` (called by `gmc_fixes.cpp`),
`gmc32_sub_831726F8`, `gmc32_sub_83159B20`, `gmc32_sub_8316EA08`, `gmc32_sub_83171778` (`GMC_TRACE_CALL32`) and
`gmc32_sub_82B5F478` (called by `gmc_trace.cpp`). `overridden()` finds such files by a
`REX_FUNC(sub_X)` or a line starting with an upper-case macro call `NAME(sub_X` (e.g. `GMC_TRACE_B(sub_X, ...)`) in any
C++ files under `offline/`, `online/client/` and `shared/`, and the generator prints which file must call `gmc32_sub_X`. A function replaced elsewhere whose only
changes are dev probes is left out.

Functions patched under their own name (guest addresses, `sub_` prefix omitted): 829400F0 82940120 829551E8 82955240
82955358 82955378 829553D0 829554D0 829555B8 82955F80 82956028 8295B788 8295BA10 8295F820 829602A0 82962EB0 8296E9D0
82973050 82973FB0 829741F0 829742B0 82974F20 829886B0 829A8808 829ABAD0 829B19E0 829CA650 829CCA18 82A079E0 82A07C78
82A137F0 82A13970 82A142D0 82A14AF8 82A1A1C0 82A1A240 82A1ACF0 82A1CC78 82A1E910 82A1EE18 82A356F0 82A44070 82A488A8
82A4B7F8 82A59058 82A59068 82A59090 82A5E938 82A622B8 82A6CBD0 82A731E0 82A783D8 82AE9CD0 82AF85A8 82AF93B0 82AFBED0
82AFBF30 82AFC298 82AFC2C0 82AFC398 82B07C08 82B0A250 82B0B798 82B0BD18 82B0C1F0 82B1AB48 82B20C60 82B214A8 82B27D70
82B284B8 82B28FB0 82B2D740 82B34740 82B3BBE8 82B3DD28 82B3DFC8 82B3EDC0 82B40810 82B4A540 82B4E838 82B50F80 82B524E0
82B57FC8 82B5B8D8 82B5D9E0 82B5F378 82B5F4C8 82B5F620 82B5FA60 82B606A8 82B63708 82B63768 82B63838 82B662F0 82B664B8
82B686C8 82B698F0 82B6AA10 82B6DF90 82B6F488 82B6FFD8 82B741E8 82B76240 82B78AD8 82B858E8 82B879F0 82B8EA38 82B8F0F0
82B95678 82B98C30 82BE0460 83139AA0 831C1508 831F9CD0 831FA2E0. To find one, search the address in the file. Most are
unnamed in the code (names only where `tools/codegen/gmc32_sites.py` comments give them; see 2.3).

### 2.3 `tools/codegen/gmc32_gen.py` and `tools/codegen/gmc32_sites.py` (generator and change list)

Run: `python tools/codegen/gmc32_gen.py [--generated generated/default] [--out online/client/gm-connected/gmc32_patched.gen.cpp]` (needs the
recompiler output under `generated/default/nhllegacy_recomp.*.cpp`). It indexes `DEFINE_REX_FUNC(sub_XXXXXXXX)`, copies
each function that has a listed change, replaces the instruction groups, and stops if an instruction at a site is not the
expected one (a different build or recompiler output cannot patch the wrong thing). `tools/codegen/gmc32_sites.py` holds `STAGES`
(dict stage name -> list of changes) and helpers `imm` (change an immediate), `count` (a team count that follows
`nhl_gmc32`), `probe`, `replace`, `before`; `changes()` returns all. Stages follow the Puck Peak Legacy Updater PS3 patch
stage of the same letter; comments in the file give object sizes and detail:

`STAGES` keys, in file order: `A`, `D`, `T`, `B`, `N`, `L`, `C`, `K`, `mode`, `G`, `team select`, `day teams`, `E`,
`P`, `team cache`, `load`, `M`, `P2`, plus the dev-only `notes` and `probes`. The comment block headings name "Stage C / M",
"Stage K / U" and "Stage P/H"; there is no separate `U` or `H` key.

| Stage | What it covers |
|---|---|
| A | GmLogic (`*0x83BD8330`, made at `sub_82A622B8`, ctor `sub_82A5E938`) and SalaryCapManager (made at `sub_82B63768`, ctor `sub_82B63708`): per-team flags and counts for 32 |
| D | league simulator object (`*0x83BC72E8`, made at `sub_82962EB0`, ctor `sub_8295F820`) and its block; the day run `sub_82973050` stack table |
| T | StatsCache team rankings (`sub_829886B0`); the count is deliberately kept at 30 (every ranking shows 30 teams) |
| B | League object lists (ctor `sub_82B0BD18`): farm key by NHL key, competition teams, farm roster info |
| N | NHL competition written in code (`sub_82A1E910`): slots 0-31, 2026-27 divisions (Seattle in Pacific, Vegas 8th, Utah Central 8th) |
| L | farm league written in code (`sub_82A1EE18`): AHL slots 32-63 |
| C / M | team keys (NHL 0-31, AHL 32-63, "60 league teams" -> 64); `sub_82B2D740` league team table |
| K / U | draft object (`*0x83BDC408`, made by `sub_82B74D98`), `sub_82B741E8` new draft, `sub_82A2ED68` posts picks, CPU draft `sub_82B6F488` / `sub_82B686C8`, new-year picks `sub_82A356F0`, league set-up `sub_82A1CC78` |
| mode | `nhl_gmc32_series` before `sub_82A731E0`; `nhl_gmc32_leave` before `sub_82B28FB0`, `sub_82B3DFC8` |
| G | `sub_82A783D8` (CNHLSeries::GetTeamIDsForDivisionId) stack room |
| team select | `sub_831FA2E0` GM Connected's Team Select team list written in code: 0, 2-31, 1 |
| day teams | `sub_82B78AD8` a league day's teams (team 31 overwrote the advance's calendar register: every advance was undone) |
| E | calendar loader `sub_82A0DB08` (team count from `sub_82A07C78`; a home team >= count was read as the All-Star game) |
| P / P2 | roster upkeep loops over NHL teams 0-29 (Seattle/Vegas rosters were never checked); P2 also the staff counts (Puck Peak stage H) |
| team cache | `*0x83BC7188` made at `sub_82A142D0`: "players loaded" flag per organisation |
| load | `sub_82B4A540` a league's load: other teams' rosters up to key 63 |
| ADV | an advance's roster clean-up `sub_831726F8`, its changed flags, RFA offers and saved roster states: 32 teams |
| LINES | the clean-up keeps a human GM's valid lines (#448) |
| GMREC | a team's GM record `sub_82BED038` / `sub_82BED0A0`: limited by the table's own count |
| FLAGS | per-team flags cleared for 32 teams (`sub_82B77488`, `sub_82B58AC0`, `sub_82B600C8`) |
| TRACK | a career's per-team bytes: 32 teams, 30 and 31 in the saved block's unused end (`nhl_bagm32_track`, [gmc-32-teams.md](gmc-32-teams.md)) |
| replies | bigger reply buffers for `player/<id>/info` (`sub_82B2E998`) and `stats/player` (`sub_82B317D0`) |

Dev stages, read by `tools/codegen/gmc32_sites.py` at generation time (so they need a re-run of `gmc32_gen.py` and a rebuild):
- `GMC32_PROBES=<file of hex function addresses>` adds stage `probes` (one `probe(addr)` per address); at run time
  `NHL_GMC32_PROBE=1` then logs the first call of each.
- `GMC32_NOTES` (any value) adds stage `notes`: `before(...)` inserts of `nhl_gmc32_note(...)` at a list of sites
  ("log the series object's making and dropping"), logged with `NHL_GMC32_PROBE=1`.

Sibling data tools (Python, not part of the C++ build; read only their docstrings for this doc):
- `tools/content/gmc_template.py --db/--save --meta --out`: 30-team league template from the shipped roster (a Be a GM save is
  preferred) using the game's own serializer field names (`LeaguePlayerInfoReader` / `LeagueTeamInfoReader`).
- `tools/content/gmc_template32.py --template --db --meta --out [--schedule]`: turns it into the 32-team template: keys moved
  (AHL +2, others +4), Seattle and Vegas added (roster players, lines, contracts, strategies, GM data, picks),
  Coachella Valley / Henderson with the roster's players of the two clubs (topped up with free agents), the AHL clubs'
  rosters from the roster database where a 30-team league dressed them with other clubs' players (`ahl_from_roster`,
  docs in documentation/tools/python-tools.md), 2026-27 divisions, 84-game real schedule from
  `tools/content/data/nhl_schedule_2026_27.json`, picks numbered for 32 teams (224 per year).
- `tools/content/gmc32_db.py --game <game folder> --puckpeak <Puck Peak repo>`: writes `_mods/db/nhlng-meta.xml` and `nhlng.db`
  with league-table fields wide enough for team 31 / AHL key 63 and room for 32 teams' GM data, staff and picks; only
  league tables change (roster saves untouched); idempotent. The roster pack ships both files.

---

## 3. Game-side C++ hooks (`online/client/`)

All are in the CMake target `nhllegacy` (`gmc_trace.cpp`, `gmc_fixes.cpp`, `gmc_members.cpp`, `gmc_team_select.cpp`, `gmc32.cpp`,
`gmc32_patched.gen.cpp`). Hooks
follow the repo pattern: `extern "C" REX_FUNC(sub_XXXXXXXX)` replaces the recompiled function and `__imp__sub_XXXXXXXX`
calls the original (see [re/hooking-guide.md](../re/hooking-guide.md)). The hooks are installed in every mode (they
are not gated on `nhl_gmc32`). The code comments place all of them in the GM Connected menus, league requests and the
league advance's simulation of league games; none touches match netcode. That the simulation helpers
(`sub_82A57778`, `sub_8298A438`, `sub_82A5C4D0`) never run inside a live lockstep match is (inferred) from the
comments, not shown; their changes only act on degenerate input (total <= 0, 32 identical draws), so normal results
are unchanged.

### 3.1 `online/client/gm-connected/gmc_fixes.cpp`: behavioural fixes (always active)

| Function | What it is | What the hook changes |
|---|---|---|
| `sub_831746E0` (r3, r4 = league info; period start day/month/year at info +76/+80/+84) | one league advance: plays the league from its date (calendar `*0x83BDC000`, u32 +16) to the end of the period, fails unless the date then equals the next period's start. Calls `gmc32_sub_831746E0` | when the date is -1 (new league) or equals the guessed date (`g_guessed_today`), sets it from the info's period start (`DayNumber`) so the first advance no longer fails and restores; calls `GmcTraceAdvance` before/after |
| `sub_82E27EC0` (out, year, month, day) | makes a day number; the call at `0x83175870` (return address `lr == 0x83175874`, the only case the hook acts on) is the advance's "period start" compare | after the original, writes the league's current date into `out` so the end-of-advance check holds (the server's date/period are authoritative) |
| `sub_831D0FF8` (a player read from a league reply) | per-player reader | if the league has no date (-1), sets it to `kLeagueStart` = 42271 (2015-09-26) and `g_guessed_today`, so ages are not in the millions before the first advance |
| `sub_82B1FAC8` (player record, mode) | works out a player's overall from the first rating set (+130) and position/style weights (`sub_82A66610`, `sub_82A66948`) | if it returns 0 and the record's +130 byte is 1..63, keeps the league's sent overall |
| `sub_82A57778` (weights, count, total) -> index | simulation weighted pick | total <= 0: no draw (returns 0); index kept below `count`; after 32 identical results in a row picks the next candidate (fixes an endless puck-carrier pick, `sub_82989A78`, and a divide by zero in `sub_82A57670`) |
| `sub_8298A438` (simulated game) | looks for a drawn position among a side's players on the ice | skips the event if a side has nobody on the ice (logs up to 20); resets the draw counter and marks "in position search" |
| `sub_82A5C4D0` (draw table, r4, r5) -> position 0 C, 1 LW, 2 RW, 3 LD, 4 RD | position draw | after 32 draws inside one `sub_8298A438`, walks positions in turn (a four-man penalty kill without a RW looped forever) |
| `sub_8316D6B8` (error 1..11) | shows a league service error ("This RinkSide server is currently not available") | logs the error and caller (`tools/content/roster_default.py` adds the cause text); held back while `sub_82A30F58` below may ask again |
| `sub_82EA3680` (r4 = reason, 6 = `PLAYER_LEFT`), `sub_82EA3A90` (r5 = change, 1 = `PLAYER_LEFT`) | the game lobby's session listener: send the alert "Your opponent has left the match" | an invite accepted in one's own GM Connected lobby shows error 9 (`TXT_MUD_ACCEPTED_GAME_LEAVING`, from `sub_8313C780`), whose OK leaves the league and joins, and leaves the lobby in the same frame; this alert then closed that message and the game waited for ever on an empty screen (both GMs had chosen "Play against User team"). It is dropped for 3 s after error 9. Log: `own lobby left for an accepted invite` |
| `sub_82A30F58` (r4 team ids, r5 rosters) | reads teams' rosters (`team/roster`); the call with lr `0x82A36600` is a GM Connected game being made (`sub_82A35DF0`), whose result the game ignores: it went on with the rosters this console had | for that call only, a lost connection (error 2) gets up to two more rounds of the request's three tries, none starting after 20 s; then the error is shown as before and logged. The game then goes on with this console's rosters, which in a head-to-head game is no desync (1.5a) |
| `sub_83193BA0` | sends one league request and waits (r3 0 = reply came; else no connection, 15 s timeout, HTTP error); its caller `sub_82B08600` tries 3 times then shows error 2 | logs failures and requests of 3 s or more with the caller |
| `sub_831A9920`, `sub_831F6388` | reply handlers' failure callbacks (vtable slots `0x8217593C`, `0x8217ACE4`) that show "not available (error: connection)" themselves | log via `GmcLogFailureCallback` (name, vtable, call chain). `sub_831F6388` with lr `0x83143DAC` = the member lookup `sub_83143C28` (user service `"user"` vfn+4 per 64-bit id) could not name a league member: Blaze answers offline members from `KnownUsers` (`servers/blaze.md`) |
| `sub_82B5F560` (SalaryCapManager, r4 = team) | works out a club's salary cap record again; the roster clean-up `sub_829A8808` calls it for any club key below 32 | does nothing for a club without a record. Clubs outside the NHL's system have keys -1 to -24: when one of their players retired, the game wrote up to 8 KB in front of the table, over the league's event list (`*0x83BDCAB0`) among others, and crashed when the league was next loaded or left (`sub_82BB5D60`). Offline franchises too |
| `sub_82A2ED68` (r4 year, r5 round-1 order, r6 later rounds' order, r7 team count) | posts a draft order; the draft is made by `sub_82B741E8` | `FillOrder` logs each order and fills empty or duplicate places with the missing teams (an unfilled place wrote past a table and crashed) |

Exported/shared: `g_guessed_today` (global), `GmcTraceAdvance`, `GmcTracePositions`, `GmcLogFailureCallback` (the last
three are defined in `gmc_trace.cpp`).

#### Measuring an advance

The commissioner's log includes one `[gmc] advance timing` line per call to `sub_831746E0`. It gives elapsed
wall time, blocking request count and time, and reply reader time on that thread. The two subtotals can overlap
when the network pump runs callbacks. Check the advance outcome separately. To compare runs, start from the
same local league snapshot with tracing off. Restart with `NHL_GMC_FAST=0` for the original paths.

The finishing stage can include the entire season calendar after the simulated period has committed.
In `gmc_fixes.cpp`, `sub_82A0DB08` scopes the upload to one call on the commissioner thread.
Only its 1,344-game loop through `sub_82BECC58` uses the batch path. The game builds each row as
usual. For online adds, `sub_831141F8` groups up to 32 consecutive rows in each of 42 requests.
`sub_83113030` and `sub_8316F630` handle the larger buffers and request body. Before the original
`sub_83179A68` applies a response, the hook checks the count, order, fields and assigned IDs.
On a failed request or incomplete echo the client resends that group individually and stays on
single adds for the rest of the loop. Matching schedule slots keep their IDs. This never retries
the period or its box scores. Single edits and other calendar sizes take the original path.

The performance stage in `tools/codegen/gmc32_sites.py` changes four functions. Regenerate with
`python tools/codegen/gmc32_gen.py` after game codegen.

- Each blocking league request (`sub_83193BA0`) sleeps 1 ms before the first two network pumps, then
  2, 4 and 8 ms in stages. After 128 ms of requested sleeps without progress it resumes 16 ms polling.
  A successful non-peek league socket read of at least 1 KiB on the pumping thread restarts the short
  waits. During an advance, a successful league send of at least 1 KiB counts too. After progress the
  pump can yield for up to seven consecutive polls. It sleeps on the eighth and immediately on a
  stall. Each request tracks its own backoff. The game's completion flag, timeouts, retries and
  restore flow stay in place.
- For the duration of one advance request's serializer (`sub_8316F630`), the append routine
  (`sub_8265D440`) remembers the end of that output string. Without this change it scans the entire
  growing JSON document for every field. Reuse requires the same buffer, capacity and a terminating
  zero at the saved position. The original source scan, copy, truncation and return value remain.
  A truncated append invalidates the saved position. No data is reused between requests.
- The JSON reader (`sub_8312D960`) remembers field indices for one reply. It checks the parent and the full
  case-sensitive name on every hit. A miss runs the original container and field scans, which preserve the
  first match and error 10000. Serialization, value conversion and callbacks still run in the game.
- The league simulator (`sub_82A5CBB0`, called by `sub_82983458`) batches long runs of identical weight
  adjustments for positive intervals. It leaves the final subtraction, comparison and signed clamp in place.
  The helper is shared with offline league simulation. It makes no random draws.

Player updates, box scores and the reads between saves keep their original request boundaries.

From a Windows developer shell with clang++ on PATH, run
`python tools/tests/gmc_perf.py --sdk <ReXGlue-install>` after game codegen. Add `--template <json-or-json.gz>`
to use the field names in a league template. The replay compiles both versions, checks guest writes and results,
and saves `out/gmc-perf/results.log`. It supplies tokens and a simulated clock to isolate the loops.
For a full advance, start an isolated local league with a complete template. Save a SQLite backup with
the services stopped. As commissioner, choose Game Menu > Advance Schedule Period and confirm. Record
the timing line, server's `advance done`, and first and last schedule POST times, if any. Check the hub
shows the new dates, `gmc_docs` contains the expected game stats and `gmc_tick_info` has no pending
snapshot. Repeat on a copy of the backup with the other value of `NHL_GMC_FAST`. A timing line alone can
describe a rollback. Include the separate `[gmc] season schedule` time when estimating when the hub
will be usable. Compare the flattened `schedule/add/game` requests and echoes against single adds
from the same fixture, including game IDs and order. To exercise recovery on a disposable service,
return just the first game of the first batch after storing it. Expect a single fallback, 1,344
individual writes and the same final schedule without duplicate games.

For a regular period, start from a test league with an existing schedule and earlier results.
Verify the player uploads keep their original limit of 30 records. Check that the period advances
once, prior results and game IDs survive, each scheduled game has one result and no snapshot remains.

These Windows runs used the same starting league. Each played 98 games and retained the earlier
184 results. The service delayed each league call by the amount shown. The runs used independent
random draws. Times cover the client advance function and exclude hub loading.

| Regular advance | Added delay | Blocking requests | Time |
|---|---:|---:|---:|
| Before writer and transfer changes | 30 ms | 662 | 58.99 s |
| With writer and transfer changes | 30 ms | 647 | 38.57 s |
| With writer and transfer changes | 90 ms | 653 | 82.39 s |

Example first advances of a 32-team test league on Windows, with the polling, field lookup and
weight optimizations enabled in both runs. Each simulated 86 games with 3,396 players. The local
Python service delayed each league request by 30 ms. The schedule column measures the interval
between the first and last schedule responses. The total runs from the server's advance start
through the final schedule write. These are individual runs with no fixed random seed.

| Season upload | Requests | Schedule | Total |
|---|---:|---:|---:|
| One game per request | 1,344 | 62.25 s | 112.74 s |
| 32 games per request | 42 | 1.90 s | 51.52 s |

Local Windows replay medians over seven runs with clang++ `-O2 -march=x86-64-v3` and 307 distinct
parent/name pairs from a roster template. These measurements exclude tokenization and server latency.

| Work per replay | Original | Optimized |
|---|---:|---:|
| 307,000 field lookups and integer writes | 238.54 ms | 19.57 ms |
| 500,000 player weight calls, 128 intervals | 26.65 ms | 10.08 ms |
| 500,000 player weight calls, 2 intervals | 9.25 ms | 9.69 ms |

With two required network pumps and a simulated reply ready at 5 ms, requested sleeps totaled
32 ms originally and 6 ms with backoff. At 300 ms both totaled 304 ms. The whole advance depends
on server distance, message sizes, number of games and how often the simulator takes each path.

### 3.2 `online/client/gm-connected/gmc_trace.cpp`: dev tracing (env `NHL_GMC_TRACE=1`)

Detailed logging requires `NHL_GMC_TRACE` (non-empty, not `0`). Reply optimizations, the player page guard
and the warning from `GmcLogFailureCallback` run independently. Log prefix `[gmc]`. Uses `nhl::dev::GuestCallers(n)`
(`shared/diagnostics/dev_watch.h`) for call chains. Hooked functions:

| Function | Logged |
|---|---|
| `sub_8312D960` (handler, text, length, descriptor) | the game's JSON reader: bytes, descriptor, result, first 160 chars. A key not under the current container stops the read (error 10000): server JSON must use the game's exact keys |
| `sub_82AFFF70` (loader, org, first, count) | one page of `team/<org>/players` |
| `sub_82B2E6E8` (loader+4) | player list reply handler in/out offset |
| `sub_82A22028` (league, state type, value, r6, tier) | state set (how `DEFAULT_STATES` was read) |
| `sub_82A243E8` (path, ..., reply handler) | each blocking league request: path and outcome (false = failed; inside an advance a failure restores the league) |
| `sub_83111F18` | tickprocessing start/end/restore |
| `sub_831599A8`, `sub_831596C8`, `sub_8316EA08` | the advance "all went well" flag (byte `0x83C18DF0`) set / cleared |
| `sub_83134520`, `sub_83114688` | advance GM data / states (last steps) |
| `sub_82AF8BF0` | the league calendar (kept in `g_calendar`; u32 +16 = today) |
| `sub_83113590` | "settings/info read" (result and caller chain) |
| `sub_8316F098` ("advance step A (settings, schedule)"), `sub_831739E0` ("step B"), `sub_83135B28` (team strategies), `sub_83179868`, `sub_8316EA50`, `sub_8316F048`, `sub_83174458`, `sub_83171070`, `sub_83174250`, `sub_83171778` (RFA offers), `sub_831726F8` (the last two via `gmc32_sub_X`), `sub_82A17038`, `sub_83159710`, `sub_8316F7B0` | each step of an advance: result and caller chain (`GMC_TRACE_CALL`) |
| `sub_8316CBB8`, `sub_8315BB98`, `sub_8316CF68`, `sub_8315BC78`, `sub_8315BE28`, `sub_82AFD518`, `sub_83159B20`, `sub_83172068`, `sub_8316F958`, `sub_82975100` | the roster clean-up step's parts |
| `sub_83170368` (cleanup team check B), `sub_82B639C8` (team cap), `sub_82B580B0` (player cap hit), `sub_82B5FDF8`, `sub_82B5FEB0`, `sub_82B58148`, `sub_82B5F478` (team salary record via `gmc32_sub_82B5F478`; cap at `0x83A15328 + 4`, flag `0x83A14D82`) | cap numbers while check B runs |
| `sub_82983458` (sim record, stat) | player sim weight 0 |
| `sub_82989A78` (simulated game) | next puck carrier pick when a side has fewer than 3 on the ice |
| `GmcTracePositions` (called from `sub_8298A438` in gmc_fixes.cpp) | odd on-ice position sets |
| `sub_831AF0F0` (r3, which) | GM Connected popups with callers |
| `sub_82B93E88`, `sub_82B94050`, `sub_82B93EE8`, `sub_82B940B0`, `sub_82B5F9B0`, `sub_82B7D9E8` | the roster check `sub_831A3360(r3, team)` before a GM's game: 18+ healthy skaters, 2+ healthy goalies, no problem, lines state 5 or 6 (logged only when the caller `lr` is inside `0x831A3360..0x831A3480`) |
| `sub_82B7CE50` (lines) | lines slots: 21 groups of up to 5 roster indices at +4, group sizes at `0x82087658`; an index >= 40 is an empty slot and the lines are invalid |
| `sub_82B7D790` (lines) | true when a line player cannot play (lines state 3): not a skater, hurt (`sub_82B54290`) or not dressed |

### 3.3 `online/client/gm-connected/league_transport.cpp` (GM Connected parts only)

See the [client source map](../../online/client/README.md) for the related roster and invite handlers. GM Connected specifics: `IsLeagueService(sockaddr)`
(port 80 and the configured server IP), `LeagueTarget` (in the `NetDll_connect` hook: a port-80 connect to loopback
or to no address goes to the configured server instead, because the game's DirtySock remap to the XLSP site could be
lost after timed-out requests; the game's sockaddr is restored after the call),
`LeagueHeaders()` adds `X-RinkSide-Xuid: <xuid>`, `X-RinkSide-Gmc: 32` and, if the environment variable
`NHL_ONLINE_TICKET` is set, `X-RinkSide-Ticket`. The `NetDll_send` hook splices them after the request line of every
request on a league socket (`g_league_sockets`, `IsRequestStart`: a first line `GET|POST|PUT|DELETE|HEAD /... HTTP/1.x`)
and reports the original length back to the game. The connect hook adds the socket to `g_league_sockets` and calls
`nhl_gmc32_enter()` when `IsLeagueService` holds, else removes it (handles are reused).

The game sends an empty `Host` field and ends `Accept-Encoding` with LF alone.
A gateway that requires CRLF and a host can reject the first `yeartunable`
request before it reaches the league service. `AppendLeagueFields` fills the
empty field with the configured server's IPv4 address and uses CRLF through
the blank line. This keeps the request on the port-80 league route and leaves
compressed bodies and their lengths intact. The game still counts only the
bytes it supplied.

To reproduce on a local server, put a strict HTTP/1.1 listener in front of
`--league-port` and open **GM Connected → My Leagues**. Before the fix, three
HTTP 400 responses gave `[gmc] league service error 2`. With the fix the listener
should forward `yeartunable`, the competition list and the membership requests.
A refused TCP connection produces the same dialog. Check the game's
`[gmc] league request` result and elapsed time in **Report a problem** to
distinguish an HTTP status from a transport failure.

GM Connected also runs on the online roster: `nhl_gmc32_series(5)` (`gmc32.cpp`, the front end opening GM Connected)
calls `GmcOpened()`, and the next front-end update (`sub_8314E1A0`) swaps in the online roster (`UseOnlineRoster`), as
before an online game; the main menu puts the player's own roster back (`RestorePlayerRoster`). League player ids are
the online roster's (the template is made from it), and the game resolves them against the roster in memory. On a
roster save (loaded in Customize or by the profile at sign-in) Edit Lines showed other players, the team failed the
roster check ("roster problems", Roster Moves listing one name several times), a game against a friend split at the
first faceoff, and the game posted players keyed by its local ids back to the league (2026-12-06: prod leagues 93,
106 and 115 got duplicate players that way). Before, the first swap came at an Online Team Play session's roster
check, after GM Connected had written the league into the roster in memory: it reloaded a plain roster over the league
on each copy at a different point, and the copies split at the opening faceoff even with no roster save (#197; relay:
`C1 record ...: 2 copies differ in archive`, 106 bytes at the first checkpoint). Now that check finds the online roster
already in and does nothing (`UseOnlineRoster` returns when the version is the online one).

Rig 2026-12-06 (`online_test.ps1 -Tunnel [-Otp] -Keep`, two copies, Player1 with a roster save loaded at sign-in):
GM Connected logs `roster: <save> -> online roster`, Edit Lines shows the league's Montreal lines, no duplicate player is
posted; Play against User team (Montreal at Toronto) `[sync-check] 300 records compared, 0 differed` (0.32.5: `the
other copy is out of step, the game rewinds` from record 3, then "You have lost your connection"); Online Team Play vs
CPU, both on Montreal: faceoff checkpoints differ in controller bytes only (0.32.5 without a roster save: 106 archive
bytes).

A league damaged that way has two records of one player: the league's, and a posted one whose key equals its
`worldPlayerID` (the posted record overwrote whoever had that id). `tools/deploy/gmc_repair_posted_ids.py DB LEAGUE...
[--snapshot LEAGUE] [--apply]` (with `nhl-match` stopped: the store caches leagues) maps the posted ids back to the
league's in the posted teams' rosters, lines and transactions, drops a player left on two rosters from the team his
record doesn't name, refills line slots naming players off the team from the template, and restores each overwritten
record from the league's template (or deletes a posted id the template lacks). `--snapshot` restores an unfinished
advance's snapshot instead, when it predates the damage. 2026-12-06 on prod: `93 --snapshot`, 106 and 115 (backup
`gmconnected.db.bak-gmc-repair-20261206`). Afterwards no league had duplicate players. The repaired teams can be short
or over their roster size (115's Montreal: 15 players), which Roster Moves sorts out.

### 3.3a `online/client/gm-connected/gmc_members.cpp`: League Members actions

`sub_831A9BB8(r3 = screen)` picks the popup for the member under the cursor (72-byte entries at `*(screen+3772)`,
cursor `+140`) from the viewer's own member records (`sub_8312F298`, the `member/info` reply, 64-byte records; called
from `0x831A9BE0`). It takes the member as the viewer when record `+40` equals entry `+16`; both hold a word EA's
service filled and RinkSide's leaves at -1, so every row was "you" (popup 109: Leave League / "No actions available").
The hook sets record `+40` from the persona instead (record `+8` high/low, entry `+20` low word), so a commissioner gets
the game's own popups for another member (111/112: Assign as new Commissioner, Assign GM, Kick, View gamer card, Send
Mail) and the viewer's row keeps 109/110. Logs `[gmc] league members: popup <n>`. Popup ids: `sub_831AF0F0`.
Kick (28) and Leave League (30) are filtered by `sub_831AC790`: Kick needs `sub_831AC588`, Leave `sub_831AC6A8`; for a
GM both need the member's own record from `member/<entry+16>/info` (`sub_8312F3B8`; a `gm` or `commish` role slot) and
exactly one record from `member/list?teamId=<entry+24>&role=player` (`sub_831A9EF0`), which the service
answered with none until 2026-12-07 ("No actions available"). Row word `+16` is the member id of the member's `player`
record in the plain list; a member without one gets -1, and `member/-1/info` comes back empty (rig 2026-12-08: the game
sent both requests to the service when the popup opened). `sub_8312F410` can answer the role=player query from the
cache of the last plain `member/list` (`sub_831783C0`, flag `+444`): `sub_83175AD8` keeps a record whose league
(`+0`) and team (`+4`) match and whose role slot `+36 + 8 * role` holds the role (enum: 0 observer, 1 player, 2 gm,
3 commish), and a record sets only its own role's slot. So the plain list carries a `player` record for each team
member, as EA's did; with only `gm`/`commish` records Kick and Leave stayed hidden (rig, 2026-12-07). A commissioner may leave only as the last member (member
count `*(screen+3764)` = 1): he hands the league on with Assign as new Commissioner first.

### 3.3b `online/client/gm-connected/gmc_ice.cpp`: GM Connected ice logo

In a GM Connected game (GM Connected open, `nhl_gmc32 && !nhl_gmc32_offline`; env `NHL_GMC_ICE=0` turns it off) the ice shows the GM
Connected logo where the playoffs show the Stanley Cup Playoffs logo: just inside each end zone, past the blue line,
facing the other end. The ice pieces' ad decals are loaded by `sub_8369D298(slot)` (hooked in
`online/client/match/three_on_three.cpp`): slot 1 the center ice, 3-6 `ice_hotspot_0_<id>`, 7-18 `ice_hotspot_1_<id>`, the id
being the look's u16 at `look + 2 * (index + 2)`, index `0x83B1E190[slot]`. Ad id 5 is the Stanley Cup Playoffs logo
(6 its French version, 35 the Stanley Cup Final's, 2 EA's, which branding already swaps), and slots 7 and 8 are its two
places (regular-season games hold the blank ad 0 there; 3-6 are the boards-side sponsor ads). `IceAd` gives slots 7
and 8 id 5 for the call, and `shared/filesystem/loose_tree_device.cpp` serves `rendering\icesurface\ice_hotspot_{0,1}_{5,6}_cm.rx2`
with `nhl::branding::GmcIceLogo`: each raster cleared and `shared/assets/branding/gm-connected.png` (RCDATA 10216, the
user's trophy-and-wordmark art, 2026-12-12, trimmed to 1024x229) drawn centered at 7/8 of its width. "Open" runs from
GM Connected's series (`nhl_gmc32_series` kind 5 -> `GmcIceOpen(true)`) until the main menu background
(`nhlmainmenubackground.big`, `nhl::online::OnAssetOpen` -> `GmcIceOpen(false)`); logs `[gmc] ice logo on/off`.
`nhl_gmc32` alone stays on after GM Connected is left (no other mode makes a series; every log on record shows kind 5
only), which put the logo in Play Now, Versus, EASHL and HUT games played later in the same session. Offline playoffs keep the Stanley Cup logo. Logs
`[gmc] <file>: the GM Connected ice logo`. Dev: `NHL_ICE_PROBE=1` logs each ad slot's id (`[ice] slot N ad X -> Y`);
`NHL_ICE_ADS="slot=id,..."` forces ids in any game. Rig 2026-12-08: the logo on the ice in a Montreal at Toronto CPU
game, in the decal's place.

### 3.4 Where a game hook meets the server

- Server date/period are authoritative: `sub_831746E0`, `sub_82E27EC0`, `sub_831D0FF8` (3.1) adapt the game to them.
- Server ratings: `served_player` fills `delta_*` sets; `sub_82B1FAC8` keeps the sent overall when it computes 0.
- Draft order uses `sub_82A2ED68`. The priority screen uses `sub_83139AA0` and the game makes selections
  in `sub_82B6F488`. See [the Entry Draft](gmc-32-teams.md#the-entry-draft) for the previous service's saves.
- Rosters: `served_roster` vs the game's roster check (`sub_831A3360`, 3.2).

---

## 4. Server wiring (`online/matchserver/matchserver.py`)

- CLI: `--gmc-template <file.json|.json.gz>` enables the service; `--league-port 80` also serves HTTP on the port the game
  asks for (production: Caddy listens on 80 and routes `/nhl16_hm/` to the match server; local test:
  `tools/e2e/online_test.ps1 -GmcTemplate <file>` passes `--gmc-template` and `--league-port 80`, default template
  `out\gmc-template.json.gz` when it exists).
- Dispatch: any path starting `/nhl16_hm/` goes to `_league` before the other routes; the body is read with
  `MAX_LEAGUE_BODY` (16 MB); the reply is compact JSON with `Content-Length`.
- Tunnel: `Tunnel.gmc` (set unless `role == "api"`) lets league mates invite and message each other as friends do:
  the invite path checks `league_mates`; the message path checks `league_mates` and calls `note_invite` with the
  message text. A split tunnel process (`--role tunnel`, `tunnelsplit.ApiLink`) asks the API process through ops
  `league_mates` and `note_invite` (in `make_handler`). The presence status "Playing GM Connected" comes from
  `status_of` in `make_handler` via `gmc.in_league`.- See [servers/matchserver.md](../servers/matchserver.md) for the rest of the server.

### 4.1 Rust port (`online/rust/crates/matchserver/src/gmconnected/`)
`rinkside-match --gmc-template <file>` serves the same routes with the same answers (compact JSON,
`ensure_ascii=False`) on the same `gmconnected.db`: either implementation opens a database the other wrote, with
the `gmc_tick_info.at` migration and the stale-snapshot drop at startup. `mod.rs` holds the service (identity,
bodies, the big-body lock, the template, the tunnel lookups), `routes.rs` the endpoints in Python's order,
`advance.rs` the advance and stale rosters (Python `gmc_advance.py`), `mailbox.rs` whose mail is whose (Python
`gmc_mailbox.py`), `voting.rs` the vote on a new commissioner (Python `gmc_voting.py`),
`rules.rs` the module-level functions (`served_roster`, `served_player`, `doc_key`, the draft class, Team
Select), `store.rs` `Store` and `_Tx` (one lock, the parsed records of the 6 most recently used leagues, a
reader connection for the tunnel).
- Records are held in `json.rs`'s own type, not serde_json: Python's semantics (`==` and `<` across int,
  float and bool, `str()`, NaN/Infinity, big ints, a duplicated key's last value) and 16 bytes a field, because
  the records of one parse share their key lists. A parsed league takes less memory than in Python.
- A body is inflated and parsed before the store's lock is taken; an answer shares the parsed records and is
  written to JSON after the lock is let go.
- Differences from Python: a body nesting past 900 levels is a 500 (Python's recursion limit is near 1000); a
  JSON string with a lone surrogate (`"\ud800"`) reads as invalid JSON (the body is then `{}`); `str.casefold`
  is approximated by lower case plus the common full folds (`ß`, ligatures, final sigma); out-of-range XUIDs in
  the tunnel lookups answer false / [] instead of raising.
- Custom rosters (1.4a): `custom.rs`, `roster.rs` and `template32.rs`, reading saves with the data tools' `gmc_template` port and
  `nhlng-roster-meta.xml` beside the binary (else `tools/content/data`). A stored custom template is the same JSON as
  Python's, so either implementation serves the other's; the crate README's "GM Connected custom rosters" lists the
  few answers that differ on damaged files.
- Deleting leagues (1.4b): `delete.rs` (`drop_unused` at start and on the `gmc-unused` thread daily,
  `commissioner_leagues`, `delete_league`, `Inner::drop_league`) and `handler.rs` `gmc_leagues`; `store.rs` adds
  the `advanced` column as Python does. Harness checks `gmc.delete_*`, `gmc.delete_mixed` across implementations.
- Checked by `rinkside-match-harness conformance --impl rust --only gmc` (the tunnel checks need the UDP tunnel
  port).
- Measured 2026-11-28 on a synthetic league of production's size (64 teams, 3,684 players, 9 MB upload), medians of
  3 runs, Python 3.12 vs Rust: server CPU per request 5.5 vs 2.7 ms (a 100-player page), 24 vs 5.2 ms (all 64
  rosters), 459 vs 288 ms (an advance's upload of every player; SQLite's writes and commit are ~150 ms of it); memory
  after opening the league 91 vs 48 MB, peak during uploads 140 vs 80 MB.

## 5. `tools/franchise_re/find_franchise_code.py` (RE helper)

Locates the franchise / season-sim engine in the recompiled image (module paths like `GmModeData.cpp`,
`NameGenerator.cpp`, `InjuryGen.cpp`, draft, progression). Functions are named by address only; the handle is the
assert/`__FILE__` path strings left in .rodata.
- Stage 1 `scan_strings`: scan a flat guest image (`IMAGE_BASE` = 0x82000000) for printable ASCII runs (>= `MIN_LEN` 6) that
  match `KEYWORDS` (gmmodedata, leaguelogic, injurygen, namegenerator, draft, rookie, prospect, scout, retire,
  freeagent, schedule, standings, simgame, dynasty, beapro, franchise, ...) and report each VA.
- Stage 2 `crossref` (when `--generated` is given): for each hit ending `.cpp`, find functions whose decimal
  `lis`/`addi`/`ori` address arithmetic (`FUNC_RE`, `SET_RE`, `ADD_RE`, `OR_RE`, tracked per register) equals the string
  VA and list `<- sub_XXXX (file)`.
- Usage: `python tools/franchise_re/find_franchise_code.py <image> [--generated generated/default] [--out report]`. Image: the
  decompressed exe or a runtime dump (`NHL_DUMP_IMAGE=1 <game exe>` -> `guest_image_dump.bin`).
- Related checked-in outputs: `documentation/re/evidence/franchise_re_strings.txt` (string hits, `0x82xxxxxx  text`) and
  `documentation/game/franchise-injuries-reference.md` (injury system: body parts x severity tiers; `injury.cpp`, `InjuryGen.cpp` seed
  `sub_82B7BE58`, `InjuryBrain.cpp` seeds `sub_82B8AE70`, `sub_82B8EA38`). The script docstring cites
  `docs/franchise_re_hits.txt` as an example output; that file is not in the repo (inferred: it was an example path).

## 6. Tests (`online/matchserver/test_gmconnected.py`)

Python `unittest` file (not run for this doc); run with `python -m unittest discover -s online/matchserver -v` (from
the file's header). Classes: `GmConnectedTest`, `MatchServerLeagueTest`, `ThirtyTwoTeamTest`, `EntryDraftTest` (and
subclasses `DraftOrderTest`, `NewPlayersTest`, which blank the inherited `test_draft`), `ServedRosterTest`,
`ServedPlayerTest`, `StoreLockTest`, `MemoryTest`. Coverage by test name: body inflation cap; ticketless requests by
connection, and none without one; year conversion; teams without rosters; org pages; player merges; schedule; advance snapshot/restore keeps
the period; free agents (position, status); upcoming free agents; CPU trade at the next advance; mail ids/delete; parsed
record cache; box scores feed stats; join/roles; invited friend joins; tunnel calls never wait for a league request;
snapshots dropped; posted news gets id/sender/time; league requests need a game ticket; old games kept out of 32-team
leagues; 30-team leagues restarted with 32; draft and standings order; new player ids; roster slot fixes
(`served_roster`); player ratings/traits; failed transaction/commit releases the lock; template idle drop and memory
release. Treat it as the executable spec when changing `gmconnected.py`.
`test_gmc_roster.py` covers custom rosters (synthetic 64-team league): the official roster changes nothing, a
fantasy draft moves players with their rights, made players get new ids, released players become free agents
while others stay, 23 on an NHL team, two goalies required, short positions, reading a real PS3 roster, refusing
other files, a commissioner's league vs another player's, and `/api/gmc/roster` through the server.
`test_gmc_delete.py` covers deleting (1.4b): every table emptied for that league only, its cache gone, a GM or a
stranger refused, the place under `MAX_LEAGUES_EACH` freed, the commissioner's list, the 90-day cleanup (an advance
counts, a new league stays), a database from before the column, the timer, and `/api/gmc/leagues` for a renamed
account through the server.

Harness checks on both servers (`rinkside-match-harness conformance --impl rust|python --only gmc`): `gmc_advance.rs`
(an advance that crashes, is started over, goes silent, was left by an old server or had one in between, two
commissioners; stale rosters, one list for each player, long lists, repeated adds, later seasons) and `gmc_mail.rs` (deletes, ids, offers, CPU trades, own team only, offer sheets, mail of a player the advance removed, contract offers,
approve, Replace Commissioner, Leave League). Each file starts with the ways it could go wrong. `gmc_lines.rs` covers line changes.

In the real game: `tools/e2e/gmc_advance.ps1` (~9 minutes, two copies, in the nightly tier as `gm-connected`; see
`documentation/workflows/testing-and-rigs.md` section 6). It makes a league and lets a second GM in, changes a line,
trades, kills the commissioner's game in the middle of an advance, plays the two GMs' game until one quits, and
advances again. `tools/e2e/gmc_league.py check` reads every roster and line from the service's database after each step.
Not covered by it: contracts, offer sheets, the draft and the summer (played by hand on 2026-12-21; `-Advances 40` gets
there but does nothing in them), and a head-to-head game played to its end. By hand, a finished one was stored once
although both consoles post it, and the next advance did not play it again. A game one GM quits early has no result:
the next advance plays it like any other.

## 7. Gotchas and open problems

The AHL rights repair (2026-11-27) is in `gmc_template32.py` (`ahl_rights_from_roster`) and
`gmconnected.py` (`fix_ahl_rights`, `gmc_fixes` name `ahlrights`). The corrected template restores roster
rights/contracts on the roster club (including shared affiliates/loans), rights team, or its affiliate and imports
missing rights players with their unsigned status, excluding them from free agency and a second draft. A published
32-team template can be repaired directly: NHL rosters/lines and existing AHL lines stay unchanged; missing AHL
rights players are appended undressed, and missing no-club/absent-club players use teamID -1 with no roster. Existing
leagues only restore unchanged signed/rookie contracts in season 0, with no free-agent record and a unique
world-id match; later seasons and missing players are left alone because release/removal history is incomplete.
An active advance defers repair so snapshot restore cannot undo it. Templates without `ahlRights=1` do not
consume the migration. See [the report and reproduction instructions](../../documentation/online/gmc-32-teams.md#ahl-players-nhl-rights-player-reports-2026-11-27)
and `tools/content/verify_gmc_ahl_rights.py`; the artifact is `out/gmc-ahl-rights/verify.txt`.

- The game's JSON field names must match its serializers exactly; a wrong key stops the read (error 10000). Use
  `NHL_GMC_TRACE=1` (`sub_8312D960`) to see what the game parsed.
- Reply buffers are fixed: team info 50 KB (rosters are served separately), most league lists 200 KB,
  `rookies/list` 0x82000 bytes, draftable class 8,000 bytes (`DRAFT_CLASS_BYTES`).
- Empty lists must be `{}`, not `[]`.
- The game's calendar months and days count from 0; record years are years since 1900.
- The commissioner's game moves the period (it posts `update` with `tickStart*`); the service stores it, derives state
  (0,0) from it (`set_today`), snapshots and restores, and never moves the period itself. The game-side hooks (3.4)
  then take the league's date from that stored period.
- Any failed league request inside an advance makes the game restore the league (`tickprocessing/restore`).
- Offline modes keep 30 teams. Extending them would need the roster save's calendar room (32 x 84 = 1,344 games vs
  1,231), the roster's league fields for Seattle/Vegas/their farm clubs, and offline-only stages (F, H, I, J, K, O, Q, R,
  U, V, W, X, Y of the Puck Peak patch) (`documentation/online/gmc-32-teams.md`).
- Coachella Valley and Henderson have no art of their own: they show their parent club's logo.
- Not fixed yet: the free-agent ROLE column (every forward "1st", D "Top 2", goalie "Elite"). The game keeps one role 0-24
  (0-9 forward, 10-18 defence, 19-24 goalie; switch in `sub_82A8F938` via the player's vtable +176; the NHL-role check
  `sub_829A29C8` reads it at +148); where GM Connected's roles come from is (unknown).
- Seattle and Vegas roster players are unsigned (`contStatus` -1) in the roster; the 32-team template signs them (0),
  otherwise the league's first day took them all off their teams.
- `NHL_TEAM_COUNT` (30) in `free_agent_record` counts the interest slots per NHL team; whether 32 teams need more is
  (unknown).
- Never edit `gmc32_patched.gen.cpp` by hand: change `tools/codegen/gmc32_sites.py` and re-run `tools/codegen/gmc32_gen.py`.
