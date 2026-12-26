# rinkside-blaze

The Rust port of RinkSide's Blaze server (`online/blazeserver`, C#). The plan, the inventory and what
the port must not carry over: [documentation/servers/blaze-rust-port.md](../../../../documentation/servers/blaze-rust-port.md).

Status: phase 4.5 (Hockey Ultimate Team) on top of 4.4 (database) and 4.3 (games). Sign-in, GameManager (create, join, state,
settings, sessions, mesh reports, leaving, matchmaking, game lists), rooms and chat, presence with
statuses and games, telemetry events, Versus forfeits, draining, `GET /status` and the observer
routes; with `DatabaseConnectionString` reachable: game ids from the shared sequence, user settings,
known users, every Clubs command, game reports to the reports tables and Versus results to the
match server. Game servers: relayed and dedicated games on a ZProtocol provider, the provider in this
process (StartLocalGameServerProvider: rinkside-node's provider, dedicated games on `rinkside-relay`
children beside this binary, or `RelayCommand` in `game-server-provider-config.yml`) or rinkside-node
hosts over the node link; observers, in-game spectating and vote kick, the provider's port alerts as
telemetry. Hockey Ultimate Team (CardHouse, Online Seasons, the static card tables) with the database,
as master's HUT changes left it: training as five category boosts cleared after each game, head coach
boosts, no contracts, no starting coins by default, the favourite team's logo and jerseys, free cards
that sell for 0, consumables showing their amount, Game Awards coins (getConfig CFGL, capped), getGameRewards,
Online Seasons career data, and the yml files synced at start.
Playgroups (EASHL's club lobby: its members, chat, a member's search bringing the group), a lobby
room's game list (getUserSetGameListSubscription) and the menus' small components (news, ticker, OSDK
settings, seasonal play, tournaments, surveys, online pass, census, association lists, leagues). The
rest of the result path: the 30 s report grace, reports starting or cancelling forfeits, result and
forfeit posts kept in `ResultQueuePath` across a restart (C#'s files), log pruning, the console's
`help` and `status`. Stats and leaderboards (StatsComponent: EASHL's stat groups from reports_otp, the
Elo board from the match server, the club, player and HUT boards) and the EASHL report path
(eashl_games, club records, club-game posts). Run it in place of `blazeserver.exe`, in the folder with the
slot's `zamboni-config.yml`.

```
cargo build --release -p rinkside-blaze -p rinkside-blaze-harness -p rinkside-relay -p rinkside-node   # from online/rust
target/release/rinkside-blaze-harness conformance --blaze target/release/rinkside-blaze.exe [--db]
target/release/rinkside-blaze-harness gameservers --blaze target/release/rinkside-blaze.exe   # only the game server checks
target/release/rinkside-blaze-harness results --blaze target/release/rinkside-blaze.exe       # only the result path checks
target/release/rinkside-blaze-harness queuecompat --blaze <blazeserver.exe> --blaze2 target/release/rinkside-blaze.exe
target/release/rinkside-blaze-harness dbcompat --blaze <blazeserver.exe> --blaze2 target/release/rinkside-blaze.exe
target/release/rinkside-blaze-harness bench --blaze target/release/rinkside-blaze.exe --impl rust [--games | --relayed] [--db] [--hut]
```

`--db` runs a throwaway `postgres:16-alpine` container (Docker, local image only).

## Layout

One binary, with the modules the plan gave as crates (they become crates when they grow):

| Module | Plan crate | What |
|---|---|---|
| `main.rs` | blazeserver | start-up: config, log, database, listeners, background tasks |
| `config.rs` | blazeserver | `zamboni-config.yml`: every `ZamboniConfig.cs` key and default, a small YAML parser (block style, and flow lists and maps one level deep) |
| `log.rs` | blazeserver | NLog's layout, stdout plus `logs/server-[slot-]<date>.log` beside the binary, today's and 13 older kept |
| `console.rs` | blazeserver | the console's `help` and `status` (only with a console on stdin) |
| `api.rs` | blazeserver | HTTP `GET /<ApiServerIdentifier>/status`, the observer routes with `ObserverKey` |
| `net/mod.rs` | blaze-net | listeners (accept backlog 4096 through SOMAXCONN_HINT on Windows) |
| `net/conn.rs` | blaze-net | per-connection reader and bounded writer, frame limit, idle timeout, replies before waiting notifications |
| `net/dispatch.rs` | blaze-net | (component, command) -> handler, routing errors, the sign-in gate, not-ported commands |
| `state/mod.rs` | blaze-core | signed-in players, known users, the outdated list, the shared state, the database handle |
| `state/games.rs` | blaze-core | games, rosters, the search queue and game lists under one lock; join, leave, end, with their notifications |
| `state/presence.rs` | blaze-core | presence to the match server (statuses, games), signing out outdated players |
| `state/telemetry.rs` | blaze-core | game events as NDJSON to `/api/server/telemetry` every 10 s |
| `state/forfeit.rs` | blaze-core | a Versus player leaving in play or quitting by report: decided after 30 s with what the reports said |
| `state/results.rs` | blaze-core | who played a game; a Versus result from both own reports, the 30 s grace, reports that start forfeits |
| `state/result_queue.rs` | blaze-core | result and forfeit posts, retried, kept in `ResultQueuePath` (C#'s files) across a restart |
| `state/ranked.rs` | blaze-core | ranked games' name labels from `/api/players/<name>` |
| `state/drain.rs` | blaze-core | the drain file: no new games, searches ended, exit 0 when nothing is left |
| `db/mod.rs` | blaze-db | the connection (Npgsql connection string), the C# tables' DDL, text-parameter queries, the game id sequence |
| `db/settings.rs`, `known_users.rs`, `clubs.rs` | blaze-db | user_settings, known_users, clubs / club_members / club_messages |
| `db/reports.rs` | blaze-db | games, reports_*, legacy *_l tables; the column allow-list |
| `db/fields.rs` | blaze-db | C# field names and integer widths from `schema.json`: report columns, club settings JSON |
| `links/matchserver.rs` | blaze-links | verify, account name, presence, posts (ureq on the blocking pool) |
| `links/gameserver.rs` | blaze-links | ZProtocol to providers, the provider in this process, the PlayerLeaving callback, what game servers report |
| `links/nodelink.rs` | blaze-links | the node link (rinkside-node's `auth.rs` frames): reserve, join, destroy, reset, revoke, kick; lost nodes |
| `state/observers.rs` | blaze-core | observer tickets and tokens, relay hellos, who may watch, the observer's entry, RSWCH, leaving |
| `components/vote_kick.rs` | blaze-core | vote kick over 'vkck' chat lines, the relay's kick |
| `components/game_manager.rs` | blaze-core | GameManager's game commands and the roles they need |
| `components/matchmaking.rs` | blaze-core | searches, the 5 s matchmaking tick, open lobbies, matchmade games |
| `components/game_lists.rs` | blaze-core | game browser lists, a lobby room's list (user set) and the lobby pass |
| `components/messaging.rs` | blaze-core | chat to a game's players, a room's or a playgroup's members (members only), or to users |
| `components/playgroups.rs` | blaze-core | Playgroups (6): groups, members, attributes, leaders, the Xbox session; companions of a search |
| `components/osdk.rs` | blaze-core | the menus' small components: news, ticker, OSDK settings, seasonal play, tournaments, surveys, online pass, census, association lists, leagues |
| `components/clubs.rs` | blaze-core | Clubs (component 11) on db/clubs.rs |
| `hut/mod.rs` | blaze-hut | HUT start-up (tables, club reset, static tables, the yml files synced), card rows, the economy |
| `hut/schema.rs` | blaze-hut | HUT's DDL, the ClubsGeneration reset, `fcc_*` loaded by COPY keyed by SHA-256, start-up fixes (contracts removed, training migrated, face amounts) |
| `hut/coach.rs` | blaze-hut | training (five category boosts) and the head coach's boosts on every player card read |
| `hut/store.rs`, `trade.rs`, `packs.rs` | blaze-hut | cards, squads, coins, names; the transfer market; pack rolls (HutManager, HutTradeManager, HutPackFactory) |
| `hut/statics.rs` | blaze-hut | the `fcc_*` rows packs roll and build from, in memory, reloaded when `hut_static_files` changes |
| `hut/config.rs` | blaze-hut | packs.yml, tournaments.yml, hut-config.yml (its Values and Game Awards) |
| `hut/seasons.rs` | blaze-hut | Online Seasons (2070) and cups (2069), the HutSeason record and career |
| `components/card_house.rs` | blaze-hut | CardHouse (2148): every command C# answers |
| `components/reporting.rs` | blaze-core | game reports (28, 12), who may report, Versus results to the match server |
| `state/club_games.rs` | blaze-core | an EASHL game's reports: eashl_games, both clubs' records once the clubs agree, `/api/server/club-game` |
| `components/stats.rs` | blaze-core | StatsComponent (7): the leaderboard tree, the Elo board (`/api/players`, kept 30 s), club, player and HUT boards |
| `components/eashl_stats.rs` | blaze-core | EASHL's stat groups (EashlStats.cs) and their counts from reports_otp |
| `components/*.rs` | blaze-core | redirector, util, authentication, user_sessions, rooms |

Messages are the typed structs `rinkside-blaze-proto` generates at build time from
`fixtures/schema.json` (`blaze_proto::types`, see that crate's `build.rs`); nothing generated is
committed.

## The database

`tokio-postgres` 0.7 (no TLS, as C#'s Npgsql string has none), not the sync `postgres` crate: the
server is tokio already, and the sync crate runs its own runtime per client and would block a
worker thread for every query. Up to sixteen connections, one while it is quiet: more open when
queries wait and close after a minute unused (`Db::client`); tokio-postgres pipelines the queries that share one. (One connection was tried first:
settings and club lists were 2-3x slower than C# at 200 clients, as one PostgreSQL backend runs its
queries one after another; eight left HUT squad saves and deck reads waiting behind other clubs' queries.) A transaction takes a connection of its own from a second pool of 24 (`Db::checkout`; 16 left HUT packs waiting for one most of their time at 200 clients; two slots hold at most 2 x (16 + 24) = 80 of PostgreSQL's 100 connections); the `Q` trait runs the same text-parameter queries on either (`Checkout::transaction` gives a `Tx`). Statements of one transaction sent together (`try_join`) pipeline on its connection too: a HUT pack sends its price, its cards (one statement, `insert_cards`), and version bumps in one round trip, and reads `hut_static_files` on that connection too, so it holds it for four (BEGIN, that read, those, COMMIT) and queues behind nobody on the shared ones. Arrays go as PostgreSQL's text form (`{1,2}` cast `$1::smallint[]`); `copy_text` runs `COPY FROM STDIN`. Every query goes through
`db::prepared`: every argument a TEXT parameter cast in the SQL (`$1::bigint`), which keeps NUMERIC(20,0)
ids exact without a decimal crate, on a statement prepared once per connection and kept by its SQL text
(`Stmts`; at most 512 a connection). Before, every call was parsed and planned again: half of PostgreSQL's
time in the HUT bench. A statement whose table another slot changed since ("cached plan must not change
result type") is prepared again, once.
Under load a write's commit waits for its WAL flush, and on a shared connection every query behind it
waits too: HUT avoids writes that change nothing (squadLoad's active flag) and runs independent writes
at once, so their commits share a flush.

The tables are made with the C# statements, word for word, in the C# order, all `IF NOT EXISTS`:
a database made by C# opens unchanged, and C# opens one made here (`rinkside-blaze-harness
dbcompat` checks both ways). Club settings are stored as C#'s System.Text.Json of `ClubSettings`
(field names, enums as numbers), so either server reads the other's clubs.

No SQL text comes from a client. Report member tags and attribute names become columns as in C#,
only through the fix pass's allow-list (`[a-z0-9_]{1,63}` after lower-casing, `ctid` as `ct_id`,
quoted, at most 1000 columns a table); the table names are fixed.

## Rules it keeps (and C# does not)

- A frame header claiming more than 1 MiB closes the connection before anything is allocated.
- Every request body is decoded with blaze-proto's limits (depth 32, 200,000 values); a body it
  refuses, or a member of the wrong wire type, closes the connection.
- No send lock shared between connections: each has a writer task with a queue of 1024 frames; a
  client that lets it fill is dropped.
- A connection silent for 120 s (preAuth's `connIdleTimeout`) is closed.
- Before sign-in only Redirector, Util, Authentication and UserSessions answer; every other component
  answers ERR_AUTHENTICATION_REQUIRED.
- A player is in one game at a time; a disconnect takes them out of it, their search and their lists.
- A mesh report or removePlayer removes only a member of that game; another member's session data
  carries no address.
- A chat line to a playgroup or a lobby room reaches its members only when the sender is one of them.

## Differences from C#

See the port document's deviation tables (sections 6 to 12).

Each request, reply, error reply and notification writes BlazeSDK's debug line (logger `BlazeUtils`,
`<- req:` / `-> resp:` / `-> err:` / `-> async:` with `ID[..], UI[..], CONN_ID[..] Component::name [0x..::0x..]`) at
level Debug, as C# does; an error line gives the code in hex only (C# also names it).
