# Blaze server: the Rust port (phase 4 of the C# to Rust server move)

The Blaze server (`online/blazeserver`, C# .NET 8, [blaze.md](blaze.md)) moves to Rust, together with the parts it
hosts or links: Hockey Ultimate Team (`online/zamboni/ZamboniUltimateTeam`), the game server provider
(`online/zamboni/ZamboniGameServerProvider`, [zamboni.md](zamboni.md)) and the parts of BlazeSDK (Blaze3SDK + Tdf)
and ZamboniCommonComponents it uses. Why: memory safety at the network boundary (the 2026-11-23 code review and
this round's probes found unauthenticated packets that crash the C# server or make it allocate hundreds of MB),
plus speed, CPU and memory, measured before and after so the result can be judged.

Status (2026-11-28, round 1, groundwork): the inventory below; the TDF codec and framing
(`online/rust/crates/blaze-proto`, golden-tested against BlazeSDK); a black-box harness
(`online/rust/crates/blaze-harness`) that passes against the C# server; the C# baseline
(`crates/blaze-harness/baselines/csharp-2026-11-28-provisional.json`).

Status (2026-11-28, phase 4.2): typed messages generated at build time (`blaze-proto/build.rs`) and the server
binary `rinkside-blaze` (`crates/blazeserver`): redirector, Util, Authentication, UserSessions, presence and
`GET /status`, enough for the game's sign-in. Results and deviations: section 6 below.

Status (2026-11-28, phase 4.3): GameManager (create, join, state, settings, sessions, mesh reports, leaving,
matchmaking, game lists), rooms, in-game and room chat, presence with statuses, games and rooms, telemetry events,
Versus forfeits, draining, the observer routes, and an accept backlog past 200. Results and deviations: section 7.
Status (2026-11-28, phase 4.4): the PostgreSQL layer (`crates/blazeserver/src/db`): the C# schema, user settings,
known users, clubs, game reports to the database; checked against C# both ways on a `postgres:16-alpine` container.
Section 8.

Status (2026-11-28, links round): the game server links: ZProtocol to providers, the provider in Blaze's process
(StartLocalGameServerProvider), the node link, observers for real (tickets, relay hellos, '@' sign-ins, the
mid-match replay, in-game spectating, RSWCH, RSLIVE, `/observers`, `/spectatable`) and vote kick. Section 9.

Status (2026-11-28, playgroups round): playgroups with companions in matchmaking and playgroup chat, a lobby
room's game list (getUserSetGameListSubscription, its request type now in the schema), the menus' small
components (news, ticker, OSDK settings, seasonal play, OSDK tournaments, surveys, online pass, census, association
lists, leagues), the provider's port alerts as telemetry, telemetry's report event, club games grouped by club in
presence. Section 11.

Status (2026-11-28, results round): the 30 s report grace, reports starting or cancelling forfeits, results voided by a
game server failure, the result queue folder in C#'s format, log pruning, the console's `help` and `status`. Section 12.

Status (2026-11-28, stats round): StatsComponent (EASHL's stat groups from reports_otp, the Elo, club, player and
HUT boards) and the EASHL report path (eashl_games, club records, club-game posts). Section 13. Left: only the SSL
redirector, by choice (section 11, "Left").

Status (2026-11-29, HUT parity round): master's Ultimate Team changes (training boosts, the head coach, no
contracts, no starting coins, the favourite team's kits, free cards, consumable amounts, Game Awards coins,
getGameRewards, Online Seasons career data, the yml sync) ported after master was merged into rust-port. Section 14.

## Where is ...

| What | Where |
|---|---|
| Every component, command and notification the server answers or sends, with TDF types | `crates/blaze-proto/fixtures/inventory.json` (written by golden-gen, by reflection over the built server) |
| Every TDF type those need (members, tags, declared types) | `crates/blaze-proto/fixtures/schema.json` |
| Golden bytes from BlazeSDK's encoder and the value trees they hold | `crates/blaze-proto/fixtures/golden.jsonl`, `tdf/*.bin`, `frames.jsonl`, `frames/*.bin` |
| The generator (C#) | `crates/blaze-proto/golden-gen/` (`Inventory.cs`, `Filler.cs`, `TdfModel.cs`, `Program.cs`) |
| TDF codec, schema, Fire frame | `crates/blaze-proto/src/tdf.rs`, `schema.rs`, `frame.rs` |
| Typed messages (generated from `schema.json`, never committed) and the command table | `crates/blaze-proto/build.rs`, `src/typed.rs`; `blaze_proto::types`, `blaze_proto::inventory` |
| The Rust server | `crates/blazeserver` (`rinkside-blaze`; its README maps the modules) |
| Codec checks (golden, malformed input) | `crates/blaze-proto/src/bin/blaze-proto-check.rs` |
| Games, the search queue, game lists (Rust) | `crates/blazeserver/src/state/games.rs`, `components/game_manager.rs`, `matchmaking.rs`, `game_lists.rs` |
| Black-box checks and benchmark | `crates/blaze-harness/src/conformance.rs`, `bench.rs` (how to run: [../workflows/testing-and-rigs.md](../workflows/testing-and-rigs.md), "Blaze harness") |
| The database layer; its checks and the PostgreSQL container | `crates/blazeserver/src/db/`; `crates/blaze-harness/src/dbchecks.rs`, `pg.rs` |
| Playgroups, the menus' small components; their checks (and room lists, port alerts) | `crates/blazeserver/src/components/playgroups.rs`, `osdk.rs`; `crates/blaze-harness/src/lobby.rs` |
| Stats and leaderboards, the EASHL report path; their checks | `crates/blazeserver/src/components/stats.rs`, `eashl_stats.rs`, `state/club_games.rs`; `crates/blaze-harness/src/eashl.rs` |
| Versus results, the report grace, forfeits, the result queue folder; their checks (and log pruning) | `crates/blazeserver/src/state/results.rs`, `forfeit.rs`, `result_queue.rs`; `crates/blaze-harness/src/resultchecks.rs` |

All paths under `online/rust/` unless written out.

## 1. Inventory

### Components and commands

Read from the built server by `golden-gen` (`Inventory.cs`): the components `Program.StartCoreServer` and
`StartRedirectorServer` register, each `[BlazeCommand]` method, and whether the server implements it ("answers") or
leaves the SDK's stub, which replies `ERR_COMMAND_NOT_FOUND`. "Notifications sent" are those the server code sends
(`Notify*` helpers and `NotifyAsync` with a notification enum value). 206 of the 377 declared commands are answered (getUserSetGameListSubscription counted since the playgroups round),
46 notification types are sent. CardHouse (HUT) is registered only with a working database.

| Id | Component (class) | Answers | Notifications sent | Commands answered |
|---|---|---|---|---|
| 5 | RedirectorComponent (`RedirectorComponent`, port 42124 process) | 1 of 1 | - | getServerInstance |
| 9 | UtilComponent | 11 of 20 | - | fetchClientConfig, ping, localizeStrings, getTelemetryServer, preAuth, postAuth, userSettingsLoad, userSettingsSave, userSettingsLoadAll, filterForProfanity, setClientMetrics |
| 1 | AuthenticationComponent | 6 of 52 | - | listUserEntitlements2, getAccount, hasEntitlement, getTosInfo, logout, xboxLogin |
| 30722 | UserSessions (`UserSessionsComponent`) | 4 of 16 | UserSessionExtendedDataUpdate, UserAdded, UserSessionDisconnected, UserAuthenticated | updateHardwareFlags, lookupUser, lookupUsers, updateNetworkInfo |
| 21 | RoomsComponent (own types) | 13 of 13 | RoomViewAdded, RoomCategoryAdded, RoomAdded, RoomRemoved, RoomPopulationUpdated, RoomMemberJoined, RoomMemberLeft, RoomKick, RoomHostTransfer, RoomAttributesSet, MemberAttributesSet | selectViewUpdates, selectCategoryUpdates, joinRoom, leaveRoom, kickUser, transferRoomHost, createRoom, getViews, lookupRoomData, setRoomAttributes, checkEntryCriteria, toggleJoinedRoomNotifications, setMemberAttributes |
| 15 | MessagingComponent (own `ChatClientMessage`) | 2 of 2 | NotifyMessage | sendMessage, fetchMessages |
| 10 | CensusDataComponent | 2 of 4 | - | subscribeToCensusData, unsubscribeFromCensusData |
| 25 | AssociationListsComponent | 1 of 9 | - | getLists |
| 11 | ClubsComponent (own) | 50 of 50 | FindClubsAsyncNotification, GetMembersAsyncNotification | every Clubs command, plus 3310 `joinOrPetitionClub` (NHL 16 only) |
| 6 | PlaygroupsComponent (own) | 11 of 11 | 10 playgroup notifications | createPlaygroup ... resetPlaygroupSession |
| 7 | StatsComponent | 10 of 22 | GetStatsAsyncNotification, GetLeaderboardTreeNotification | getStatGroupList, getStatGroup, getStatsByGroup, getLeaderboardGroup, getLeaderboard, getCenteredLeaderboard, getFilteredLeaderboard, getKeyScopesMap, getStatsByGroupAsync, getLeaderboardTreeAsync |
| 4 | GameManager | 15 of 46 (getUserSetGameListSubscription answered in `ZamboniCoreServer`; golden-gen counts it since the playgroups round) | 14 (MatchmakingFailed, GameRemoved, GameSetup, PlayerJoining, PlayerJoinCompleted, PlayerRemoved, GameAttribChange, PlayerAttribChange, GameStateChange, GameSettingsChange, GameSessionUpdated, GamePlayerStateChange, GameListUpdate, AdminListChange) | createGame, advanceGameState, setGameSettings, setPlayerAttributes, joinGame, removePlayer, startMatchmaking, cancelMatchmaking, finalizeGameCreation, resetDedicatedServer, updateGameSession, updateMeshConnection, getGameListSubscription, destroyGameList |
| 28 | GameReportingComponent | 2 of 15 | ResultNotification | submitGameReport, submitOfflineGameReport |
| 12 | GameReportingLegacyComponent | 1 of 10 | ResultNotification | submitGameReport |
| 13 | LeagueComponent | 2 of 30 | - | getLeaguesByUser, getInvitations |
| 2257 | OSDKSeasonalPlayComponent (`SeasonalPlayComponent`) | 5 of 5 | - | getSeasonConfiguration, getSeasonDetails, 4 (getMySeasonDetails), 6, 9 |
| 2070 | SportsSeasonsComponent | 8 of 8 | - | reportGameResult, registerMember, deregisterMember, getSeasonConfig, getCurrentSeasonInfo, getOverallSeasonInfo, getRecentGames, getDivisionSizes |
| 2069 | SportsCupsComponent | 3 of 3 | - | getCupInfo, resetCupStatus, setActiveCupId |
| 2271 | OSDKTournamentsComponent | 1 of 1 | - | getMyTournamentDetails |
| 2250 | OsdkDynamicMessagingComponent (`NewsComponent`) | 2 of 2 | - | getMessages, getConfig |
| 2251 | OsdkWebOfferSurveyComponent (`SurveyComponent`) | 1 of 1 | - | getSurveyList |
| 2249 | OSDKSettingsComponent (ZamboniCommonComponents) | 2 of 2 | - | fetchSettings, fetchSettingsGroups |
| 2268 | OsdkOnlinePassComponent (ZamboniCommonComponents) | 1 of 1 | - | fetchGates |
| 2262 | OsdkTicker2Component (`TickerComponent`) | 3 of 3 | - | registerArgs, getMessages, updateFilters |
| 2148 | CardHouseComponent (HUT, database only) | 58 of 58 | - | login ... getUserReliabilityInfo (see inventory.json) |

`preAuth` advertises components 1, 4, 5, 7, 9, 10, 11, 12, 13, 15, 21, 25, 28, 2249, 2250, 2251, 2262, 2268, 30722; the
game also calls 2069, 2070, 2148, 2257 and 2271, which are served although not listed.

### How much of BlazeSDK is needed

From `inventory.json` `summary` (before the playgroups round, which added one request type): 473 TDF types (structs and unions) and 116 enums are reachable from the answered
commands' requests and responses, the sent notifications and the 11 TDF-id'd report types variables carry.

| Assembly | Structs | Unions | Enums | Members |
|---|---|---|---|---|
| Blaze3SDK | 298 | 5 | 77 | 1227 |
| ZamboniUltimateTeam | 108 | 0 | 29 | 503 |
| ZamboniCommonComponents | 40 | 0 | 9 | 267 |
| blazeserver (own types: Rooms, Clubs reports, chat) | 21 | 0 | 1 | 186 |

Blaze3SDK has 821 TDF types and 172 enums: **380 of them (37%) are needed**, about 9,100 lines of their source files
(BlazeSDK + ZamboniCommonComponents). Everything else in BlazeSDK needs no port:

- **Blaze2SDK and the legacy TDF codec** (`TdfLegacyEncoder/Decoder`): Blaze 3 uses the "heat1" codec only.
- **FixedSsl** (~15k lines, the Mentalis SSL3/TLS1 stack): the core server runs without a certificate (plain TCP);
  the redirector loads one only if `CertPath` exists, and the Xbox client reaches it over XLSP without SSL. If SSL on
  the redirector is ever needed again, rustls cannot speak SSLv3/TLS 1.0 (ProtoSSL); leave it out until a client needs it.
- **Client, proxy and logging parts of BlazeCommon** (`BlazeClientConnection`, `BlazeProxyComponent`,
  `PacketDisplayAttributes`, `BlazePacket.ToString`): the harness is the only client.
- The 441 unused Blaze3SDK types, the 172 unanswered commands' types, `TimeValue` (declared, never encoded:
  see Gotchas).

What *is* needed of BlazeCommon is small: the Fire frame (`FireFrame`), the dispatch (component id -> command id ->
handler, `ERR_COMPONENT_NOT_FOUND` / `ERR_COMMAND_NOT_FOUND` / `ERR_SYSTEM` replies), notifications that wait for an
in-progress reply (`IsBusyLock`), and the error code layout (system errors `0x4000` carry no component).

### Transport

- **Ports:** redirector TCP 42124 (fixed, `Program.RedirectorPort`; a separate `RedirectorOnly` process in
  production); core TCP `CoreServerPort` (16767 / 16768 for the slots) on `ListenIp`; HTTP API on `0.0.0.0:ApiServerPort`;
  ZProtocol callbacks from the provider on `0.0.0.0:CoreServerZProtocolPort` (3939 / 3941); NodeLink on
  `ListenIp:NodeLinkPort` (3940) when `ProviderLink: NodeLink`.
- **SSL:** none on the core. The redirector peeks 11 bytes: a TLS ClientHello goes to SSL (SSLv3/TLS1.0 through
  Mentalis, newer through `SslStream`), anything else is refused when a certificate is loaded (`forceSsl` true) and
  served plain without one. Production runs it without a usable certificate.
- **Redirector answer:** `ServerInstanceInfo { ADDR = ServerAddress.IpAddress {HOST, IP, PORT}, SECU = 0 }`, the
  target from `RedirectTargetFile` (port or ip:port, read per request) else this server; host = the address the
  client reached on a loopback/LAN client, else `CoreServerIp` (`NHL_TEST_CORE_HOST` overrides).
- **Framing (Fire, BlazeSDK `FireFrame`, implemented in `blaze-proto/src/frame.rs`):** a 12-byte header: payload size
  (u16 BE), component, command, error code (top half of the 32-bit code), msg type (4 bits: 0 request, 1 reply, 2
  notification, 3 error reply) and user index (4 bits), options (4 bits: 1 JUMBO_FRAME, 2 HAS_CONTEXT, 4 IMMEDIATE, 8
  JUMBO_CONTEXT) and a 20-bit message number. JUMBO_FRAME adds 2 bytes (size bits 16-31), HAS_CONTEXT 4 (or 8 with
  JUMBO_CONTEXT). A reply copies the request header (options and context included) with its type and error set.
  Notifications have msg number 0.
- **Body:** a TDF struct (below) without the struct terminator.
- **Keepalive:** no transport keepalive. The game calls `Util.ping` (preAuth config `pingPeriod 20s`,
  `connIdleTimeout 120s`); the server records `LastPingedTime` and never reads it, so a silent connection is
  only dropped when TCP closes it.
- **Notifications:** sent on the same connection; `waitUntilFree` ones wait until the reply to the request being
  handled is out (so a reply always comes before the notifications it causes). One send lock for all connections
  (see Findings).

### TDF (what `blaze-proto` implements)

Members are `tag(3 bytes: four 6-bit characters) type(1) value`, written in tag order. Types: 0 integer (a varint: first
byte 6 bits + sign 0x40 + continuation 0x80, then 7 bits per byte; bools and enums are integers; u64 values above
i64::MAX are written as their 64-bit magnitude), 1 string (length incl. NUL, UTF-8, NUL), 2 blob, 3 struct (members then
0x00), 4 list (element type, count, elements), 5 map (key type, value type, count, pairs), 6 union (active member byte,
0x7F unset; outside lists followed by a `VALU` STRUCT tag, then the member struct), 7 variable (present byte, TDF id,
the tag again, type, value, 0x00), 8 object type (2 varints), 9 object id (type + id), 10 float (f32 BE). 11
(TIMEVALUE) is never written.

**heat1:** Blaze 3 writes a list of unions, lists or maps with element type STRUCT. Only the declared element type
tells a decoder how to read it, so blaze-proto decodes with the schema (`schema.json`); unknown members decode
self-described, as BlazeSDK does. Real case: `ReplicatedGameData.HNET` (`List<NetworkAddress>`) in every
`NotifyGameSetup`.

### The other interfaces

- **HTTP API** (`Api/Api.cs`, Kestrel, no TLS, prefix `/<ApiServerIdentifier>`, default `nhl14`): `GET /status`
  (`serverVersion`, `onlineUsersCount`, `onlineUsers`, `queuedUsers`, `activeGames`); with `ObserverKey` set,
  `POST /observers` (`{"player"}` -> ticket or 400/403/404/409/429), `GET /observers`, `GET /spectatable`, all needing
  `X-Observer-Key` (constant-time compare). Used by the deploy health check, the match server and the rigs.
- **Match server** (`MatchServerUrl`, header `X-Server-Key: MatchServerKey`, plus `X-Blaze-Slot` on slots):
  `POST /api/server/presence` every 5 s when changed, else every 20 s (`{players, rooms, games, slot, draining}`; the
  answer's `outdated` list drives refusals and sign-outs); `GET /api/server/verify?xuid&ip` (RequireVerifiedPlayers, 4
  tries); `GET /api/server/name?xuid` (KnownUsers); `GET /api/players` (leaderboard, cached 30 s) and
  `/api/players/<name>` (ranked label, 2 s); `POST /api/server/results`, `/forfeit`, `/club-game` through the retry
  queue (`ResultQueue`, files in `ResultQueuePath`, `Idempotency-Key` = match UUID, Content-Length bodies);
  `POST /api/server/telemetry` (NDJSON batches every 10 s, `TelemetryUploader`).
- **Game servers:** ZProtocol v3 to the provider (`ReserveInstance`, `DestroyInstance`, `ResetAllInstances`,
  `PlayerJoining`; callbacks `PlayerLeaving` on `CoreServerZProtocolPort`), in process when
  `StartLocalGameServerProvider`, or the node link to `rinkside-node` (`NodeLink.cs`, `NodeLinkAuth.cs`: HMAC-SHA256
  framed JSON lines; [blaze.md](blaze.md) "Game server control"). The Rust node (`crates/node`) already implements both
  ends' wire formats (`zprotocol.rs`, `auth.rs`) with golden vectors shared with Blaze.
- **PostgreSQL** (`DatabaseConnectionString`; unreachable or empty = database off, and then reports, user settings,
  clubs, known users and HUT are skipped and game ids count from 1). Every connection runs `SET jit = off` (`Db::connect`): the
  long EASHL statements took 3.5 s in production with PostgreSQL's JIT compiler and 0.4 s without:
  - Blaze (`Database.cs`, `Clubs.cs`, `KnownUsers.cs`, `EashlStats.cs`, `UltimateTeamHost.cs`): sequence
    `zamboni_game_id_seq`; `games`, `reports_vs`, `reports_so`, `reports_otp`, `reports_hut` (columns created on
    demand from report fields), legacy `games_l`, `reports_l`, `so_reports_l`, `otp_reports_l`, `hut_reports_l`;
    `user_settings`; `known_users`; `clubs`, `club_members`, `club_messages`, `eashl_games`; `hut_static_files`,
    `hut_reset`. About 90 query sites.
  - HUT (`ZamboniUltimateTeam`): `hut_cards`, `hut_credit_grants`, `hut_gamer_info`, `hut_general_info`,
    `hut_name_reservations`, `hut_offer_info`, `hut_squad_info`, `hut_tournaments`, `hut_trade_info`,
    `hut_version_info`, `hut_watching`, plus the static card tables loaded from `hut/Static/*.sql` (`fcc_*`). About
    190 query sites (`HutManager`, `HutTradeManager`, `UltimateDatabase`, ...).
  The port keeps the schema as is (both implementations must run against one database during the switch).
- **Config:** `zamboni-config.yml` (PascalCase YAML, every key in [blaze.md](blaze.md) "ZamboniConfig.cs") and the
  provider's `game-server-provider-config.yml`; env `NHL_DEDICATED_OBSERVER_KEY`, `NHL_TEST_CORE_HOST`,
  `NHL_TEST_PERIOD_LENGTH`, `RINKSIDE_TEST_PROGLEVEL`, `RINKSIDE_TEST_STATS`. The Rust server reads the same file
  (serde_yaml or a small hand parser; unknown keys ignored, missing keys default) so a slot can switch binaries
  without touching its config.

## 2. What the port must not carry over

From the 2026-11-23 review (Blaze sections) and this round's probes. "C# now" is the state after the fix pass merged
on `rust-port` (6ebe813, e2d6885, bc1de45 and follow-ups).

| Finding | C# now | Port rule |
|---|---|---|
| One packet nesting 100,000 structs kills the process: BlazeSDK's decoder recurses per level, `STATUS_STACK_OVERFLOW` (0xC00000FD), before sign-in (harness probe) | **open** | bounded depth (blaze-proto `Limits.max_depth` 32) |
| A 15-byte header claiming 256 MiB (JUMBO_FRAME) makes the server allocate it before reading anything (`ProtoFireConnection.ReadPacketAsync`; up to 4 GiB; harness probe: private bytes +256 MiB) | **open** | refuse by header (`Header::parse` `max_payload`), before allocation |
| A blob/string length is allocated before reading (`new byte[len]`, `TdfStreamExtensions.ReadTdfBlob`) | open | every length and count checked against the bytes left |
| Decode errors return a half-filled request instead of failing; unknown base types silently stop decoding | open | strict errors |
| One global send lock (`ProtoFireConnection.semaphoreSlim` is static): one slow reader stalls every connection's sends | open | per-connection writer task with a bounded queue; a full queue drops the connection |
| No idle timeout (`LastPingedTime` never read) | open | drop after `connIdleTimeout` (120 s) without traffic |
| GameManager calls from connections outside the game or not signed in (review blaze-games#0) | fixed (members only; `ERR_AUTHENTICATION_REQUIRED` without sign-in; harness check) | keep, enforce roles by default |
| Legacy report attribute names pasted into SQL (blaze-data#0, critical) | fixed (e2d6885) | parameters only; column names from a fixed allow-list |
| HUT: a connection with no player acts as user 0 and skips card ownership (hut-components#0, hut-logic#0, critical) | fixed (bc1de45) | no request handled without a signed-in player, ownership in every query |
| One report decides a ranked result; reports for unknown games accepted; club ids from the report (blaze-data#1-4) | fixed in part (e2d6885) | results only from both participants' own lines (Enforce semantics by default) |
| Any number of games per player; a disconnect leaves only one (blaze-games#4) | see ledger g08a | one game per player, all memberships dropped on disconnect |
| Deferred by the fix pass (`_reviews/fix/LEDGER.md` g08a): join flags, verified sign-in binding, mesh-report forfeits, room address broadcast, room invite password bypass, any sender can message any playgroup/room, kicking an offline target throws | open | design them in, do not port the behaviour |
| `CancelMatchmakingAsync` throws when there is no search ([blaze.md](blaze.md) Gotchas) | open | answer an error |

## 3. Planned crates

All in `online/rust/crates`, one binary for both roles as today.

| Crate (package) | Role |
|---|---|
| `blaze-proto` (`rinkside-blaze-proto`) | **done**: TDF values, codec, schema, Fire frame; typed structs, unions and enum newtypes generated at build time (`build.rs`) from `fixtures/schema.json` (4.2), golden-checked; nothing generated is committed |
| `blaze-net` | accept loop (tokio), per-connection reader and bounded writer, redirector role, dispatch table (component, command) -> handler, error replies, notification ordering after replies, idle timeout, connection limits |
| `blaze-core` | sessions, players, games, matchmaking, rooms, playgroups, observers, slots/drain, presence, telemetry, results queue; the policy rules (`BlazePolicy`) |
| `blaze-db` | PostgreSQL (tokio-postgres): the same tables, parameterized queries only, the game id sequence; off when unreachable |
| `blaze-hut` | Ultimate Team (CardHouse, Online Seasons) on `blaze-db` |
| `blaze-links` | match server client (reqwest or ureq on a blocking pool), ZProtocol and node link (reuse `crates/node`'s `zprotocol.rs` / `auth.rs` code by moving them to a shared crate) |
| `blazeserver` (`rinkside-blaze`) | the binary: config (same YAML), logging (same file names under `logs/`), HTTP API (`/status`, observers). Since 4.2 it holds blaze-net, blaze-core and blaze-links as modules (`net/`, `state/`, `links/`, `components/`) until they grow into crates |
| `blaze-harness` (`rinkside-blaze-harness`) | **done this round**: the checks and the benchmark, unchanged for both implementations |

The in-process game server provider is ported (links round, section 9): rinkside-node is a library too, and the
Rust Blaze server runs its provider in process, with dedicated games on `rinkside-relay` children.

## 4. Phases

Each phase ends with `blaze-harness conformance` passing against the Rust server (and still against C#), and the
game rigs that cover it.

1. **4.1 Groundwork** (this round): inventory, blaze-proto + golden fixtures + malformed-input checks, harness +
   C# baseline.
2. **4.2 Typed protocol and transport:** generated typed structs (golden-checked like the values), `blaze-net`
   with redirector, util, authentication, user sessions; sign-in conformance passes; `bench` sign-in/idle numbers
   against the baseline.
3. **4.3 Games:** GameManager (create/join/matchmaking/state/mesh/forfeit), rooms, playgroups, messaging, slots and
   drain, presence, observers, the HTTP API, ZProtocol and node link. Harness: everything it checks now plus
   game-list subscriptions and observers with a stand-in relay (add checks first). Rigs: `online_test.ps1`,
   `otp_match.ps1`, `three_humans.ps1`, `versus_afk_queue.ps1`, slot switch.
4. **4.4 Data:** `blaze-db`, reports (both formats), results, clubs, stats/leaderboards, user settings, known
   users. The harness runs PostgreSQL in Docker (approved 2026-11-28). Done but stats/leaderboards and the
   report paths that need a game (section 7).
5. **4.5 Ultimate Team:** CardHouse, Online Seasons, static card tables. Done (section 10).
6. **4.6 Switch:** run as slot b beside C# slot a (blue/green keeps matches), final baseline on a quiet machine,
   compare (`rinkside-match-harness compare csharp.json rust.json`), retire the C# server.

## 5. How it is checked

- **Codec:** `blaze-proto-check` decodes every golden case (676 cases since the playgroups round, 674 before: each answered request/response, sent
  notification and report type, default and filled with edge values, written by BlazeSDK) to the value tree the
  generator recorded from the C# object and re-encodes the identical bytes; 8 Fire frames (request, reply, error
  reply, notification, context, 64-bit context, jumbo size, jumbo with context). Each case also goes through its
  generated type (`from_struct` then `to_struct`, identical bytes), and each default case is compared with the
  generated type's `Default` (C#'s default instance: 338 of 338). Then every prefix of every case,
  64 seeded mutations of each and 24 crafted attacks: no panic, every attack refused, peak heap at most 38x the input.
  Report: `out/blaze-proto/check.json`.
- **Server:** `rinkside-blaze-harness conformance` (227 checks + 2 probes since the results and stats rounds, about
  200 s, database off); `--db` adds 136 database and HUT checks on a throwaway PostgreSQL container (about 170 s);
  `queuecompat` drains one server's result queue folder with the other, both ways; `dbcompat` opens one server's database with the
  other, both ways (section 8).
- **Numbers:** `rinkside-blaze-harness baseline` (see [../workflows/testing-and-rigs.md](../workflows/testing-and-rigs.md)).

### C# baseline, 2026-11-28 (provisional)

`crates/blaze-harness/baselines/csharp-2026-11-28-provisional.json`: i7-8700K (6 cores / 12 threads), 48 GB, Windows
11 build 26300, .NET 8.0.33, commit ac10c37. Median of 3 runs per client count; database off, peer hosted, a ping
every 2 s for 30 s after sign-in. Other agents were building on the machine: other processes used 14-45% of the
CPU on average (the 50-client runs the most), so latency and sign-in rate are noisy. Rerun with `--final` on a quiet
machine before judging the port.

| Metric | 50 clients | 200 clients | 500 clients |
|---|---|---|---|
| Start-up (spawn to core, API, redirector answering) | 1.15 s | 1.11 s | 1.11 s |
| Idle, no clients: working set / private | 81.9 / 25.0 MB | 82.8 / 25.0 MB | 82.8 / 25.1 MB |
| Sign-ins (all at once), errors | 50, 0 | 200, 0 | 500, 0 |
| Sign-in rate | 284 /s | 600 /s | 477 /s |
| Sign-in request latency p50 / p95 / p99 | 10.0 / 66.0 / 102.5 ms | 30.4 / 121.3 / 143.7 ms | 26.9 / 114.0 / 158.3 ms |
| Ping latency p50 / p95 / p99 (idle) | 0.26 / 0.56 / 4.07 ms | 0.23 / 0.33 / 0.54 ms | 0.22 / 0.42 / 3.25 ms |
| Server CPU during the sign-in burst | 265 ms | 859 ms | 2734 ms |
| Server CPU while idling with clients | 0.4% | 0.4% | 0.7% |
| Peak working set / peak private | 98.8 / 32.1 MB | 100.1 / 33.0 MB | 106.9 / 39.0 MB |
| Server CPU, whole run | 1.78 s | 2.80 s | 5.50 s |
| Other processes' CPU, whole run (avg) | 45.1% | 13.8% | 16.9% |

CPU percentages are of the whole machine (12 logical CPUs).

## 6. Phase 4.2: typed protocol, transport, sign-in

### What is ported

- **Typed messages:** `blaze-proto/build.rs` reads `schema.json` (golden-gen now also records each integer's C#
  width, enums with their values, and whether a struct is a C# class) and writes 470 structs, 5 unions (Rust enums
  with `Unset`) and 116 enums (newtypes over the integer, named values as constants, so any value on the wire
  stays representable) into `$OUT_DIR`. Members C# can leave null (strings, blobs, lists, maps, unions,
  variables) are `Option`s. Conversion goes through `tdf::Value`, so the codec stays the one golden-checked
  implementation. `inventory.json` becomes `blaze_proto::inventory::COMMANDS`.
- **Transport** (`crates/blazeserver/src/net`): tokio; per connection a reader that handles requests one at a
  time, as BlazeSDK does, and a writer task behind a queue of 1024 frames. Notifications made with
  `waitUntilFree` while a request is in hand go out after its reply, in order; no lock is shared between
  connections. Frames over 1 MiB are refused from the header; bodies decode with depth 32 / 200,000 values;
  either closes the connection. 120 s without traffic closes it.
- **Components:** Redirector `getServerInstance` (target file, LAN/loopback host, `NHL_TEST_CORE_HOST`); Util's
  11 answered commands; Authentication's 6 (`xboxLogin` with `RequireVerifiedPlayers` through the match server's
  `/api/server/verify`, `RejectReservedNames`); UserSessions' 4 (lookups with the in-memory known users and
  `/api/server/name`); the sign-in notifications (UserAuthenticated, UserAdded, extended data); presence every
  5 s / 20 s with the outdated sign-out; `GET /<id>/status`.
- **Config:** every `ZamboniConfig.cs` key with its default (`config.rs`, a YAML subset parser).

### Harness results (2026-11-28)

`rinkside-blaze-harness conformance --blaze target/release/rinkside-blaze.exe`: 37 passed, 26 failed. Every
failure is a component not ported yet: observers API (5); GameManager (16: lobby, join, state, the three
matchmaking sections, the outdated player's createGame, and the presence, status and telemetry checks that need
a game); drain (5, the exit included). Passing for the
wrong reason, because the command is not ported: "joinGame of an unknown game: refused", "POST /observers for a
player in no game: 404", "draining: still running while a game is on". Both probes: the 256 MiB header grows
private bytes 0 MiB and closes the connection; the 100,000-deep ping is refused at depth 33 and the server lives.

C# on the same commit, re-run right after: 67 passed, 0 failed; the 256 MiB header grows private bytes 256 MiB,
the deep ping ends the process (0xC00000FD).

### Bench, C# and Rust back to back (2026-11-28, provisional)

`rinkside-blaze-harness bench` (median of 3 runs per count, database off, a ping every 2 s for 30 s), C# then
Rust on the same machine minutes apart (results `out/blaze-harness/bench-csharp`, `bench-rust-2`). Other
processes were busy, more so during the Rust 500-client runs (others' CPU 61% on average against 11% for C#),
so treat latency and rate as noisy; memory and the server's own CPU are robust.

| Metric | 50: C# / Rust | 200: C# / Rust | 500: C# / Rust |
|---|---|---|---|
| Idle, no clients: working set / private (MB) | 81.9 / 25.0 vs **6.9 / 1.7** | 82.0 / 25.1 vs **6.9 / 1.7** | 81.8 / 24.8 vs **6.8 / 1.7** |
| Sign-ins, errors | 50, 0 / 50, 0 | 200, 0 / 200, 0 | 500, 0 / 500, 0 |
| Sign-in rate (/s) | 318 / **2662** | 675 / **3850** | 487 / **835** |
| Sign-in request p50 / p95 / p99 (ms) | 8.8 / 50.4 / 82.4 vs **0.65 / 4.9 / 5.4** | 24.7 / 113.9 / 131.1 vs **2.0 / 18.4 / 32.3** | 26.1 / 69.2 / 134.3 vs **2.0 / 31.3 / 50.9** |
| Ping p50 / p95 / p99 (ms) | 0.22 / 0.33 / 0.39 vs 0.19 / 0.24 / 0.28 | 0.19 / 0.32 / 0.42 vs 0.14 / 0.21 / 0.24 | 0.20 / 0.37 / 0.79 vs 0.18 / 0.25 / 0.37 |
| Server CPU, sign-in burst (ms) | 328 / 125 | 828 / ~0 (below the sampler's 15 ms tick) | 2343 / 375 |
| Server CPU, 30 s idle with clients (ms) | 890 / 109 | 1343 / 343 | 2640 / 875 |
| Peak working set / private (MB) | 98.6 / 31.9 vs **9.6 / 3.5** | 99.6 / 32.4 vs **11.6 / 5.4** | 106.5 / 39.3 vs **15.2 / 9.1** |
| Server CPU, whole run (ms) | 1500 / 203 | 2578 / 625 | 5281 / 1406 |

Start-up reads 0.60 s (C#) and 0.54 s (Rust), but that is the harness's own polling; neither is the bottleneck.
The 500-client rate on both is held down by Windows' accept backlog (200 for SOMAXCONN, what C#'s `Listen(-1)`
gets too): connects past it are refused and retried after 500 ms. The first Rust run used Rust's default
backlog of 128 and signed 200 clients in at 381/s; `net::bind` now asks for SOMAXCONN (that run is
`bench-rust`).

### Deviations from C#, and why

| Rust | C# | Why |
|---|---|---|
| Redirector always plain TCP; a `CertPath` that exists is logged and ignored | forces SSL when the certificate loads | production runs without one; rustls has no SSLv3/TLS 1.0 |
| Frame header over 1 MiB: connection closed | allocates up to 4 GiB | the crash probe; game requests are a few KB |
| Body the codec refuses, or a member of the wrong wire type: connection closed | no reply, connection kept (or the process dies on deep nesting) | strict errors at the trust boundary |
| 120 s idle: closed | never | review finding |
| Before sign-in only components 1, 5, 9, 30722 answer; the rest (SDK stubs there too) answer ERR_AUTHENTICATION_REQUIRED | per handler; stubs answer ERR_COMMAND_NOT_FOUND | the fix pass's rule, applied to every game component |
| `getAccount`, `userSettingsLoad` without sign-in: ERR_AUTHENTICATION_REQUIRED | null dereference, ERR_SYSTEM | same rule |
| A command C# answers that is not ported: ERR_COMMAND_NOT_FOUND, logged once | answered | phases 4.3-4.5 |
| '@' name with `ObserverKey` set: refused at once | waits up to 10 s for a relay hello | observers are not ported, no ticket can exist |
| Config: unknown keys warned and ignored; no file: defaults, none written; YAML subset only | YamlDotNet throws on unknown keys; writes a default file | plan; a slot switches binaries without touching its config |
| Sorted maps (preAuth, fetchClientConfig, localizeStrings) in ordinal order | `SortedDictionary` default comparer (culture; ordinal under invariant globalization, as the harness runs it) | culture order differs by host; the game is not known to read map order (unverified) |
| A union member id the schema does not know reads as unset | skipped the same way | parity |
| A listener that cannot bind ends the process | logged, the rest runs | a half-started server is worse than none |
| Logs are not pruned after 14 days; no console command listener | NLog `maxArchiveFiles: 13`; `help` / `status` | not needed yet |
| Database off always: no user settings, clubs, known_users table | off only when unreachable | done in phase 4.4 |
| Presence: every player "In menus", `rooms` and `games` empty | from rooms, searches and games | phase 4.3 (done, section 7) |

### Gaps and what is unverified

- No game has signed in to it (rule: no game launches this round); the harness's synthetic sign-in is the
  only client. Real XNADDRs, 64-bit context frames and the game's own pings are untested.
- The SSL redirector, `CoreServerIp: auto` (the public address lookup), `RedirectorOnly`, and a
  `zamboni-config.yml` from a real slot (`Config:` and `TickerMessages:` blocks) have not been run.
- Behaviour under a slow reader (queue full, drop) is by construction, not measured.
- Database checks: done in phase 4.4 (section 7).

### Phase 4.3, first steps (done or moved on: section 7)

1. Raise the Windows accept backlog past 200 (SOMAXCONN_HINT through socket2) and re-bench 500 clients.
2. GameManager on the typed messages: create/join/state/remove and matchmaking, with roles enforced, one game per
   player and the outdated / drain refusals; that turns 16 of the 26 failing checks.
3. Drain (`DrainFile`, exit 0 when empty) and the observers API with the harness's stand-in relay, then rooms,
   playgroups, messaging, ZProtocol and the node link.

## 7. Phase 4.3: games

### What is ported

- **Accept backlog:** `net::bind` builds the listener through socket2 with SOMAXCONN_HINT(4096) on Windows (a backlog
  of -4096; Windows' SOMAXCONN is 200, which C#'s `Listen(-1)` still gets).
- **GameManager** (`state/games.rs`, `components/game_manager.rs`, `matchmaking.rs`, `game_lists.rs`): createGame,
  resetDedicatedServer, joinGame (by id, by inviter, by Xbox session, the `RSWP` website watch id), advanceGameState,
  setGameSettings, setPlayerAttributes (rank labels kept, a client's dropped), updateGameSession,
  finalizeGameCreation, updateMeshConnection, removePlayer, startMatchmaking / cancelMatchmaking with the 5 s queue
  (open lobbies first, then pairs agreeing on mode, roster, club rules and practice club; club games of two clubs; a
  practice takes every searcher of its club, one alone too, unlike C#), getGameListSubscription / destroyGameList with the 100 ms lobby pass.
  BlazePolicy's roles as the fix pass left them: a call about a game from outside it is refused, a member who is not
  host or admin is refused only with `EnforceGameManagerRoles` (default off), else logged (`gm-auth ...`). The
  outdated-player and drain refusals (`GAMEMANAGER_ERR_GAME_PROTOCOL_VERSION_MISMATCH`), the team select split and its
  refused quick re-search, admin hand-over, the in-game join log lines, `RefuseInGameJoins`, rule values for
  "abstain", `NHL_TEST_PERIOD_LENGTH`, GM Connected league rules and the lobby drop-in Ranked flag. Notifications in
  C#'s order, with C#'s waitUntilFree choice for each (NotifyGameSetup, PlayerJoining, GameStateChange,
  MatchmakingFailed and GameListUpdate wait for the reply; the session's game list update does not).
- **One lock** (`Server::gm`) holds every game, search and list; nothing under it waits (a frame is only queued).
- **Presence:** each player's status (In menus, Queue: ..., Lobby: ..., Playing ...), the games, the rooms; an
  outdated player in a match is not signed out until it ends. `GET /status` counts searches and games.
- **Telemetry** (`state/telemetry.rs`): the server's game events (topology, join, roster_order, leave, end) as NDJSON
  every 10 s, at most 20,000 queued, dropped while the match server cannot be reached.
- **Forfeits** (`state/forfeit.rs`): a Versus player leaving a match in play is decided after 30 s (no forfeit when
  the opponent's session ended too) and posted to `/api/server/forfeit` with the match UUID as Idempotency-Key,
  retried 2 s doubling to 5 min.
- **Ranked labels** (`state/ranked.rs`): `/api/players/<name>` for a ranked game's players, as RankedPlayerDisplay.
- **Drain** (`state/drain.rs`): the drain file checked every second; no new games, waiting searches ended, exit 0
  once no game and no result post is left, or after `DrainMaxMinutes`; removing the file stops it. `RedirectorOnly`
  never drains (as C#).
- **Observer routes** (`api.rs`): with `ObserverKey`, `POST /observers` (403 without the key, 400 for a body without
  a `player` string), `GET /observers`, `GET /spectatable`.
- **Rooms** (`components/rooms.rs`): the view, the Team Play Lobby, players' rooms (create, join with a password,
  leave, kick with a ban, host transfer, room and member attributes, lookups), populations every 5 s, members' games
  in their session data, the website's room list in presence.
- **Messaging** (`components/messaging.rs`): chat to the game's players, a room, or users (club alerts); the 400 ms /
  200 character limits, the echo flag, the club room's control lines logged.

### Harness results (2026-11-28)

New checks, written first against C#: the rest of a lobby's life (game lists, the reply before NotifyGameSetup,
settings refused from outside, rank labels, mesh CONNECTED, chat, removePlayer of an unknown game, a host leaving,
cancelMatchmaking, queued users), rooms (12 checks), and a search ended by draining. A stale drain file in the output
folder used to end the server at start; the harness removes it first.

`rinkside-blaze-harness conformance` (96 checks): Rust 96 passed, 0 failed; C# on the same harness right before,
96 passed, 0 failed. All 26 checks that failed on Rust after 4.2 pass, and the three that passed for the wrong reason
now pass for the right one (joinGame of an unknown game is refused by GameManager, the observer 404 comes from the
observer route, the drained server stays up because its game is on). Probes unchanged: the 256 MiB header grows
Rust's private bytes 0 MiB (C# 256 MiB), the 100,000-deep ping is refused (C# dies, 0xC00000FD).

### Bench, C# and Rust back to back (2026-11-28, provisional)

`rinkside-blaze-harness bench` (median of 3 runs per count, database off, peer hosted), C# then Rust, sign-in with
30 s idle, then `--games` with 10 s idle. Another agent was benchmarking on the machine at the same time: others' CPU
averaged 8-34% per run (C# 200-client sign-in runs the most, 34%). Memory, the server's own CPU and errors are
robust; rates and latencies are noisy.

Sign-in (`bench`):

| Metric | 50: C# / Rust | 200: C# / Rust | 500: C# / Rust |
|---|---|---|---|
| Idle, no clients: working set / private (MB) | 81.9 / 25.0 vs **7.0 / 1.7** | 82.8 / 25.1 vs **7.0 / 1.7** | 82.8 / 25.0 vs **7.0 / 1.7** |
| Sign-ins, errors | 50, 0 / 50, 0 | 200, 0 / 200, 0 | 500, 0 / 500, 0 |
| Sign-in rate (/s) | 340 / **2368** | 512 / **3525** | 473 / **3404** |
| Sign-in request p50 / p99 (ms) | 8.5 / 81.7 vs **0.7 / 6.9** | 33.2 / 163.0 vs **1.1 / 25.6** | 29.3 / 145.1 vs **1.8 / 85.3** |
| Ping p99 (ms) | 0.46 / 0.25 | 0.51 / 0.25 | 0.53 / 0.27 |
| Server CPU, sign-in burst (ms) | 250 / 15 | 1359 / ~0 (below the sampler's tick) | 2484 / 343 |
| Server CPU, 30 s idle with clients (ms) | 953 / 31 | 1703 / 125 | 2328 / 578 |
| Peak working set / private (MB) | 98.5 / 31.7 vs **9.9 / 3.5** | 100.0 / 33.0 vs **11.7 / 5.4** | 106.7 / 38.8 vs **15.4 / 9.2** |
| Server CPU, whole run (ms) | 1593 / 46 | 3109 / 328 | 5078 / 1343 |

The accept backlog: Rust's 500-client rate went from 835/s (4.2, backlog 200) to 3404/s; C#, still at 200, stays near
470/s at 500 because connects past the backlog are refused and retried after 500 ms.

Games (`bench --games`: pairs create, join and start a lobby, leave it, then every client searches for a Versus match
at once):

| Metric | 50: C# / Rust | 200: C# / Rust | 500: C# / Rust |
|---|---|---|---|
| Clients through the workload, errors | 46, 4 / **50, 0** | 192, 8 / **200, 0** | 490, 10 / **500, 0** |
| createGame p99 (ms) | 97.3 / 1.8 | 118.7 / 10.6 | 213.1 / 24.4 |
| joinGame p50 / p99 (ms) | 12.6 / 17.4 vs 1.0 / 2.0 | 40.4 / 46.1 vs 5.6 / 11.0 | 92.5 / 169.8 vs 20.3 / 38.8 |
| Search to its game, p50 (ms; the 5 s tick and the 1 s guest delay) | 1990 / 2429 | 2101 / 2367 | 1092 / 2231 |
| Phase length (s) | 30.1 / 2.5 | 30.1 / 2.4 | 30.2 / 2.3 |
| Server CPU in the phase (ms) | 1546 / ~0 | 3000 / 62 | 4953 / 140 |
| Peak private in the phase (MB) | 34.4 / 3.9 | 39.7 / 6.7 | 53.2 / 12.3 |
| Server CPU, whole run (ms) | 2546 / 140 | 5093 / 515 | 9046 / 1093 |

C#'s phase runs 30 s because some pairs never finish (the workload's wait): their joinGame answers
`GAMEMANAGER_ERR_GAME_FULL` on a game holding only its host. The C# log names the same game id for two joins: C#'s
database-off game id counter (`Database.fallbackGameIdCounter++`) is not atomic, so two createGames at once can get one
id and the second game is lost (`ServerManager.AddServerGame` keeps the first). Production runs with the database
(the sequence), so this is a test-setup-only C# bug, reported, not fixed (C# unchanged this round). The search-to-game
time is the tick's phase, not the server's speed. C#'s whole-run CPU includes that 30 s.

Raw results: `out/blaze-harness/r43-bench/{signin,games}-{csharp,rust}/bench.json` in the worktree that ran them (not
committed).

### Deviations from C#, and why

| Rust | C# | Why |
|---|---|---|
| No game server link: a relayed or dedicated game is peer hosted at once (its data says what was asked for) | asks the provider over ZProtocol or the node link, peer hosted when it gives no instance | ZProtocol and the node link are next round |
| No game takes observers: every mint is 404, both lists `{}`, no in-game spectating (C8), no RSLIVE marks | only games on a relay with an input stream take them | follows from the line above |
| A player is in one game: joining any game leaves the other (also a matchmade one, a group's follow-in) | create and join left the old games; a matchmade join did not | port rule (review blaze-games#4) |
| A mesh report or removePlayer removes only a member of that game | removed any signed-in player with that id from the game (or threw for one offline) | review: any sender could make a game broadcast a removal; kicking an offline target |
| The session's game list goes to the game's other members and the player's room without the player's address | with it | review's room address broadcast |
| A room member's session data (MemberJoined) has no address | with it | same |
| A room invite does not bypass the room's password | `isUserInvited` alone let a player in | review's room invite password bypass |
| joinGame of a game the player is already in: NotifyGameSetup again, nothing changes | re-adds with a new roster entry | edge case, a double entry helps nobody |
| Rosters, game lists and the queue are in join order | ConcurrentDictionary hash order | C#'s order is unspecified |
| Forfeit posts are retried in memory (`ResultQueuePath` unused); no report can start or cancel one | kept in the queue folder; reports and server failures change the decision | 4.4 posts Versus results from reports through the same path (section 8); the queue folder and report-started forfeits are not ported; server failures come with the link |
| Vote kick lines ('vkck') are swallowed | VoteKick | it needs relays; next round |
| Chat cut at 200 characters | 200 UTF-16 units | parity for the game's text |
| Telemetry lines' keys in sorted order | insertion order | serde_json; the match server reads them by name |
| Playgroup targets (chat, companions) reach nobody; getUserSetGameListSubscription answers ERR_COMMAND_NOT_FOUND | playgroups; a lobby room's game list | not ported yet (the request type is not in the schema either) |
| Club games' players in presence are not grouped by club | grouped with two database reads | database off |

### Gaps and what is unverified

- No game has used it: the harness's synthetic clients are the only ones. The 50 ms room and 50 ms list delays, the
  1 s host-to-guest delay and every notification order are C#'s as read from the source and as the harness sees them,
  not checked against the game.
- Never run: relayed or dedicated games (no link), observers with a ticket, the in-game spectate join, vote kick,
  `DrainMaxMinutes` expiry, the telemetry drop path, forfeits that retry, ranked labels with a real rating.
- Admin hand-over and the dedicated game's end rules are ported but unreachable until games can be dedicated.

### Phase 4.4/4.5 and the next round

1. ZProtocol (`ReserveInstance`, `PlayerJoining`, `DestroyInstance`, `ResetAllInstances`, the `PlayerLeaving`
   callback) and the node link (reuse `crates/node`'s `zprotocol.rs` / `auth.rs`), then observers for real (tickets,
   relay hellos, `@` sign-ins, the replay of a mid-match join, C8 spectating, RSWCH counts) with a stand-in relay in the
   harness, vote kick.
2. Playgroups (EASHL's club lobby: companions in matchmaking, chat to a playgroup), user-set game lists for rooms
   (needs its request type in the schema).
3. With 4.4 (section 8, done but the queue folder and clubs in presence): reports, results.

## 8. Phase 4.4: the database

### What is ported

- **`crates/blazeserver/src/db/`** on tokio-postgres (why, and the query style: the crate README): the connection
  from `DatabaseConnectionString` in Npgsql's format (Host/Server, Port, Username/User Id, Password, Database,
  Timeout); off when empty or unreachable, a slot waits up to 60 s and exits, as C#. The C# DDL statement for
  statement, in C#'s order (`Database.cs`, `Clubs.cs`, `KnownUsers.cs`), all `IF NOT EXISTS`. Connections
  open and close with the load (`Db::client`, blaze.md). Game ids from the shared sequence when the database is on (`games::new_game_id`: createGame,
  resetDedicatedServer, matchmaking), else counted per process as before.
- **User settings** (`userSettingsSave`, `userSettingsLoad`, `userSettingsLoadAll`; FirstTimeFlag not stored, the
  pro level 17 only when nothing is stored).
- **Known users**: every sign-in stored off the login path; a lookup of an offline id reads known_users before
  the match server, as C#.
- **Clubs**: every command of component 11 (50 plus 3310 `joinOrPetitionClub`) with C#'s checks and error codes;
  the session's club (UserSessionExtendedData.ULST) at sign-in, create, join, leave, accept, disband, sent to every
  signed-in player; a new name onto the member and message rows at sign-in. Club settings are stored as C#'s JSON
  of `ClubSettings` (field names and widths from `schema.json`, `db/fields.rs`).
- **Reports, the database side**: `submitGameReport` (28/1) and the legacy one (12/1) to games / reports_* and
  games_l / *_l with C#'s column rules (`CollectColumns`: members by tag, variables and nested structs flattened,
  map entries by key, ulong as NUMERIC(20,0), other integers BIGINT, bool BOOLEAN, enums skipped; a player's own
  line kept against other copies; Enforce keeps only the reporter's line), the result notification to the reporter,
  `submitOfflineGameReport` (28/2). The column allow-list is the fix pass's (`[a-z0-9_]{1,63}` lower-cased, `ctid`
  -> `ct_id`, quoted, at most 1000 a table); nothing else of a report reaches SQL text.
- **Who may report and the Versus result** (`state/results.rs`, after merging 4.3): every player who joined a game is
  its participant for an hour after it was last seen (ReportTrust's rosters, noted in `games::add`); Log and Enforce
  drop a report of an unknown game and (Enforce) one from a non-participant. A finished Versus game's result goes to
  `/api/server/results` once both players' own lines are in (names as they signed in; disagreeing copies void it; a
  report naming a quitter leaves it to the forfeit), through 4.3's `forfeit::post_result`: that is the one path that
  posts results and forfeits (retried in memory then; the queue folder since the results round, section 12).
- **Not ported from the report path:** (the 30 s grace, a report starting or cancelling a forfeit and server-failure
  voiding came in the results round, section 12; the EASHL game note, club records and club-game posts in the stats
  round, section 13) HUT season scores, telemetry's report event.
- **Not started:** stats and leaderboards (`StatsComponent`, `EashlStats.cs`), `SportsSeasonsComponent`, HUT (4.5).

### Harness (2026-11-28)

`conformance --db` adds 45 checks on a `postgres:16-alpine` container (`crates/blaze-harness/src/pg.rs`,
`dbchecks.rs`): settings and known users across a restart, clubs (create, a taken name, join, members, membership,
find, leave, a member kept, settings JSON, the club in the session at sign-in after a restart, getClubs after it),
reports with `GameReportTrust: Off` (games row, reports_vs lines with the own-line rule, reports_otp with a game id
past i64, legacy games_l / reports_l typed columns, the allow-list: attribute and map keys holding SQL make no
column and drop nothing), a real Versus match's two reports to reports_vs plus the result post, an OTP lobby's
reports to reports_otp, and HUT (login, no club, gamerSetInfo, the starter pack, its cards in hut_cards, a second
starter refused). `dbcompat --blaze A --blaze2 B` compares the schema each makes on an empty database, then runs
the write checks with one server and the read checks with the other, both ways, and checks the reader left the
schema unchanged.

After merging 4.3 (96 checks database off), on the merged commit:

| Run | C# (r44 build, C# unchanged) | Rust |
|---|---|---|
| `conformance` (database off) | 96 passed, 0 failed | 96 passed, 0 failed |
| `conformance --db` | 141 passed, 0 failed | 133 passed, 6 failed: HUT only (CardHouse is phase 4.5; the section stops at its first query, so 6 not 8) |
| `dbcompat` C# <-> Rust | 68 passed, 0 failed: the same schema from both on an empty database; a C# database read and written by Rust and the reverse; neither server changes the other's schema | |

Before the merge (4.2 + 4.4 only) Rust passed 70 of 104 with the database: every database check that needs no
game (33 of 33); the Versus and OTP report sections waited on 4.3. Probes as before (Rust: 0 MiB growth, deep ping
refused; C#: +256 MiB, and the deep ping killed it in 3 of 4 runs, once it survived). Results:
`out/blaze-harness/r44-merged/` (`conf-{cs,rs}-{db,nodb}`, `dbcompat`), earlier `conf-{cs,rs}-db-1`, `dbcompat-1`.

### HUT (phase 4.5): what the database layer must host

- Tables (`UltimateDatabase.cs`, `UltimateTeamHost.cs`): `hut_cards` (27 query sites; `attributes smallint[]`),
  `hut_trade_info` (20), `hut_offer_info` (19), `hut_squad_info` (14), `hut_version_info` (11), `hut_gamer_info`,
  `hut_general_info` (7 each; `stats` an int array), `hut_name_reservations`, `hut_watching` (6), `hut_tournaments`
  (4), `hut_credit_grants` (3), `hut_reset`, `hut_static_files`, the indexes `hut_squad_info_user`,
  `hut_cards_user_deck_sub`, `hut_trade_info_state`, `hut_offer_info_trade`; the static card tables `fcc_playercards`,
  `fcc_kitcards`, `fcc_leagues`, `fcc_badges`, `fcc_trainingcards`, `fcc_healingcards`, `fcc_contractcards`,
  `fcc_kituniforms`, `fcc_stadium`, `fcc_headcoachcards`, loaded from `hut/Static/*.sql` pg_dump files by COPY
  (`BeginTextImport`) in a transaction per file, keyed by its SHA-256 in hut_static_files. Plus user_settings key
  `HutSeason` (SportsSeasonsComponent) and `reports_hut` / `hut_reports_l`.
- About 150 command sites (HutManager 63, HutTradeManager 53, UltimateDatabase 27, the rest in HutCardFactory,
  HutHelper, HutPackFactory, HutTournamentManager): transactions for pack opening, `HardDelete` and every auction
  change, an advisory lock (`pg_advisory_xact_lock(2148)`) for the clubs reset, `ORDER BY random()` rolls.
- What the layer lacks for it: transactions (one `Client` cannot run one while other queries pipeline on it: HUT needs
  a second connection or a small pool), array parameters and results (`smallint[]`), `COPY FROM STDIN`
  (tokio-postgres `copy_in`). SQL text built from server data, not client data, in HUT: `HutPackFactory.BuildQuery`
  (pack filters from `packs.yml`, numbers only) and `HutManager` line 1221 (`DELETE FROM {table}`, a fixed list).
- The C# start-up fails on an empty database (blaze.md Gotchas): `ResetClubs` must not query hut_gamer_info before
  it exists. Done in phase 4.5 (section 10).

### Deviations from C#, and why

| Rust | C# | Why |
|---|---|---|
| A report the database refuses is logged; the reporter still gets its result notification | ERR_SYSTEM, no notification | the game handles ERR_SYSTEM on a report badly (live 2026-10-31); the report is lost either way |
| `userSettingsSave` with no key or no value: ERR_SYSTEM before the database | NullReferenceException / a NOT NULL violation: ERR_SYSTEM | same answer, no exception |
| Member metadata JSON written by serde_json (non-ASCII and `<>&'` as UTF-8, not `\uXXXX`) | System.Text.Json's default escaping | same JSON value; each reads the other's (dbcompat) |
| Report member order within one row: schema (tag) order | reflection (declaration) order | only matters for two keys of one column in one report; none of the report types has one |
| A legacy value like `Infinity` or `1,5` is TEXT | `double.TryParse` (invariant) accepts `Infinity` | rare, and only the type of a new column |
| `RedirectorOnly` opens no database | opens it | the redirector uses none |
| Up to 16 shared database connections, pipelined, and 24 for transactions, opened as needed and closed after 60 s idle (16 taken in turn and never closed before 2026-12-26); every statement prepared once per connection | Npgsql's pool (up to 100), a connection per call; every statement parsed and planned on each call | see the crate README, the bench below and rust-port-benchmarks.md (HUT) |

### Bench, database on (2026-11-28)

`rinkside-blaze-harness baseline --db` (median of 3 runs per count; a `postgres:16-alpine` container emptied before
each run and seeded with 50 clubs; sign-in, then each client `userSettingsSave`, `userSettingsLoad` and
`findClubs` (50 clubs), then 30 s idle with a ping every 2 s). C# first, Rust right after; other agents were running
benches and builds (others' CPU 9-48% per run), so latencies and rates are noisy; memory and the server's own CPU
are robust. C# was run twice: the first run (`bench-csharp-db`) is the table; the second (`bench2-csharp-db`, on the
merged commit) was far noisier at 200 clients (21 sign-ins/s, p99 in seconds) and is kept as
`baselines/csharp-db-run2-...`. Rust: `bench2-rust-db` (eight connections, merged commit); the first Rust run
used one pipelined connection (`baselines/rust-db-1conn-...`) and was 2-3x slower than C# on settings and club lists
at 200 and 500 clients, which is why the layer has eight.

| Metric | 50: C# / Rust | 200: C# / Rust | 500: C# / Rust |
|---|---|---|---|
| Idle, no clients: working set / private (MB) | 86.9 / 25.7 vs **7.8 / 2.1** | 86.8 / 25.5 vs **7.8 / 2.1** | 87.0 / 25.8 vs **7.8 / 2.1** |
| Sign-ins, errors | 50, 0 / 50, 0 | 200, 0 / 200, 0 | 500, 0 / 500, 0 |
| Sign-in rate (/s) | 125 / **595** | 176 / **730** | 175 / **1055** |
| Sign-in request p50 / p99 (ms) | 15.7 / 131 vs **0.3 / 53** | 61.9 / 362 vs **0.3 / 116** | 126 / 411 vs **0.4 / 174** |
| userSettingsSave p50 / p99 (ms) | 20.1 / 255 vs **17.0 / 49** | 73.2 / 432 vs **59.4 / 133** | 185 / 414 vs **112 / 195** |
| userSettingsLoad p50 / p99 (ms) | 25.4 / 162 vs **5.7 / 43** | 87.3 / 421 vs **53.3 / 127** | 209 / 412 vs **105 / 188** |
| findClubs (50 clubs) p50 / p99 (ms) | 54.5 / 150 vs **14.0 / 45** | 128 / 326 vs **65.0 / 154** | 225 / 524 vs **185 / 322** |
| Ping p99 (ms) | 0.50 / 0.28 | 32.2 / 0.23 | 207 / 0.25 |
| Server CPU, sign-in burst (ms) | 1015 / 156 | 5062 / 93 | 12187 / 812 |
| Server CPU, 30 s idle with clients (ms) | 1984 / 78 | 2718 / 406 | 3718 / 1125 |
| Peak working set / private (MB) | 116.2 / 44.7 vs **14.5 / 7.7** | 131.0 / 60.9 vs **19.9 / 13.1** | 137.0 / 63.1 vs **30.7 / 24.0** |
| Server CPU, whole run (ms) | 3671 / 296 | 8593 / 1078 | 17843 / 2343 |

The database costs C# most of its sign-in rate (database off, same session: 345 / 652 / 469 per second; Rust off:
2973 / 4100 / 480, the 500-client Rust run before the 4.3 backlog fix was merged) and 4-5x its burst CPU. Rust's sign-in
p50 stays under a millisecond because most sign-in steps touch no database; its p99 is the `userSettingsLoadAll` and
the club lookup at login waiting on PostgreSQL, which is also on this machine. Database-off numbers this round:
`baselines/csharp-dboff-...`, `rust-dboff-...`.

### What is unverified

- No game has used it: the harness is the only client. Real clubs made by the game (its settings, tags, metadata),
  and a production database's data (old rows, columns added by years of reports), have not been opened by Rust;
  only the schema of a fresh one has been compared.
- The slot wait (30 tries) and the exit when PostgreSQL never comes, and reconnecting after the connection drops
  mid-run, are by construction, not tested.
- No limit on the number of settings keys a player stores (C# has none either).
- The Versus result path is checked once (two clean reports); disputes, quit flags and ranked games are not.

## 9. The game server links (links round)

This replaces the section 7 rows "No game server link", "No game takes observers" and "Vote kick lines are
swallowed".

### What is ported

- **rinkside-node as a library** (`crates/node/src/lib.rs`; the binary is unchanged): Blaze uses its `zprotocol.rs`
  (ZProtocol v3 frames, golden-tested against ZProtocol.cs) and `auth.rs` (the node link's MACs, golden vectors shared
  with the C# side), so both ends of each link are one implementation. `log::set_sink` sends its lines to Blaze's log.
- **ZProtocol** (`links/gameserver.rs`): Reserve, PlayerJoining, Destroy, ResetAll (at start, for TargetProtocol) to
  the provider of the creator's ping site, the loopback rule for a provider on this machine (Blaze's own address or the
  address its relays are given; C# maps only the address it looks up, so with a hand-set CoreServerIp and PublicIp
  auto, as the rigs run, the Rust port failed every join on a machine without NAT hairpin until 2026-11-29: harness
  check "provider address", which C# fails for a PublicIp set by hand that the machine cannot reach), and the PlayerLeaving
  callback on CoreServerZProtocolPort (providers' addresses only). A relayed game's host address and every roster
  entry name its relay; a dedicated game gets the XLSP address, admins [123, creator], topology host 123, PRE_GAME
  and RSREL. No instance: peer hosted, as C#.
- **The provider in Blaze's process** (StartLocalGameServerProvider): `game-server-provider-config.yml` read as C#
  reads it, rinkside-node's provider listening on its ZProtocolPort (MatchmakingServers allowed), relayed games on its
  H2H relay thread, dedicated games on `rinkside-relay --managed` children with NHL_DEDICATED_OBSERVER_KEY set to
  Blaze's key. Its events (play started, observer hellos, abnormal ends) come straight to Blaze; PlayerLeaving comes
  over the ZProtocol callback, as in C#. A draining server waits for its relays.
- **The node link** (`links/nodelink.rs`, C# NodeLink.cs): NodeKeysFile, challenge / hello / welcome with the kept
  games, heartbeats, placement (ping site, then the emptiest; full and draining nodes skipped), reserve with destroy
  on no answer, join, destroy, reset, revoke, kick, a node lost 5 s after its last frame failing its games, a reconnect
  without a game failing it.
- **Server failures**: an abnormal relay end or a lost node voids the match: its forfeit is not posted.
- **Observers** (`state/observers.rs`): tickets (6 h, the relay's HMAC token), POST `/observers` with 403/404/409/429,
  `GET /observers`, `GET /spectatable`; relay hellos; '@' sign-ins waiting up to 10 s for the hello and taken once,
  only from that address; the observer's join in the last slot (or 12 with ObserverAliasSlot) with `_GI` 1, set up as
  the lobby was with RSGO, then on its CONNECTED the replay of the state changes and joins and leaves since; observer
  calls answered and dropped, its chat to itself only, its leave told to itself, its relay stream revoked; RSWCH at
  most once a second; in-game spectating (C8) by joining a spectatable match (RSOBS, RSREL, RSDLY, RSMODE in its own
  setup), RSLIVE / RSMODE / RSWCH in game lists; observer slots kept from players; play time from the relay's puck drop.
- **Vote kick** (`components/vote_kick.rs`, C# VoteKick.cs): start, ballots, the 30 s vote, the 60 s starter cooldown,
  refusals, the relay's kick (the provider here or over the node link) and the 3 s fallback removal.

### Harness (2026-11-28)

New: `crates/blaze-harness/src/gameservers.rs` (also alone: `rinkside-blaze-harness gameservers`), 55 checks on two
servers side by side, one with the provider in process (C#: ZamboniDedicated in process; Rust: rinkside-relay
children) and one with a real `rinkside-node` (with `rinkside-relay`) over the node link: a relayed game's relay in
the game data and roster, UDP forwarded between the two announced players, a third refused (GAME_FULL, rolled back),
the relay stopping with its game; the dedicated game's data, its relay up, players without addresses; vote kick
(refused outside Team Play, the vote, the pass, the target out, the node told); the observer mint, relay hello,
'@' sign-in, join with the replay, RSWCH, `/observers`, leaving, a used ticket and one without a hello refused;
spectating (RSLIVE in a game list, `/spectatable`, the spectator's setup and watchers); a node with a wrong key
refused, a lost node's game a server failure. Written and passed against C# first (56 of 56 with the decode check).

Results, same commit, database off: C# 151 passed, 0 failed; Rust 151 passed, 0 failed (96 older checks + 55).
With `--db` (postgres:16-alpine, local image): C# 196 passed, 0 failed; Rust 188 passed, 6 failed, the 6 HUT checks
(HUT is phase 4.5, another agent's).

### Bench

`rinkside-blaze-harness bench --relayed --idle-secs 10 --runs 2` (new: the `--games` workload with ZamboniTopology
Relayed and the provider in the server's process, so every game gets an H2H relay over ZProtocol and every join is
announced to it), C# then Rust back to back, database off, medians of 2 runs. Other processes used 15-46% of the CPU
during the games phases (provisional; memory, the server's CPU and errors are the robust numbers). Raw results:
`out/blaze-harness/relayed-{cs,rs}/bench.json` in the worktree that ran them (not committed).

| Metric | 50: C# / Rust | 200: C# / Rust | 500: C# / Rust |
|---|---|---|---|
| Clients through the workload, errors | 44, 8 / **50, 0** | 188, 22 / **200, 0** | 200, 336 / **500, 0** |
| createGame p50 / p99 (ms; includes the relay's reserve) | 429 / 443 vs **7.7 / 9.2** | 8261 / 8461 vs **36 / 49** | 29726 / 29984 vs **121 / 538** |
| joinGame p50 / p99 (ms; includes PlayerJoining) | 25.8 / 33.8 vs **4.0 / 6.2** | 43.0 / 70.9 vs **19.8 / 28.8** | 118 / 175 vs **45 / 81** |
| Search to its game, p50 (ms; the 5 s tick) | 2115 / 2448 | 3902 / 2359 | 1980 / 2130 |
| Phase length (s) | 30.5 / 2.5 | 38.5 / 2.5 | 59.9 / 3.4 |
| Server CPU in the phase (ms) | 3250 / 140 | 6125 / 750 | 9500 / 2609 |
| Peak private / working set in the phase (MB) | 50.5 / 125.5 vs **8.6 / 14.8** | 97.3 / 173.4 vs **22.8 / 26.3** | 166.5 / 238.3 vs **51.1 / 48.3** |
| Server CPU, whole run (ms) | 4531 / 578 | 8437 / 1703 | 13984 / 4796 |
| Sign-in rate (/s) | 333 / 2390 | 606 / 3590 | 471 / 4016 |

Rust's memory includes the H2H relay threads (each a 64 KiB receive buffer); the relayed games of C# are its
in-process `H2HRelay` (UdpClient per game). C#'s errors: at 50 and 200 the database-off game id race of section 7
(joinGame GAME_FULL); at 500, 336 createGame answered ERR_SYSTEM after about 30 s, with 600 "A task was canceled"
and 300 HttpClient timeouts in its log while hundreds of reserves were in flight: thread pool starvation is the
likely cause (not diagnosed; C# unchanged this round). C#'s createGame time grows with the number of games being
made at once (429 ms at 50, 8.3 s at 200); Rust's stays near the relay's own start.

### Deviations from C#, and why

| Rust | C# | Why |
|---|---|---|
| Dedicated games of the in-process provider run in `rinkside-relay` children (`RelayCommand`, default beside the binary): on Linux many in one `--host` process (`RelayHosts`), else one each | ZamboniDedicated in the server process | the Rust relay is a separate binary; a relay crash no longer takes Blaze down |
| An abnormal relay end in the in-process provider is a server failure (match void) | cannot happen apart from the server | follows from the line above |
| The provider in this process is called directly | over its ZProtocol port | thousands of games at once overflowed that listener's queue |
| ZProtocol calls time out after 10 s | no limit | a hung provider held a game's creation forever |
| A provider host that is not an IPv4 address: the game is peer hosted | GetIPAddressAsUInt throws, ERR_SYSTEM | an error is worse than C#'s own fallback |
| The provider's port alerts are logged only | also posted as `port_alert` telemetry | rinkside-node's log line carries it; not wired to the telemetry queue |
| A join the game server refuses is always rolled back | only with RollBackFailedJoins | the default; half-joined players help nobody |
| Loopback rule for a provider: CoreServerIp only | also the public address | the public address is only looked up with CoreServerIp auto |
| The match an observer list and `/spectatable` read from all games | an InPlay index | one lock holds every game; no second index to keep in step |
| Node link heartbeats: one whenever a second passes without a frame | one every second | same liveness, fewer frames |

### What is unverified

- No game has used any of it (no game launches this round): the replay order, RSGO, the XLSP address and the
  spectator's attributes are C#'s as read and as the harness sees them.
- A relay crashing mid-match on the in-process provider, the node link's reconnect keeping games (`keep`), a reserve
  failing over to a second node, draining nodes, and the provider's `PublicIp: auto` were not run.
- Vote kick against a player the relay really has (the harness's players never connect UDP to the relay, so the
  relay logs "no player there" and Blaze's 3 s fallback removes them); the 30 s expiry and the cooldown.
- Forfeits voided by a server failure (the harness checks the failure, not a Versus forfeit on a dedicated game).

### Left

- Playgroups (companions in matchmaking, playgroup chat) and user-set game lists (getUserSetGameListSubscription;
  its request type is not in the schema).
- Port alerts as telemetry from the in-process provider.

## 10. Phase 4.5: Hockey Ultimate Team

### What is ported

- **Database layer** (`db/mod.rs`): `Db::checkout` lends a connection of its own (a second pool, at most 32 at once,
  returned on drop) for transactions; the `Q` trait runs the text-parameter queries on a shared connection or a
  `Transaction`; arrays go as PostgreSQL's text form (`arr`, cast `$1::smallint[]`), results read as `Vec<i16>` /
  `Vec<i32>` / `Vec<i64>`; `copy_text` is `COPY ... FROM STDIN`; advisory locks are plain queries in the transaction;
  `describe` gives PostgreSQL's message and SQLSTATE (tokio-postgres prints "db error" alone).
- **Start-up** (`hut/mod.rs`, `hut/schema.rs`; UltimateTeamHost.Start): the yml files copied into the working folder
  when missing; C#'s HUT DDL statement for statement; the `ClubsGeneration` reset (generation 1, master #243) under
  `pg_advisory_xact_lock(2148)` in one transaction, deleting the eleven club tables and the `HutSeason` settings; the
  `fcc_*` tables loaded from the `Static/*.sql` pg_dumps by COPY in a transaction per file, keyed by its SHA-256 in
  `hut_static_files` (upper-case hex as C# writes it, so neither server reloads the other's), the orphaned player cards
  remapped after a new card set; the consumable, logo and stale state-4 fixes; jersey numbers, kit uniforms, badge
  teams and league ids cached. "Hockey Ultimate Team on" / "off: <why>" as C#; CardHouse is registered only when on.
- **The static card tables in memory** (`hut/statics.rs`): each packs.yml filter's matching rows (one entry a row)
  and the rows a new card is built from (players, training, contracts, healing, kits, badge and kit teams), loaded at
  start-up. Only a card set load changes `fcc_*` (this server's start-up or the other blue/green slot's, C# or Rust),
  and it writes `hut_static_files` in the same transaction, so a pack (and applyCard, the trophies, the sandbox's kits)
  first reads `hut_static_files` (one query) and reloads the copy when it changed. A pack takes its transaction's
  connection first and does everything on it: that read, the roll and build in memory, then its price, cards, version
  bumps and duplicate lookup pipelined (one round trip), then the commit; nothing waits behind the shared connections.
- **The files:** `hut` beside the executable (C#'s build copies them there), else the source folder
  `online/zamboni/ZamboniUltimateTeam` (`Static/*.sql`, `*.yml`) by its path at build time. These dumps are already
  in the repository (the NHL card set from `tools/content/hut_cards.py` and the original Zamboni HUT tables); nothing is copied
  or committed by the port.
- **CardHouse** (`components/card_house.rs`): every command C# answers (58: `playedGameReward`
  an empty answer since 2026-12-19; `setSpecialReward` pays coins earned in other modes (`hut/outside.rs`); the daily reward `getDailyRewardsInfo` (`hut/daily.rs`) and the
  tournament brackets `trnmntCategories`/`trnmntsList`/`trnmntEnter`/`trnmntEligibility`
  (`components/card_house_trnmnt.rs`, raw TDF structs) since 2026-12-21): login, gamer info and the name reservation, deck info with the starting credits once for good
  (`hut_credit_grants`), cards (move, assign, discard at the card's own quick-sell price, apply, salary cap, activate,
  sticker book stats and search, view), packs (store packs by store id, the starter pack once, coins and cards in one
  transaction), squads (save, copy, load, load active, list, rename, delete, opponents), the transfer market
  (`hut/trade.rs`: list, search, view, bid, buy-out, card offers, accept and reject by the seller only, settlement of
  expired auctions, also when the watch list is read, watching; price ceilings and per-pair buy limits (`hut_sales`); the Auction
  Assistant's `AHST`), tournaments (list, save and load data, brackets), play game (results, coins after 4 minutes,
  tournament rounds and cups, trophies of tournaments.yml), match register, the friends screens, staff bonus, reliability, persistence, store
  quantities, getConfig (`hut-config.yml`). `HutSandboxCredits` (default 0), `HutMinimumCredits`,
  `HutStartingCredits`, `HutWin/Draw/LossCredits`, `EashlLevelSince` (the EASHL player level, blaze.md) as C#.
- **Online Seasons** (`hut/seasons.rs`): SportsSeasons (2070) and SportsCups (2069) with C#'s divisions, the
  `HutSeason` record as System.Text.Json writes it (Games and Points too), season scores from HUT game reports
  (`gameType6` lines of a matchmade HUT game's players, each player's own with ReportTrust on), the season's end with
  its coins, division sizes. EASHL's seasons (season id 2) are here too: `clubs.season`, moved by
  `record_club_result` from `state/club_games.rs`, on the boards of `components/stats.rs` (blaze.md). HUT reports go to `reports_hut` / `hut_reports_l` through 4.4's report path.
- **Ownership:** every handler takes the signed-in player from the connection (dispatch refuses one without: no
  user 0); every card, squad, coin, trade or tournament write names that player in its WHERE; reads of another club are
  only C#'s by-design views (viewCards, a listing's card, an offer's cards, squadLoad of an opponent, squadSearch, the
  leaderboard). SQL text is fixed; values are parameters, LIMIT/OFFSET included (C# pastes the client's numbers);
  only server data reaches SQL text: pack filters from packs.yml (numbers and booleans), the static table names
  (checked against `public.fcc_[a-z0-9_]+`), fixed table lists.

### Harness (2026-11-28, after merging the game server links)

New checks (`crates/blaze-harness/src/hutchecks.rs`, validated on C# first): before sign-in, repeated pack opening and
its coins, credit grants across resetUser, squads, trades between two players (bids, outbid refunds, buy-out,
settlement of expired auctions, an expiry with no bid and one under the reserve), card offers (reject, accept, a
non-seller refused), watching, tournaments, ownership refusals, discardCard's price, Online Seasons and cups, the
ClubsGeneration reset; dbcompat writes a HUT club, squad and listing with one server and reads them with the other.
Every HUT section but `dbchecks::hut` seeds `hut_reset` at the current generation (2), as a production database has it.

| Run | C# (blaze-port-hut build, C# unchanged) | Rust |
|---|---|---|
| `conformance` (database off) | 151 passed, 0 failed | 151 passed, 0 failed |
| `conformance --db` | 265 passed, 0 failed | 265 passed, 0 failed |
| `dbcompat` C# <-> Rust | 78 passed, 0 failed | |

Results: `online/rust/out/hut/final/` (`{rs,cs}-{db,nodb}`, `dbcompat`) in the worktree that ran them.

### Deviations from C#, and why

| Rust | C# | Why |
|---|---|---|
| HUT's tables are made before the club reset: HUT starts on an empty database | before PR #247 (6f28f085), `ResetClubs` queried `hut_gamer_info` first; on an empty database that was 42P01 and HUT stayed off; the same order now | the C# bug (blaze.md Gotchas), fixed in C# since; `dbchecks::hut` checks the start on an empty database |
| `hut` files beside the binary, else the source folder | beside the binary only | a cargo build has no copy step |
| A pack roll gives up after 1000 tries (a table out of distinct cards, a pool all over its limits) | loops for good | a hung request |
| A roll picks one of the filter's rows in memory, each as likely, with the OS random source (`getrandom`, a u64 modulo the row count); the rows are the tables as last loaded, checked against `hut_static_files` at each pack | `ORDER BY RANDOM() LIMIT 1` in PostgreSQL per roll, PostgreSQL's random() | at 200 clients the roll queries and the card lookups after them were 75-85% of a pack's time; the same cards with the same chances, and the same duplicate rules |
| A pack's two version bumps and its duplicate lookup run inside its transaction, pipelined with the price and the cards; createPack answers the versions the bumps return | after the commit, one query at a time, then a version read | one round trip; a failed bump now gives nothing instead of cards with a stale version. A pack refused at its price after the cards were sent still takes their card ids from the sequence (rolled back, a gap) |
| createPack does not read the club's coins before rolling: the price in the transaction refuses what the club cannot pay (`GREATEST(pucks, minimum)`, the same rule) | `GetGeneralInfo` first, then the roll | one query fewer on the shared connections; the answer is the same (NOT_ENOUGH_CREDITS, nothing taken or given) |
| A null list (squad lines, a card's stats) is stored empty; a missing hut-config.yml value is 0 | Npgsql or an index throws: ERR_SYSTEM | no exception path |
| resetUser marks the team name deleted inside its transaction | on a second connection before the commit | atomic |
| getFriendGameList's played time is the report's timestamp as UTC | `DateTime` of kind Unspecified as local time | host independent |
| The CardHouse commands that do not name a player answer ERR_AUTHENTICATION_REQUIRED without sign-in | answered | the 4.2 rule for every game component |

Kept as C# does it (reported, not changed): the generation reset kept `hut_credit_grants`, so a returning player's new
club started at 0 credits (changed with generation 2); a late bid extends a listing by 30 s; createPack falls back from the store id to the pack id.

### Bench, database on (2026-11-28, provisional)

`rinkside-blaze-harness bench --db --hut --clients 50,200 --runs 3 --idle-secs 5` (each client signs in, names a club,
opens the starter pack and 3 store packs, saves and loads a squad, searches the market), C# then Rust minutes apart,
PostgreSQL in local Docker. Others' CPU (PostgreSQL included) was 35-85% per phase, so latencies are noisy; memory and
the server's own CPU are robust. Medians of 3 runs; raw `online/rust/out/hut/bench/{cs,rs}/bench.json`.

| Metric | 50: C# / Rust | 200: C# / Rust |
|---|---|---|
| Clients through the HUT workload, errors | 50, 0 / **50, 0** | 200 once, 2 and 1 in the other runs (198, 199 errors) / **200, 0 every run** |
| HUT phase length (s) | 2.74 / **1.51** | 14.0 (the clean run) / **5.5-5.6** |
| p50 ms: login, gamerSetInfo, deckInfo | 34.6, 124, 259 / **5.7, 36, 97** | 3372, 986, 379 / **19, 112, 314** |
| p50 ms: starter pack, store pack | 892, 320 / **598, 207** | 2662, 948 / **2229, 813** |
| p50 ms: squadSave, squadLoad, ISSearch | 22.3, 77.2, 35.4 / **7.4, 34.4, 5.9** | 48.7, 199, 75.4 / **17, 154, 17** |
| Server CPU in the HUT phase (ms) | 5687 / **921** | 4953 (a failed run) / **4093** |
| Peak private / working set in the phase (MB) | 53.9 / 127.1 vs **9.1 / 16.7** | 72.0 / 148.2 vs **14.4 / 22.3** |
| Server CPU, whole run (ms) | 8218 / **1250** | 10906 / **4625** |

Pack opening is bound by PostgreSQL on both (each card a `ORDER BY random()` roll over fcc_playercards, then its
insert). C#'s 200-client failures: in two runs nearly every client's HUT steps took 10-15 s (gamerSetInfo, deckInfo
p50) and the workload gave up; the cause (Npgsql's pool waiting, or timeouts) was not looked into.

### Pack opening in memory (2026-11-28, provisional)

Where a Rust pack's time went at 200 clients (timers in `open_pack`, p50): rolls 1944 ms of a 2247 ms starter pack
(per card: 32 ms roll query, 31 ms lookups), 652 of 862 ms for a store pack; then, rolls in memory, the wait for a
transaction connection (150-290 ms), then the post-commit queries on the shared connections (90 ms). Fixes: the
static tables in memory, the transaction pipelined, the pack on its own connection, 32 transaction connections.

Same bench, one run each, C# / base Rust (rust-port 60cc4f40) / new Rust interleaved three times on a machine shared
with two other agents' builds (busier in rounds 2 and 3: base Rust's 200 store pack went 827 -> 1277 -> 1400 ms).
p50 ms, median (range) of the three:

| | 50: C# | base | **new** | 200: C# | base | **new** |
|---|---|---|---|---|---|---|
| Starter pack | 1074 (888-1203) | 861 (664-916) | **209 (143-213)** | 2348, 3018, none | 3388 (2482-4151) | **330 (295-340)** |
| Store pack | 478 (288-532) | 264 (223-306) | **74 (56-78)** | 726, 957, none | 1277 (827-1400) | **366 (239-368)** |
| HUT phase (s) | 3.43 | 2.01 | **0.84** | 21.9, 7.9, 18.2 | 9.1 | **2.75** |
| Clients through HUT | 50 | 50 | **50** | 147, 200, 0 | 200 | **200** |

C#'s 200-client runs failed 53, 0 and 200 clients (deckInfo near 15 s), so its numbers there come from fewer
competing clients; only its middle run had all 200. To be rerun on a quiet machine.

### What is unverified

- No game has used it: the harness's clients are the only ones. A production HUT database (old rows, NULL columns, a
  card set loaded by C#) has not been opened by Rust; the start-up fixes ran only on fresh data.
- Two Blaze slots starting at once (the advisory lock), a static table reloaded by a real second slot while this one
  serves HUT (conformance only changes a table and its `hut_static_files` row by SQL, as that load would), the
  sandbox (`HutSandboxCredits` > 0, kits and badges granted), playGame's coins after 4 real minutes, trophies, season
  ends with rewards, and the season score hook from a real matchmade HUT game.

## 11. Playgroups, room game lists, the menus (playgroups round)

This replaces the section 7 rows "Playgroup targets (chat, companions) reach nobody" and "Club games' players in
presence are not grouped by club", the section 8 item "telemetry's report event", and the section 9 row "The
provider's port alerts are logged only" and its "Left" list.

### What is ported

- **Playgroups** (`components/playgroups.rs`, C# PlaygroupsComponent.cs): all 11 commands (create, with JOIN
  joining a club's home group by its key; join by id or key; leave; destroy by the leader; group and member
  attributes; kick; join controls; finalizePlaygroupCreation's Xbox session; lookup, the leader's address only to
  members; resetPlaygroupSession) and the 10 notifications C# sends, in its order, 50 ms after the answer: the
  joiner gets NotifyJoinPlaygroup, the others NotifyMemberJoinedPlaygroup; a joiner of a group with others gets the
  group's and the others' attributes again 500 ms and 2 s later (C#'s dressing room fix); a leader who leaves hands
  the group to the longest member (NotifyLeaderChange, then NotifyMemberPermissionsChange); the last one out closes
  it without a word; a disconnect leaves every group (DISCONNECTED).
- **Companions in matchmaking** (`components/matchmaking.rs`): a search naming a group (BTPL) brings its other
  members only when the searcher is one of them; they follow into the game half a second apart with an
  IndirectMatchmakingSetupContext, after the host and guest of a matchmade game, or after the searcher in an open
  lobby; the queue counts them (an open lobby's room, the Team Play Lobby's population).
- **EASHL club searches, 5v5 or 3v3** (`components/matchmaking.rs` `club_three_on_three`, both servers alike): rules and
  the game made in [blaze.md](blaze.md). Checks: `lobby.rs` `club_formats` in the Blaze harness.
- **Playgroup chat** (`components/messaging.rs`): a line to a playgroup reaches its members.
- **A lobby room's game list** (`components/game_lists.rs`): getUserSetGameListSubscription (4/111), answered with a
  GetGameListResponse as ZamboniCoreServer does: the games the room's members are in, started or not, an
  invite-only one only for its own players, kept up to date by the lobby pass (no list capacity); the list follows
  100 ms after the answer. A set that is no room lists nothing. Its request type
  (`GetUserSetGameListSubscriptionRequest`) is in `schema.json` now: golden-gen counts the command as answered
  (`Inventory.cs`), and types added after the first fixtures get their cases last, with their own filler, so every
  older case and frame kept its name and its bytes (676 cases; the 674 before are byte-identical).
- **The menus' small components** (`components/osdk.rs`): CensusData (10), AssociationLists (25), League (13), OSDK
  seasonal play (2257, with EASHL's commands 6 and 9), OSDK tournaments (2271), the news panel (2250: NewsTitle and
  NewsText, Ultimate Team's HutNewsText with the store link), surveys (2251, none), OSDK settings (2249), online pass
  (2268), the ticker (2262: TickerMessages, the update notice first while draining or for an outdated game).
- **Port alerts** (`links/gameserver.rs`, C# GameServerProvider.PortAlert): the provider in this process posts
  `port_alert` (src `relay`, the game, `in_use`, `capacity`) through Blaze's telemetry when that is on, else one POST
  to the provider file's own MatchServerUrl with its MatchServerKey. rinkside-node's port_alert line names its game
  now (`Ports::take_for`), and the in-process provider runs with C#'s 80% threshold for both alert and reset.
- **Reports** (`components/reporting.rs`): telemetry's `end` event with reason `report` (the reporter's slot, the
  finished status, its side from its own line); an observer's report is neither stored nor counted (a C# rule the
  port had missed).
- **Presence** (`state/presence.rs`): an EASHL club game's players grouped by club (two database reads, reused for
  60 s while the players stay the same), clubs by id, then those in none.

### Harness (2026-11-28)

New checks in `crates/blaze-harness/src/lobby.rs`, written and passed against C# first: playgroups (22: the maker
leads, the join notifications after the answer, the dressing room's resend, attributes, who may set or kick,
lookups without the leader's address for outsiders, chat, a member's search bringing the group with the indirect
context, the Xbox session, closed groups, reset, kicks, the leader leaving, destroying, a disconnect), a room's game
list (5), the menu components (8), report telemetry (1), the drain's ticker notice (1), port alerts on two extra
servers with a one-port relay range (2: Blaze's telemetry on; off, with the provider's own match server), and with
`--db` a club game in presence (1). `Provider.Key: value` lines in a harness server's settings go to its
`game-server-provider-config.yml`. A chat line to a playgroup from outside it is recorded as a finding, not a check:
C# delivers it, Rust does not.

Results after merging `rust-port` (HUT included), same commit, C# unchanged:

| Run | C# | Rust |
|---|---|---|
| `conformance` (database off) | 186 passed, 0 failed | 186 passed, 0 failed |
| `conformance --db` | 301 passed, 0 failed | 301 passed, 0 failed |
| `blaze-proto-check` | | 676/676 golden, 8/8 frames, 676/676 typed round trips, 338/338 defaults as C#'s, 0 panics in 101,165 malformed decodes |

Findings: the chat line from outside a playgroup reached its members on C# (`true`), not on Rust; the older probes
as before (C#: +256 MiB and the deep ping ends the process; Rust: 0 MiB, survives). Once, on C# with the database,
the stand-in match server failed a telemetry batch and C# dropped what was queued ("telemetry not sent, dropping
it"), so the report telemetry check now sends the report up to three times. Raw results:
`out/blaze-harness/m-{cs,rs}-{nodb,db}/` in this worktree (not committed).

### Deviations from C#, and why

| Rust | C# | Why |
|---|---|---|
| A chat line to a playgroup or a lobby room reaches its members only when the sender is one of them | any sender reaches any group or room | review g08a ("any sender can message any playgroup/room") |
| A playgroup command's notifications go out in one batch 50 ms after the answer, in C#'s order | one task per notification kind, each 50 ms later | the order C# writes is kept; its separate tasks could reorder |
| A playgroup with all 256 slots taken: PLAYGROUPS_ERR_GROUP_FULL | InvalidOperationException, ERR_SYSTEM | an error code over an exception |
| The menu components before sign-in: ERR_AUTHENTICATION_REQUIRED | answered | the 4.2 rule for every component past sign-in |
| A port alert resets once use falls below floor(80%) of the range (rinkside-node's hysteresis) | below ceil(80%) | differs only when 80% of the range is not a whole number; the provider is rinkside-node's |

### What is unverified

- No game has used any of it (no game launches this round): EASHL's club lobby on playgroups, the dressing room's
  resend, a club's search with companions into a real Team Play or club game, the Xbox session handed to members,
  the news, ticker and seasonal play screens.
- Companions were run into a peer-hosted game only; a relayed or dedicated game (each follower announced to the
  relay) was not.
- Port alerts: the first alert on a one-port range only; the reset and a second alert were not run against Blaze
  (rinkside-node's own tests cover the hysteresis).
- Club grouping in presence: one game, two clubs and a player in none; the 60 s reuse was not observed.

### Left (not ported, apart from HUT)

- The SSL redirector (section 6, by choice). Everything else listed here before is ported: the rest of the result
  path, log pruning and the console commands in section 12; stats, leaderboards and the EASHL report path in
  section 13.

## 12. The rest of the result path, log pruning, the console (results round)

This replaces the section 8 items "the 30 s grace", "a report starting or cancelling a forfeit" and
"server-failure voiding" of the not-ported list, the `ResultQueuePath` note there, and the section 11 "Left" items
for them.

### What is ported

- **The report grace** (`state/results.rs`, C# `ResultForwarder.Add`, `Grace`, `ReportLines`): when a game's
  reports bring only one player's own line (Log and Enforce), 30 s after it the result is counted with the
  opponent's copy of the missing line; while the game is IN_GAME with a player whose own report has not come it waits
  in 30 s steps, an hour at most. A later report counts nothing more.
- **Reports and forfeits** (`state/results.rs`, `state/forfeit.rs`): a report whose own line (any line with Off)
  says QUIT or DISC leaves the result to the forfeit and starts it when the game still has the quitter's opponent; a
  report flagging one other player (Log, Enforce) is kept, and when the grace ends with that player gone from the
  game and no own report from them, their forfeit starts. A leave starts no second forfeit when a report did, and the
  reverse. The forfeit's decision after its 30 s reads the reports: both own reports in, the result counts and no
  forfeit is posted; a report of a finished game, or the quitter's own report saying the other dropped (the link went
  down for both), posts it as `no_forfeit`. A game server failure during the wait voids it (and any later report).
- **Results voided by a game server failure** (ServerFailures.VoidResult): reports of a failed match post nothing.
- **The result queue folder** (`state/result_queue.rs`, C# `ResultQueue`): with `ResultRetries` and
  `ResultQueuePath`, every result and forfeit post is written to the folder (`.tmp` then moved over the name) before
  it is sent and removed once answered; at start the folder's `*.json` posts are sent again. The files are C#'s: the
  name `api-server-results-<key>.json` (path and key, anything but letters, digits and `-` as `_`), the content
  `{"Path","Key","Body"}` with those names, so either server drains a folder the other left. A file without its path,
  key or body is set aside as `.bad`, as C#; one that is not JSON too (C# leaves it and warns at every start); one that
  cannot be read is left for the next start. None of them stops the server or the other posts.
- A result for a game the server no longer has (both reports after it ended) gets C#'s match id
  `<game id>-<yyyyMMddHHmmss>`; Rust posted nothing for it before.
- **Log pruning** (`log.rs`, C# NLog `maxArchiveFiles: 13`): before the day's file is opened (start, a new day) the
  server's own dated files are cut to the 13 newest by the date in the name: a new day keeps 13 before it, a restart
  the same day 12 and today's (C# measured both ways).
- **The console** (`console.rs`, C# `StartCommandListener`): `help` and `status` (version, address, ports, the
  players with id and connection, the searches, the games), answered in the log; unknown lines say so. Only when stdin
  is a console, as C# (a service has none).

### Harness (2026-11-28)

New `crates/blaze-harness/src/resultchecks.rs` (20 checks; alone as `results`; `queuecompat --blaze A --blaze2 B`),
written and passed against C# first: log pruning on a new day and on a restart; the queue (a result queued while
the match server is a closed port, the server stopped, a second server on the folder posting it with the same
Idempotency-Key, the file removed, an incomplete file set aside, a broken one neither sent nor stopping it); the
grace (the result from the opponent's copy after 30 s and not before 20 s, a late report counting nothing, the other
report within it, an early report waiting while the other player plays); a player's own QUIT starting their forfeit;
a finished game's report during a forfeit's wait (no forfeit); both reports before a leave (no forfeit posted); the
opponent's report flagging a quitter who left (forfeit after the grace and the wait, about 60 s). The console was run
by hand on both (a hidden console, `help`, `status`, an unknown line typed with WriteConsoleInput): the same lines.

Results, same commit, C# unchanged (built in `D:\rinkside-wt\blaze-port-results`):

| Run | C# | Rust |
|---|---|---|
| `conformance` (database off) | 206 passed, 0 failed | 206 passed, 0 failed |
| `conformance --db` | 321 passed, 0 failed | 321 passed, 0 failed |
| `queuecompat` C# <-> Rust | 11 passed, 0 failed: C#'s folder drained by Rust and Rust's by C# | |

Raw results: `out/blaze-harness/final/` and `final-*.txt` in the worktree that ran them (not committed).

### Deviations from C#, and why

| Rust | C# | Why |
|---|---|---|
| A queued file that is not JSON is set aside as `.bad` | left as `.json`, a warning at every start | it can never be sent |
| Log pruning counts only `server-<prefix>YYYY-MM-DD.log` | NLog's `server-*.log` (without a slot: every slot's and the redirector's files too, and `server-<anything>.log`) | the C# bug below |
| The grace's forfeit of a player whose game is gone takes the play time from the flagging report | from the game object C# still holds | the game is gone from the table; it only decides the 30 s void window |
| A game's report state is dropped an hour after its last report | an hour after its first | a long wait (the grace's hour) keeps its state |
| Console lines are read plainly | ReadLine's line editing and history | no dependency for two commands |

### C# bugs found (not fixed)

- Log pruning without a slot: NLog's wildcard is `server-*.log`, so a server without a slot counts the slots'
  (`server-a-*`), the redirector's and any other `server-*.log` files among its 13 and deletes the oldest by name.
  Measured: 20 planted `server-2000-01-*.log`, 3 `server-lp-*` and a `server-note.log`: 11 of its own deleted, the
  others kept. Production runs slots and the redirector only, so it does not bite there; a test server without a slot
  beside them keeps fewer of its own days.
- An unparsable queued result (`*.json` that is not JSON) is never set aside: tried and warned about at every start.

### What is unverified

- No game has used it (no game launches): real reports' flags (QUIT, DISC from the pause menu or a dropped link) are
  the harness's.
- The "both games lost the link" decision, a server failure during a forfeit's wait or before a result, the grace's
  hour cap, and `ResultRetries: false` were not run. Two servers draining one folder at once were not run (C# has the
  same race; the Idempotency-Key makes a double post count once).
- Log pruning at a day's change (only at start); the console with players, searches and games in it.

## 13. Stats, leaderboards and the EASHL report path (stats round)

This replaces section 11's "Left" items for stats, leaderboards and the EASHL report path.

### What is ported

- **The EASHL report path** (`state/club_games.rs`, C# `Clubs.NoteEashlGame`, `Clubs.NoteGameReport`,
  `ReportTrust.ClubClaim`, `ResultForwarder.ClubGame`): called from the report handler for a participant's report,
  before it is stored. An EASHL game (ClubRules set, not `abstain`) goes into `eashl_games`. A game that was played
  (in play now or once) and is not voided by a game server failure goes on both clubs' records: a club game from its
  `OSDKClubReport` (TAMR, `ClubReports.cs`: two different clubs, both with players in the game; the score decides,
  overtime or a shootout makes the loser's an OTL); nothing else moves a club's record (a Team Play game between
  members of two clubs used to, from its player lines). With GameReportTrust Log or Enforce a result counts once a player
  of each club reported the same claim; each game counts once. A club game is posted to `/api/server/club-game`
  (`game_id` the match UUID, home, away, overtime) through `result_queue::post` (since the results merge; it was `forfeit::post_result`), the queue and retries result posts
  use, keyed by the match UUID. The club player reports (`ClubPlayerReport.cs`) were already in the schema and decode;
  their stats become reports_otp columns through 4.4's report path.
- **StatsComponent** (`components/stats.rs`): all 10 commands C# answers. getKeyScopesMap, getStatGroupList,
  getStatGroup, getStatsByGroup and getStatsByGroupAsync (answer, then the values 50 ms later), getLeaderboardTreeAsync
  (the folder and its boards as notifications 50 ms later; the folder asked for last picks the default board),
  getLeaderboardGroup, getLeaderboard, getCenteredLeaderboard, getFilteredLeaderboard.
- **EASHL stat groups** (`components/eashl_stats.rs`, C# `EashlStats.cs`): the six groups, their layouts, the
  per-connection position order, the counts from reports_otp of EASHL games (sums, losses as unwon games, the last-10
  ratings, ranked and unranked from `games.rank`, `gendphase` or the old "someone won" rule, quitters and drops left
  out), GlobalStats, RINKSIDE_TEST_STATS. Columns a report has not made yet count as 0 (read through 4.4's column cache,
  `Db::columns`); the SQL text holds only this file's names; the player id is a parameter.
- **Boards:** the Elo board from the match server's `/api/players` (kept 30 s, one fetch at a time, a failed fetch
  keeps the last list; an online player's own id, else FNV-1a of the lower-cased name; status from presence, then the
  match server, then Offline); the club boards from the club records; the club screens' player boards with each
  player's EASHL career; HUT's Online Seasons board (`hut::seasons::standings`, now with names, the all-time record and
  C#'s order, also used by the division sizes). The weekly and monthly boards, the Save % minimum and `GET /<id>/boards` are
  this port's only (blaze.md, "By period").
- No new TDF types: every type these need was in `schema.json` already. `blaze-proto-check`: 676/676 golden, 8/8
  frames, 676/676 typed, 338/338 defaults, 0 panics in 101,165 malformed decodes; the fixtures are unchanged.

### Harness (2026-11-28)

New: `crates/blaze-harness/src/eashl.rs`, written and passed against C# first. Database off or on (21): key scopes,
the group list and layouts, the position order, scoped requests, GlobalStats, an unknown group, the async command,
the leaderboard trees, the board layouts, HUT as the default board after its folder, a player board row, the Elo
board from the stand-in's `/api/players` (now configurable in `fakematch.rs`): ranks, ids, statuses, centred, paged
and filtered. With `--db` (21): an EASHL club game's two reports (nothing after one club's report under Log; both
records, last games and the OTL after both; the club-game post with its key; a third report counting nothing), the
stats those reports feed (a centre's and a defenceman's lines, no ranked games, the rating, the roster columns,
GlobalStats), the club board, the club board's size, a player board's career, a Drop-In's player lines on the records
with no post, a lobby never started; and HUT's board in the HUT section (2).

| Run | C# (blaze-port-stats build, C# unchanged) | Rust |
|---|---|---|
| `conformance` (database off) | 207 passed, 0 failed (186 + 21) | 207 passed, 0 failed |
| `conformance --db` | 343 passed, 0 failed (301 + 42) | 343 passed, 0 failed |

`dbcompat` was not rerun: the schema is unchanged (`eashl_games` and the club record columns were made since 4.4).
Results: `out/stats/{cs,rs}-{db,nodb}-*` in the worktree that ran them (not committed). Give the harness an absolute
`--out`: with a relative one, the drain, redirect and node link checks fail on either server (their paths in the
config are read from the server's folder).

### Deviations from C#, and why

| Rust | C# | Why |
|---|---|---|
| StatsComponent before sign-in: ERR_AUTHENTICATION_REQUIRED | the boards and layouts answer anyone; only the per-player stats need a sign-in | the 4.2 rule for every component past sign-in |
| getStatGroup without a name: an unknown group's layout | `Dictionary.TryGetValue(null)` throws: ERR_SYSTEM | an answer over an exception |
| A database error while recording a club game is logged; the report is still stored and answered | the exception leaves SubmitGameReport: ERR_SYSTEM, the report not stored | as section 8's report rule |
| The club and HUT standings on a database error (other than a missing table): an empty board | ERR_SYSTEM | the game shows an empty board rather than an error |
| The games already recorded are forgotten past 1000 in both paths | cleared only by the player-line path (a club-game-only server grows it for good) | see C# bugs |
| A connection's last folder and stat positions go when it closes | `LastFolder` is never pruned | see C# bugs |
| The `/api/players` fetch carries `X-Server-Key` (and `X-Blaze-Slot`) | a bare HttpClient | the shared match server request; the route is public |

### C# bugs found (recorded, C# unchanged)

- `StatsComponent.LastFolder` gains an entry per connection that ever opens a leaderboard tree and never loses one.
- `Clubs.Recorded` is cleared past 1000 only in the player-line path; club games (the club report path) never clear it.
- `GetStatGroup` with no name throws (ArgumentNullException from the dictionary) instead of answering.

### What is unverified

- No game has used it: the stat indices, the boards' column layouts and the player card's cell order are C#'s as
  read; the harness checks the Rust answers equal C#'s, not that the game shows them right.
- Disagreeing club reports (the Disagreed path), GameReportTrust Enforce and Off on the club path, a game voided by a
  server failure, a club game whose report lacks a club id (the map key used), ties in the majority club of a team,
  `gendphase` and `quit`/`disc` filtering and ranked games in the stats, and the 30 s Elo cache's expiry were not run.
- The club-game post's retries (the same `result_queue::post` as results, whose queue is covered by section 12) were not
  run against a failing match server.

## 14. Master's Ultimate Team changes (HUT parity round)

Master's HUT commits a1aff304, b5b79f93, b6ff62d0, d52a9709, f7def09b and e56e5b93, merged into rust-port with the fix
pass's guards (9985d532 last), ported to the Rust server. This replaces section 10's "the starting credits once",
"HutWin/Draw/LossCredits" and the sandbox's kits.

### What is ported

- **Training** (`hut/coach.rs`, C# HutHelper.Train, HutManager Get/Set/ClearTraining): a player card's TRNG is its
  five category boosts. applyCard adds a training card's amount (`fcc_trainingcards.attributeslot`, -1 every slot;
  at most 40) to the card's stored training, saved only after the training card is deleted; an update of a card never
  writes `list_training_cards` (store.rs `save_card`). Every playGame ENDING clears the training of the cards it names
  and of those its STARTING named, its start seen or not.
- **The head coach** (`hut/coach.rs`, C# HutCoach): the active squad's manager card's `fcc_headcoachcards.amount`
  (ten 3-bit boosts), read again at getDeckInfo, squadSave and squadLoadActive (`Hut::coaches`), added to every
  player card as it is read, never stored: its owner's coach, or in the auction house, offers and viewCards the coach
  of the club that looks (`Hut::card_for`), so a card is the same before and after a trade.
- **No contracts**: player cards hold 99 games (new cards, changePlayers); at start every player card is set to 99 and
  contract cards (201, 86) and their listings are deleted; no pack rolls a "Contract" item, even one a server's own packs.yml still
  lists (`NO_CARD_TYPES`). A team's other jersey card (6500000 range) sends its number from its DBID (`other_jersey`). changePlayers takes STAT only for players (a consumable's STAT is its face amount).
- **Start-up** (`hut/mod.rs`, `hut/schema.rs`): the yml files synced as SyncConfigFiles (`<file>.shipped`, an
  operator's edit kept with a warning, a file from before `.shipped` kept as `.bak-<time>`); MigrateTraining once per
  database (`hut_migrations` 'training-boosts', advisory lock 2149); the face amount (STAT[3]) of attribute training and
  health cards made before. `HutStartingCredits` defaults to 1000 (ZamboniUltimateTeam's; 0 until 2026-12-21); `HutWin/Draw/LossCredits` are still read and unused.
- **Cards**: attribute training (51-62) and health cards are made with STAT [0,0,0,amount,0,0]; trophies, jerseys and
  logos are worth 0 (quick-sell price, viewCards, discardCard); the auction search's "not retired" filter applies to
  players only.
- **Jerseys and logos** (store.rs, C# HutFavoriteTeam, KeepKitsAndBadgesInCollection): getDeckInfo puts a club's
  jerseys and logos back in its collection once per club in this process (every club, not only the sandbox); createPack
  with DCID `0x7F000000 | team` gives a club with no logo that team's logo and regular home and away jerseys, active.
  The sandbox's grant of every jersey and logo is gone, as in C#.
- **Game Awards** (`hut/config.rs`, C# HutConfig): hut-config.yml `Awards` (rate and cap per award, Fan Appreciation);
  getConfig answers CFGL, 144 entries: the award slots and `CLIENT_VALUE_SLOTS` from `Values` (the auction house's
  limits and steps, 52-59 and 63-79, and the Consumables pile size 103; zamboni-hut.md names each); a game of 4 minutes pays its playGame CRED clamped
  to `max_game_credits` (4500 with the shipped file), up to that times `Values[1]` % (150) for an online game (matchRegisterStart `ONL` 1, `Club.online`; the client sends the online amount, scaled by CFGL slot 1). The yml reader takes one-level flow
  maps (`{ Rate: 50, Cap: 10 }`).
- **getGameRewards** (2148/1101): GMID echoed, no consumable or pack.
- **Online Seasons** (`hut/seasons.rs`): division ids on the wire as 11 - d, the list worst first, the shield's number,
  the group's tint and trophy assets; getCurrentSeasonInfo's projections (PPTS, PPPT) and points before the last game
  (PSEA); getOverallSeasonInfo as OverallSeasonInfo with the career (promotions, relegations, holds, titles, best
  finish, all-time totals, the last season's end) kept in the HutSeason record, backfilled for older records;
  getRecentGames' GAML as RecentGame structs; division sizes by wire id.
- **Codec**: GetGameRewardsRequest/Response and OverallSeasonInfo (with CupResults, RecentGame) are in `schema.json`;
  GetConfigResponse (CFGL, i64) and RecentGames changed. golden-gen puts the new types in `late` and fills a type whose
  members changed (`reshaped`: RecentGames) from a filler of its own, the main filler skipping what the old shape took, so
  only the two changed types' filled cases changed bytes.

### Harness

The HUT set's server runs with `HutStartingCredits: 20000` (its packs, trades and bids need coins); `dbchecks::hut` checks
the default (0) and dbcompat's club starts on 0. `seed_hut` also makes `hut_cards` (C#'s DDL), as a production database
has it (C# before PR #247 turned HUT off without it; `dbchecks::hut` now starts on an empty database). New checks (hutchecks.rs), written and passed against C# first: training (the face amount, applyCard's
boost stored and shown, a used-up card refused, clearing after a game and at an end with no start), the coach (TRNG with the
coach's boosts, a goalie's, never stored after an update, squadLoadActive reading it again), no contracts (the starter pack,
Consumables packs, 99 games, changePlayers' STAT), the favourite team (the kits given and active, put back by
getDeckInfo, none for a club with a logo or an untagged DCID, a logo worth 0 and sold for 0), Game Awards (CFGL, nothing
before 4 minutes, a game of 4 minutes paid its CRED and the cap: run beside the other sections), getGameRewards, Online
Seasons (wire ids, config, projections, the career of an older record, the last season's end), the start-up fixes on a
restart (training migrated, 99 games, contract cards and listings gone, face amounts, the yml sync both ways), and the
card set reload with a training card (the starter pack has no contract card now).

Same commit, C# built from this tree (unchanged), the harness's node and relay binaries beside it. Before: the old
harness and the Rust server of 9985d532 (its yml reader refused hut-config.yml's flow maps: HUT off; C# HUT off on
the MigrateTraining bug; both missed `rinkside-node.exe` in the binaries' folder, so their node link and provider
checks failed too).

| Run | C# before / after | Rust before / after |
|---|---|---|
| `conformance` (database off) | 198 passed, 1 failed / **227 passed, 0 failed** | 180 passed, 19 failed / **227 passed, 0 failed** |
| `conformance --db` | 255 passed, 22 failed / **396 passed, 0 failed** | 238 passed, 43 failed / **396 passed, 0 failed** |
| `dbcompat` C# <-> Rust | / **78 passed, 0 failed** (a first run lost the C# server's API port to another process: 66/1) | |
| `queuecompat` C# <-> Rust | / **11 passed, 0 failed** | |
| `blaze-proto-check` | | 682/682 golden (the 674 older cases unchanged but RecentGames-filled and GetConfigResponse-filled), 8/8 frames, 682/682 typed, 341/341 defaults, 0 panics in 102,008 malformed decodes |

Raw results: `D:\rinkside-wt\hut-parity\out\{before,final}` on the machine that ran them (not committed). Finding on
both: getOverallSeasonInfo by the club's own Blaze id gives its career on Rust (TITW 1), an empty club record on C#
(TITW 0).

### Deviations from C#, and why

| Rust | C# | Why |
|---|---|---|
| A card's training is read and saved only for its owner and not while it is up for trade | by card id alone | the ownership rule; applyCard checked the card first in both |
| createPack's duplicates are looked up before the favourite team's kits are given | after | the pack's lookup is pipelined in its transaction; packs hold no jerseys or logos, so the answer is the same |
| `hut_cards` and the other tables are made before MigrateTraining | before PR #247 (6f28f085), MigrateTraining queried `hut_cards` before CreateTables (42P01 on a new database: HUT off); the same order now | as section 10's first row |
| getCurrentSeasonInfo / getOverallSeasonInfo with a member id no EASHL club has: that HUT club's season | an empty club record | the C# bug below (Rust's `club_record` already checked the club) |

### C# bugs found

Fixed since (2026-11-29; each has a check that failed on the C# of `rust-port` 1fda9672 and passes now):

- MigrateTraining (a1aff304) and ResetClubs ran before the HUT tables were made: on a new database the start failed
  with 42P01 and Hockey Ultimate Team was off. PR #247 (6f28f085) makes the tables first. Check: `dbchecks::hut`
  ("HUT: on with a database that never had its tables"), which no longer seeds the database.
- hut-config.yml (e56e5b93) lost the line break after its last Values entry: `- 370# A game's coins (...): the client
  ...` is a one-entry map to YAML, which YamlDotNet reads as 0 (Values[370]; unused). The line break is back; the Rust
  reader still reads such an entry as 0, as YamlDotNet does (a server may keep an operator's edit of the old file).
  Check: `cargo test -p rinkside-blaze shipped_values_are_all_numbers`.
- `Clubs.Get(uint)` never returned null: `Club` is a struct, so `FirstOrDefault()` of no rows was a default `Club`
  wrapped as a value. Every `Clubs.Get(id) ?? throw CLUBS_ERR_INVALID_CLUB_ID` in ClubsComponent went on with a blank
  club (joinClub of a missing club answered CLUBS_ERR_JOIN_DISABLED; acceptInvitation to a deleted club went on), and
  SportsSeasons' `ClubRecord` took any member id from 1 to 2^32 - 1 for an EASHL club, so a HUT club asked for by its
  own Blaze id got an empty record, not its season. Checks: "db: joinClub of a club that does not exist" and "HUT:
  seasons: getOverallSeasonInfo naming the club's own Blaze id" (a finding before). Rust always checked the club.

Not fixed:

- `HutCoach.Boosts` keeps an entry for every club that ever loaded its deck (as `_kitsChecked`); the Rust maps do too.

### What is unverified

- No game has used it: the boosts' effect in a game, the card faces, the post-game screen, the hub's career panel and
  the Game Awards screen were not seen; the harness checks Rust answers as C# does.
- A season game's result through playGame (needs a matchmade HUT game), the career after a real season end (the record's
  update is checked only through an older record's backfill), and two slots migrating training at once.

## Gotchas

- golden-gen must be built against the server it describes; rebuild it (it builds `BlazeServer.csproj` through its
  project reference) and rerun it after changing a component, then commit the fixtures. Case names carry an index
  and the filler's counter runs on from case to case, so a new type sorted in among the others renames the files
  after it and changes their filled values: add it to `late` in `Program.cs` instead (its cases go last, with their
  own filler) and check that the older cases' bytes did not change.
- BlazeSDK quirks the Rust codec reproduces: a negative zero varint (0x40) reads as i64::MIN; one trailing NUL is
  dropped from strings; a `VALU` tag after a union member byte is skipped even after 0x7F; the struct member order is
  `OrderBy(tag string)` (default comparer; all tags seen so far sort the same ordinally).
- BlazeSDK quirks it does not: BlazeSDK's own decoder loses an unset union that is the last member of a message (it
  peeks 4 bytes that are not there; golden case `NotifyGameSetup-filled`); it reads varints of any length (blaze-proto
  stops at 10 bytes); it ignores up to 3 stray bytes after a body (blaze-proto refuses them; check real game traffic
  before phase 4.2 if any client sends them).
- `TimeValue` members are never encoded by BlazeSDK (its type test checks the base type); none of the needed types has one.
- The C# server's NLog writes `logs/` beside the binary, not in the working folder.

## Merge with master (2026-11-29, PR #251)

The C# fresh-database startup findings above describe the port's earlier baseline. Master's
`UltimateTeamHost.Start` now calls `UltimateDatabase.CreateTables` before `ResetClubs`, static-table
loading and `MigrateTraining`; that fix is retained when merging master into the port. The earlier
"C# unchanged" startup notes no longer describe the merged server. The protocol rig also expects
unsigned HUT calls to be refused, matching the port's sign-in guard. `viewCards` keeps master's null
list handling and missing-card warning together with the port's single-query lookup.

Merge validation: the Release C# Blaze build passed; `tools/tests/test_blaze_protocol.ps1` on a fresh
local PostgreSQL database passed with zero failures (artifacts: `out/pr251-blaze-protocol`, including
`results.log` and `transcript.txt`). Python tools CI checks passed 13/13; match-server tests passed 162/162. GitHub Actions jobs could
not start because of the account billing/spending limit.

## Ported after the switch (2026-12-04, v0.32.4)

PRs #266 and #267 changed only the C# Blaze and the Python match server; production runs Rust, so their server side
is ported too:

- Blaze API `GET /<id>/players/<name>/otp` (`api.rs`, needs `X-Observer-Key`): the lobby player card's Team Play
  line, `eashl_stats::team_play_line` (C# `TeamPlayLine`: every finished team game in `reports_otp`, `Group::team_play`, ranked or not; every position, `Kind::SkaterOvertimeLoss` from
  `games.ovrt`/`games.shoo`); the name resolved signed in, then seen this run (`Server::known`), then `known_users`
  (`Db::known_user_by_name`). 404 for no one, 400 for an empty or >40-char name, 503 when the count fails. The answer: `{games, wins, losses, otl, points, goals, assists}` (goals and assists for the EASHL scorer banner).
- Match server `GET /api/players/<name>/otp` (`spectate::OtpLines`, as spectate.py's: each Blaze slot in turn, 60 s
  cache).
- News popup (`osdk.rs`): the plain message's link type is 5, the game's NONE (see blaze.md, `NewsComponent`).


## Drop-in format control

`components/messaging.rs` handles private `rfmt` messages under the game lock. Clients register
with `board` at Side Select. A per-client RSFmt notification tells the host to show setup.
Only the platform host of an open, non-matchmade Club Rules lobby with twelve physical slots
can request 3 or 5. All players must have registered and a downshift allows eight players at
most. Changes are four seconds apart. NotifyGameAttribChange updates Skaters for all watchers.
`state/games.rs` reserves twelve physical slots even for a standard eight-player 3v3 lobby.
`components/game_lists.rs` advertises the playable capacity and `player_capacity` enforces it.
