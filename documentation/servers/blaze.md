# Blaze server (online/blazeserver)

The Blaze server is a C# (.NET 8) program that speaks EA's Blaze protocol to the recompiled
game: sign-in, lobby rooms, matchmaking, game lifecycle, game reports, stats, clubs, Hockey
Ultimate Team (HUT) components. It lives in `online/blazeserver` (assembly `blazeserver`, namespace
`Zamboni3`, adapted from the MIT-licensed Zamboni3 project). The game reaches it through the
recomp's emulated Xbox Live (`NHL_ONLINE=1`, client code in `online/client`, see
[../online/client-online.md](../online/client-online.md)). It starts game servers (relays) through
`online/zamboni` ([zamboni.md](zamboni.md)) or the node link, reports results/presence/telemetry to the
match server ([matchserver.md](matchserver.md)), and runs in production and staging as two
blue/green "slots" plus a redirector process
([../workflows/deploy-and-operations.md](../workflows/deploy-and-operations.md)).

The Rust port (inventory of every command and TDF type, codec, harness, plan) is [blaze-rust-port.md](blaze-rust-port.md).

This file covers Blaze only. There is no game hook code here, and nothing in this area is lockstep
sensitive (the server never touches the simulation). The only `sub_XXXXXXXX` mentions are guest
functions that code comments cite as the reason for a behaviour; they are marked where they appear.

## Where is ...

| Concept or task | File and symbol |
|---|---|
| Process entry, startup order, component list, TDF pre-registration | `Program.cs` `Program.Main`, `StartCoreServer`, `StartRedirectorServer` |
| Every config key and default | `ZamboniConfig.cs` `ZamboniConfig`; file `zamboni-config.yml` (written by `Program.InitConfig` if missing) |
| Redirector (port 42124) answer | `Components/Blaze/RedirectorComponent.cs` `GetServerInstanceAsync`, `Slots.RedirectTarget` |
| Blue/green slots, drain, update refusal | `Slots.cs` `Slots` (`Tick`, `WatchDrain`, `RefuseNewGame`, `SetOutdated`) |
| Admin chat mutes and bans (from the presence reply) | `Moderation.cs`; `MessagingComponent.cs`; `Presence.cs` `SignOutListed` |
| Deploy scripts for slots | `tools/deploy/blaze_deploy.sh`, `tools/deploy/setup.sh`, `tools/deploy/staging/*` |
| Sign-in (`xboxLogin`), verified names, observer sign-in | `Components/Blaze/AuthenticationComponent.cs` `XboxLoginAsync` |
| Pre-auth config (component ids, QoS, service names) | `Components/Blaze/UtilComponent.cs` `PreAuthAsync` |
| Client config keys (`fetchClientConfig`) | `UtilComponent.FetchClientConfigAsync`, `ClubsConfig`, `ZamboniConfig.Config` |
| Who is online / lookups | `ServerManager.cs`, `ServerPlayer.cs`, `UserSessionsComponent.cs` |
| Matchmaking queue and pairing | `Components/Blaze/GameManager.cs` `OnTimedEvent`, `JoinOpenGames`, `SendToMatchMakingGame`; `QueuedPlayer.cs` |
| A game's state, slots, join/leave, forfeit trigger | `ServerGame.cs` `ServerGame` (`CreateAsync`, `AddGameParticipant`, `RemoveParticipant`) |
| Topology choice (PeerHosted/Relayed/Dedicated) | `GameManager.TopologyFor`, `GameManager.OnGameServer`, `GameManager.PeerIfFar`, `ZamboniConfig.ZamboniTopology`, `VersusOnGameServer`, `PeerWhenFaster` |
| Game list / browser subscriptions | `GameManager.GetGameListSubscriptionAsync`, `SubscribeUserSet`, `UpdateGameLobbies` |
| Game reports, result forwarding, forfeits | `GameReportingComponent.cs`, `ResultForwarder.cs`, `ReportLines.cs`, `ReportTrust.cs`, `ServerFailures.cs` |
| Result post retry queue | `ResultQueue.cs` `ResultQueue` |
| Presence push to match server, leaderboard "Status" | `Presence.cs` `Presence.Push`, `StatusOf` |
| Telemetry to match server | `TelemetryForwarder.cs` |
| Game server (relay) control: ZProtocol | `GameServerCommunicator.cs` |
| Game server control: node link | `NodeLink.cs` `NodeLinkServer`, `NodeLinkAuth.cs` `LinkChannel`, `GameServerLink.cs` `NodeLinkProvider` |
| Events from game servers | `GameServerLink.cs` `GameServerEvents` |
| Observers/spectators, tickets, `RSxxx` attributes | `Observers.cs`, `ServerGame.AddObserver`, `GameManager.Spectate`, `Api/Api.cs` |
| HTTP API (`/nhl14/...`) | `Api/Api.cs` `Api.StartAsync` |
| Authorization rules for game calls | `BlazePolicy.cs`, `GameManager.Standing` / `Refused` |
| Lobby rooms (Community > Lobby) | `Components/Blaze/RoomsComponent.cs` |
| EASHL clubs (DB + RPCs) | `Clubs.cs`, `Components/Blaze/ClubsComponent.cs`, `ClubReports.cs`, `ClubPlayerReport.cs` |
| Club party ("playgroup") | `Components/Blaze/PlaygroupsComponent.cs` |
| Leaderboards and EASHL stats | `Components/Blaze/StatsComponent.cs`, `EashlStats.cs`, `MatchServerClient.cs` |
| Chat | `Components/Blaze/MessagingComponent.cs`, `ChatMessages.cs` |
| HUT host and Online Seasons | `UltimateTeamHost.cs`, `SportsSeasonsComponent.cs`, `SportsCupsComponent.cs`, `OsdkTournamentsComponent.cs` |
| PostgreSQL tables and user settings | `Database.cs` `Database`, `Clubs.CreateTables` |
| Ranked name label in lobby | `RankedPlayerDisplay.cs` |
| News panel / ticker / welcome text | `NewsComponent.cs`, `TickerComponent.cs`, `UtilComponent.LocalizeStringsAsync` |
| Tests that compile server files alone | `tools/tests/test_node_link.cs`, `tools/tests/test_orchestrator_e2e.cs`, `tools/tests/test_result_trust.cs`, `tools/tests/test_gm_security.cs`, `tools/tests/test_observers.cs`, `tools/tests/test_slots.cs` (each `.cs` has a same-named `.ps1` runner), `tools/tests/test_slot_processes.ps1`, `tools/tests/test_versus_afk.ps1`, `tools/deploy/test/*.sh` (see [../workflows/testing-and-rigs.md](../workflows/testing-and-rigs.md)) |

## Big picture

- **One binary, two roles.** `blazeserver` runs as (a) the core server (TCP `CoreServerPort`, default
  16767) with its API, background jobs and optionally a built-in game server provider, or (b) a
  redirector-only process (`RedirectorOnly: true`) that answers only the redirector protocol on TCP
  42124. In production the redirector is a separate process; each slot sets `HostRedirectorInstance: false`.
- **Sign-in flow the game performs:** redirector `getServerInstance` (42124) -> core `preAuth` ->
  `xboxLogin` -> `postAuth` -> `fetchClientConfig`, user sessions, rooms, news/ticker, stats, etc. Live
  state is in static dictionaries in `ServerManager` (players, queued players, games). Nothing about
  live matches is persisted; PostgreSQL stores reports, user settings, clubs, HUT.
- **Protocol/TDF types** come from sibling checkouts (`../BlazeSDK`, `../ZamboniCommonComponents`, per
  `BlazeServer.csproj`) and from `online/zamboni/*` projects (game server provider, HUT, dedicated
  relay). They are not in `online/blazeserver`; names such as `GameManagerBase`, `ReplicatedGameData`
  come from there. NuGet: NLog, Npgsql, ReadLine, YamlDotNet.
- **Game modes by the `OSDK_gameMode` attribute:** `1` Online Versus (ranked/unranked/friends); `3` Online
  Team Play or EASHL Drop-In (told apart by `ClubRules`: empty/`abstain` = Team Play, anything else = EASHL);
  `5` EASHL Club game; `6` HUT (`Presence.ModeName`, `ResultForwarder.IsRanked/IsEashl/IsUltimateTeam`).
  Report type names: `gameType1` Versus, `gameType2` Shootout, `gameType3` Team Play, `gameType5` club
  game, `gameType6` HUT (`ReportTrust.ModeName`, `Database.InsertReportData`; club game inferred from
  `ClubReports.cs`).
- **Topologies** (`ZamboniTopology`, from ZProtocol): `PeerHosted` (the players' own game hosts, the Xbox
  build's netcode, default), `Relayed` (a relay only forwards packets), `Dedicated` (a game server runs
  the match input stream; the only topology that takes observers). See
  [../game/simulation-and-netplay.md](../game/simulation-and-netplay.md).

## Program.cs

Purpose: startup. Key members:

- `Program.Name = "Zamboni3 rolling"` (sent as `mServerVersion`), `RedirectorPort = 42124` (Xbox 360
  clients; the PS3 build used 42127).
- Static `Program.ZamboniConfig`, `Program.Database`, `Program.GameServerIp` (`CoreServerIp`, or the public
  IP when it is `auto`), `Program.PublicIp` (lazy; asks `checkip.amazonaws.com`, only when `auto` is used;
  a hand-set address means no internet needed).
- `InitConfig`: reads `zamboni-config.yml` from the working directory (PascalCase YAML, YamlDotNet). If the
  file is missing it writes a default file with a comment header and the process then continues with the
  in-memory defaults. When the file exists it calls `Observers.ShareKey` (copies `ObserverKey` into env
  `NHL_DEDICATED_OBSERVER_KEY`, or takes the key from that env var when the file has none).
- `StartLogger`: NLog to console and `logs/server-[redirector-|<slot>-]<date>.log`, 14 days kept
  (`maxArchiveFiles: 13`). At level Info and above the `BlazeCommon.BlazeUtils` lines below Warn are dropped
  (per-RPC spam). Messaging packet dumps are always filtered (chat text must never be logged). No call-site capture.
- `Main` order: config -> logger -> `GameServerIp` -> (if `RedirectorOnly`: redirector only, return) ->
  `InitDatabase` (`new Database()`, `Clubs.CreateTables()`; error log if `Slot` is set without a database,
  because game ids come from the shared `zamboni_game_id_seq`) -> `GameServerCommunicator.Listen` (ZProtocol
  callback listener) -> console command reader (only when stdin is not redirected; commands `help`,
  `status`) -> `StartCoreServer` -> `Api.StartAsync` -> `ResultForwarder.Start`, `Presence.Start`,
  `TelemetryForwarder.Start` -> redirector if `HostRedirectorInstance` -> in-process `GameServerProvider`
  if `StartLocalGameServerProvider` (subscribes `GameServerEvents.PlayStarted` and `Observers.NoteHello`,
  sets `Slots.RelaysAlive`) -> `Slots.DrainStarted += GameManager.EndSearches`, `Slots.WatchDrain` if
  `DrainFile` is set -> NodeLink listener if `ProviderLink: NodeLink` (sets `GameServerCommunicator.Link`) ->
  `Link.ResetAllInstances([TargetProtocol])` (clears stale game servers) -> waits on all tasks.
- Redirector: `Blaze3.CreateBlazeServer("RedirectorServer", ListenIp:42124, cert)` with only
  `RedirectorComponent`. The certificate (`CertPath`, `CertPassword`) is loaded if present; failure is only
  logged (the Xbox client reaches the redirector over XLSP without SSL).
- `StartCoreServer` registers components in this order: `UtilComponent`, `AuthenticationComponent`,
  `UserSessionsComponent`, `RoomsComponent`, `MessagingComponent`, `CensusDataComponent`,
  `AssociationListsComponent`, `ClubsComponent`, `PlaygroupsComponent`, `StatsComponent`, `GameManager`,
  `GameReportingComponent`, `GameReportingLegacyComponent`, `LeagueComponent`, `SeasonalPlayComponent`,
  `SportsSeasonsComponent`, `SportsCupsComponent`, `OsdkTournamentsComponent`, `NewsComponent`,
  `SurveyComponent`, `OSDKSettingsComponent` and `OsdkOnlinePassComponent` (both from
  ZamboniCommonComponents, no local file), `TickerComponent`, and (only with a database and a successful
  `UltimateTeamHost.Start`) `ZamboniUltimateTeam.CardHouseComponent`.
- TDF registration gotcha: every `[TdfStruct]` / `TdfUnion` type in all loaded assemblies is registered up
  front (log line "N TDF types registered"). Reason in the code: `TdfFactory` registers a type on its first
  decode, and two simultaneous first decodes raced so one request decoded empty (two players signing in at
  once -> ERR_SYSTEM). The report types (`Report`, `ClubReportVersusGame`, `CustomPlayerReportVersusGame`,
  `ClubReportSoGame`, `CustomPlayerReportSoGame`, `ClubReportOtpGame`, `CustomPlayerReportOtpLeagueGame`)
  are registered explicitly first.
- `config.OnError` logs "command failed" for any RPC that threw (the client then gets `ERR_SYSTEM`).
- Console `status` prints players, queued players and games (`ServerManager`).

## ZamboniConfig.cs (every setting)

Loaded from `zamboni-config.yml` in the working directory (key = property name). `LogLevel` is an NLog level
name. Keys not in the file keep the defaults below.

| Key | Default | Meaning |
|---|---|---|
| `CoreServerIp` | `auto` | Address given to clients; becomes `Program.GameServerIp`. `auto` = look up the public IP. |
| `CoreServerPort` | 16767 | Core server TCP port. Slots: 16767 (a) / 16768 (b). |
| `ListenIp` | `0.0.0.0` | Bind address of core and redirector (a loopback address such as 127.0.0.20 lets a second local server run). |
| `LogLevel` | `Debug` | NLog minimum level. |
| `DatabaseConnectionString` | `Host=localhost;Port=5432;...;Database=zamboni` (placeholder credentials in source) | PostgreSQL. Unreachable = database off ("Gamedata wont be saved"); HUT and clubs need it. |
| `HostRedirectorInstance` | true | Run the redirector in this process. Slots set false. |
| `ApiServerIdentifier` | `nhl14` | Path prefix of the HTTP API (`/<id>/status`). |
| `ApiServerPort` | `"8082"` (a string) | API port. Slots: a 8082, b 8083. |
| `CertPath`, `CertPassword` | `gosredirector_mod.pfx`, placeholder | Redirector certificate (optional on Xbox). |
| `TargetProtocol` | `NHL16_1.00` | Game protocol version passed to `ResetAllInstances` at start. |
| `StartLocalGameServerProvider` | false | Start the in-process `ZamboniGameServerProvider` (relays on this host). Production/staging configs set true. |
| `CoreServerZProtocolPort` | 3939 | TCP port Blaze listens on for provider callbacks (`PlayerLeavingCommand`); also sent in `ReserveRequest`. Slot b: 3941. |
| `ProviderLink` | `ZProtocol` | `ZProtocol` or `NodeLink`: how games reach game servers. |
| `NodeLinkPort` | 3940 | NodeLink listener port. |
| `NodeKeysFile` | `node-keys.txt` | Lines `<node id> <64 hex key>` (secret; `#` comments and blank lines allowed). |
| `Slot` | `""` | `a`/`b`: sent as header `X-Blaze-Slot` to the match server, in presence, in log file names. Empty = no slots. |
| `DrainFile` | `""` | While this file exists the server drains (see Slots). Empty = never. |
| `DrainMaxMinutes` | 180 | Drain exits after at most this many minutes. |
| `RedirectorOnly` | false | Run only the redirector. |
| `RedirectTargetFile` | `""` | File with `16768` or `ip:16768`; read on every redirect. |
| `GameServerProviders` | one entry `this`: `Ip: auto`, `PingSitePort: 17502`, `ZProtocolPort: 3737` | Map ping-site alias -> provider (`GameServerProviderConfig`: `Ip`, `PingSitePort`, `ZProtocolPort`). Used in `preAuth` (QoS ping sites) and to find the provider for a creator's `mBestPingSiteAlias`. Slots give each its own `ZProtocolPort` (3737/3738). |
| `Config` | `{OSDK_MAX_PER_OTP_SIDE: "6"}` | String map returned by `fetchClientConfig` (merged with built-in club keys; the file's values win). |
| `ZamboniTopology` | `PeerHosted` | Topology for head-to-head games. Team Play/EASHL ask for Dedicated themselves. |
| `VersusOnGameServer` | true | Every online game (any `OSDK_gameMode`: Versus in all its forms, the Online Shootout, HUT, Play a Friend and its co-op) on a dedicated game server, matchmade or made with `createGame` (`GameManager.OnGameServer`). The 2-player comm then needs the Versus repeat (on by default; `NHL_VERSUS_REPEAT=0` turns it off) (`online/client/netplay/versus_repeat.cpp`) to avoid waiting on a late input; never mix in one game. Off: they use `ZamboniTopology`. |
| `PeerWhenFaster` | true | Two-player games with a player far from the server (`PeerFarMs`) play peer hosted. A matched head-to-head pair (one host, one guest, no more) is probed first (`GameManager.PeerIfFar`, `ResultForwarder.PeerProbe` -> match server `POST /api/server/peer-probe`, up to ~3 s; once more when a far pair got no direct answer): peer hosted when either is far and the direct round trip is no more than the two round trips to the tunnel together; else, or when the probe can't run (no match server, a game without a direct socket, no answer), the game server. Logs `match: A vs B: direct N ms, server a/b ms, far F, regions EU/EU -> peer hosted\|game server`. A two-player game made with `createGame` (a lobby, Play a Friend) is not probed: nobody knows who will join, and the host's game refuses a change of topology later (two copies, 2026-12-22: it leaves or destroys the game). Its host's own distance decides (Rust server only): the connection's lowest TCP round trip (`net/conn.rs` `Conn::ping`, Linux). Logs `NAME: N ms from the server, far F -> peer hosted`. When the second player joins such a lobby, `open_direct_path` runs the same probe in the background: only a probe makes the two games use their direct path, without it their traffic goes through the tunnel. So a near host's lobby stays on the server when a far player joins it. All of it only within `PeerOnlyOutsideNorthAmerica`. |
| `PeerOnlyOutsideNorthAmerica` | true | A two-player game is peer hosted only when both players are known to be outside North America; with either in it, or of unknown region, it plays on the game server whatever the pings (a peer hosted match between two North American players felt worse than the server at a lower ping). See "Players' regions" below. Off: only the pings decide. |
| `IpRegionsFile` | `""` | A region table read at start in place of the built-in one (same format). One that can't be read is an error in the log and leaves every region unknown: every match on the game server. |
| `PeerFarMs` | 60 | The round trip to the server, in ms, from which a player counts as far. Players matched 2026-12-12 to 22: most of North America 10-50, its far coast 60-80, Europe 90-130. Replaced `PeerMarginMs` on 2026-12-22. Rigs set 0 to force peer hosted (`RINKSIDE_PEER_FAR_MS`). |
| `TestPingMs` | -1 | Rust, rigs and checks: every player's ping for `createGame` (-1: measured; only Linux can) (`RINKSIDE_TEST_PING_MS`). |
| `Telemetry` | true | Forward relay/game telemetry (needs match server URL and key). |
| `MatchServerUrl`, `MatchServerKey` | `""` | Match server base URL and `X-Server-Key`. Empty = no results, presence, telemetry, verification. |
| `ResultRetries` | true | Retry result posts with backoff. |
| `ResultQueuePath` | `result-queue` | Folder for pending posts (empty = memory only). |
| `GameReportTrust` | `Log` | `Off` / `Log` / `Enforce` (see Reports). |
| `RequireVerifiedPlayers` | false | Sign-in only for games the match server verified (`/api/server/verify`); the name becomes the account name. |
| `RejectReservedNames` | true | Names starting with `@` refused (kept for observers). |
| `ObserverKey` | `""` | Key for `POST /<id>/observers` (`X-Observer-Key`) and for the relays (`NHL_DEDICATED_OBSERVER_KEY`). Empty = no observers. |
| `MaxObserversPerGame` | 50 | Cap; the mint answers 429 past it. |
| `ObserverAliasSlot` | false | Observer takes game index 12 instead of the last slot (needs the alias hooks in the game; see [../online/spectating.md](../online/spectating.md)). |
| `EnforceGameManagerRoles` | false | Also refuse a member's GameManager call that `BlazePolicy` keeps for the host or admins (else only log `gm-auth ... action=logged`). A caller outside the game (`not-member`) is always refused, and one that never signed in gets `ERR_AUTHENTICATION_REQUIRED`, whatever this says. |
| `RefuseInGameJoins` | false | Refuse `joinGame` into an `IN_GAME` game (always logs `ingame-join ... outcome=`). |
| `RollBackFailedJoins` | true | A failed join takes the player out again (`GameJoin`). |
| `NewsTitle`, `NewsText`, `HutNewsText` | "RinkSide", welcome text, HUT text | The loading screen's What's New page. Empty `NewsText` = none. |
| `PatchNotesUrl` | GitHub's latest release of rinkside15/Rinkside | Rust server only: the release whose notes go under `NewsText` (see `NewsComponent`). Empty = none. |
| `HutSandboxCredits` | 0 (9,999,999 before 2026-11-27) | > 0: HUT sandbox, every club always has this many credits (Online Seasons still count; their coin rewards are moot). 0 = the real economy. A slot's `zamboni-config.yml` that names the key keeps its value. |
| `HutMinimumCredits` | 0 | Floor of credits (0 = off). |
| `HutStartingCredits` | 1000 (ZamboniUltimateTeam's, from 2026-12-21; 0 from 2026-11-28; 20000 before) | A new club's credits (a player's first club only). `HutWinCredits` / `HutDrawCredits` / `HutLossCredits` are unused since 2026-11-28 (kept so old ymls load): a game pays its Game Awards total (`hut-config.yml` `Awards`, [zamboni-hut.md](zamboni-hut.md)), an online one 1.5x that (`Values[1]` 150; the client shows and sends the online amount). |
| `TickerMessages` | two Discord/stats lines | Ticker lines. |

Environment variables read by this server: `NHL_DEDICATED_OBSERVER_KEY` (observer key shared with relays),
`NHL_TEST_CORE_HOST` (`RedirectorComponent`: forces the address handed to every client; test rigs, e.g.
through a delaying proxy), `NHL_TEST_PERIOD_LENGTH` (`ServerGame`: forces every game's `PeriodLength` in
minutes; test rigs only). Units also set `DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1`.

`game-server-provider-config.yml` is read by `online/zamboni/ZamboniGameServerProvider` (not by this
project) from the same working directory. Keys: `MatchmakingServers` (IPs allowed to call the provider; the
C# default is a hardcoded external IP plus 127.0.0.1, the setup scripts write `127.0.0.1`), `PublicIp`
(`auto`), `ZProtocolPort` (3737), `PortRangeStart`/`PortRangeEnd` (17600/17700), `RelayHosts` (relay processes the matches share; default one for each CPU
on Linux, 0 = a process for each match, the default elsewhere), `MatchServerUrl`/
`MatchServerKey` (provider telemetry). Production slots: a 17600-17800, b 17800-18000 (ZProtocol 3737/3738);
staging uses 17600-17610 and 17610-17620 (see `tools/deploy/staging/compose.yml`). More in [zamboni.md](zamboni.md).
Two classes are both called `GameServerProviderConfig`: `online/blazeserver/GameServerProviderConfig.cs` (a
ping-site entry inside `zamboni-config.yml`) and the provider project's (the separate YAML file).

## Slots.cs and the redirector (blue/green)

Why: deploys must never end a match. Two Blaze processes (slots `a`, `b`) run from separate folders; the
redirector hands new sign-ins to the active slot; the old slot "drains".

- **Active slot:** a file (`slots/active`) containing the active core port (`16767` = a, `16768` = b) or
  `ip:port`. `RedirectorComponent.GetServerInstanceAsync` calls `Slots.RedirectTarget(RedirectTargetFile)` on
  **every** redirect (switching needs no restart); unreadable or invalid -> logs and answers with this
  server's own `CoreServerPort`. Host in the answer: `target.Ip`, else `CoreServerHost`: a client on loopback
  or a LAN (10/8, 172.16/12, 192.168/16) gets the address it reached the redirector on; others get
  `Program.GameServerIp`. `NHL_TEST_CORE_HOST` overrides `CoreServerHost` (so it applies only when the target file
  gives no IP). Response has `mSecure = false`.
- **Drain:** `Slots.WatchDrain(file, maxMinutes)` checks about once a second (`Slots.Tick`). The file
  appearing starts the drain: `Draining = true`, `DrainStarted` fires (`GameManager.EndSearches` ends waiting
  searches with `SESSION_TERMINATED`), `GameManager.OnTimedEvent` stops pairing. While draining,
  `Slots.RefuseNewGame` throws `GAMEMANAGER_ERR_GAME_PROTOCOL_VERSION_MISMATCH` for `createGame`, `joinGame`,
  `startMatchmaking`, `resetDedicatedServer`; the client shows "Client version and server version out of sync,
  please update your game" (`online/client/network/version_refusal.cpp` per the deploy README). The process exits with
  code 0 when nothing is left (games, relays via `Slots.RelaysAlive`, `ResultQueue.Waiting`) or
  `DrainMaxMinutes` after the file appeared. Removing the file stops the drain (rollback does this).
  systemd/compose `Restart=on-failure` leaves an exit-0 slot down.
- **Outdated games:** the presence reply from the match server lists names under `"outdated"`
  (`Slots.SetOutdated`). Those players are refused new games with the same error, and
  `Presence.SignOutListed` signs them out (a `NotifyUserSessionDisconnected` with `DUPLICATE_LOGIN`, then
  the connection is closed 2 s later) unless they are `IN_GAME`.
  Rust Blaze also refuses to let anyone join or be matched into a game that has an outdated member
  (`outdated_member` in `components/game_manager.rs`, used by `joinGame` and the matchmaking open-game fill;
  log `<name>: joinGame <id> refused (member <old> is outdated)`). A player who stays in a match across a
  release is not signed out until it ends, so without this his game stayed open to updated players, a mixed
  lobby. Conformance `outdated` section: "joining a match whose host is outdated is refused".
- **Admin bans and chat mutes:** the same reply lists `"chat_muted"` and `"banned"` (lower-case names; the match
  server's `Moderation`, see [matchserver.md](matchserver.md)), kept in `Moderation.cs` (Rust: `Server.chat_muted`,
  `Server.banned`, set in `state/presence.rs` `listed`). A reply without them mutes and bans nobody. The lists
  refresh with every presence answer, so a change reaches Blaze within about 20 s. Banned players are signed out
  like outdated ones (log line `<name>: signed out, the account is banned`), once out of an `IN_GAME` game; the
  match server refuses their next sign-in (`/api/server/verify`). Chat mutes: see `MessagingComponent.cs` below.
- `Slots.UpdateMessage` ("Update ready: finish your match, then restart RinkSide") is put first in the ticker
  (`TickerComponent.Messages`) when draining or when the player is outdated.
- `Slots.MatchServerHttp(timeout, slot)` makes the `HttpClient` used for match server calls (header `X-Blaze-Slot`).
- Per-slot settings (done by `setup.sh` `slot_config` and staging `install.sh`): `Slot`, `CoreServerPort`,
  `ApiServerPort`, `CoreServerZProtocolPort` (3939/3941), `HostRedirectorInstance: false`, `DrainFile`,
  `GameServerProviders.this.ZProtocolPort` (3737/3738) and the provider config's `PortRangeStart/End`.
  Redirector config: `RedirectorOnly: true`, `RedirectTargetFile`.
- Deploy mechanics (health check, rollback, refusal while the idle slot drains) are in `tools/deploy/README.md`
  and [../workflows/deploy-and-operations.md](../workflows/deploy-and-operations.md). `blaze_deploy.sh` calls
  the new slot healthy when `GET http://127.0.0.1:<apiport>/<ApiServerIdentifier>/status` answers and the match
  server's presence record for the slot is newer than the drain-file removal and reports `draining` false.

## Core model classes

- `ServerManager.cs` (static): `ServerPlayers` (by account id), `QueuedPlayers`, `ServerGames`, plus indexes by
  Blaze connection id and by name. `AddServerPlayer` drops an old session of the same name/id ("logged in
  again"), notifies `UserSessions` (authenticated/added/extended data) and calls `ClubsComponent.PlayerLoggedIn`.
  `ForgetPlayer` (disconnect or new login) removes the player from queue and every game (`GamesOf`, `RemoveGameParticipant`),
  `Observers`, playgroups, rooms, game lists. `SetUserGame` puts the game into the player's session
  `BlazeObjectIdList` (so lobby rooms can offer "Join Session"). `GetServerGame(player)` checks the player's
  `Games` set against real membership.
- `ServerPlayer.cs`: connection, `UserIdentification`, `ExtendedData`, `SessionInfo`, `Observer` ticket, `Games`;
  `ToReplicatedGamePlayer` builds the roster entry (slot, name, `ACTIVE_CONNECTING`, optional address).
- `QueuedPlayer.cs`: one matchmaking search (`MatchmakingSessionId` counter, `Companions` from the playgroup id
  in `mGroupId`, only when the searcher is one of the group's members; `Size`).
- `GameJoin.cs` `GameJoin.AddAsync`: the join transaction (add member, add roster entry under a lock so two joiners
  cannot take the same slot (master #110), reserve the slot at the game server, roll back on failure).
- `Util.cs`: IP <-> uint helpers, `TimeNow()` (unix seconds).
- `BlazePolicy.cs`: pure rules; null = allowed, else a reason string: `HostOnly`, `RemovePlayer`, `PlayerAttributes`, `MeshReport`,
  `Privileged` (admin, topology host or platform host), `IsReservedName` (`@`), `DigitsOnly` (sanitize attribute
  values in logs). "Security fix N" comments refer to `documentation/archive/netcode-plan-detail.md`.

## GameManager (Components/Blaze/GameManager.cs) and ServerGame.cs

`GameManager : GameManagerBase.Server` (component id 4). A static 5 s timer, `OnTimedEvent`, pairs searches.

**Matchmaking.** `StartMatchmakingAsync` refuses observers and (`Slots.RefuseNewGame`) draining/outdated, leaves the
current game, creates a `QueuedPlayer`. `OnTimedEvent` (skipped while draining or when the queue is empty) runs
`JoinOpenGames` first (an open lobby of the same mode with room: `IsOpenFor`), then groups the queue by
`MatchRules = OSDK_gameMode, OSDK_rosterVersion, ClubRules, ClubIDPractice` (same roster version is mandatory:
different rosters desync a lockstep game). It pairs two searches (EASHL clubs: different `OSDK_clubIdInverse`; an
EASHL practice with `ClubIDPractice` takes every searching member into one game), drops disconnected searches, and
`SendToMatchMakingGame` creates the game (`ServerGame.CreateAsync(creator, StartMatchmakingRequest, topology)`),
adds the host, waits 1 s, adds the second player, then companions (group members), then any others.
**Away players in Versus.** When a matchmade Versus game (mode 1, 2 players) splits before the match (team select,
`INITIALIZING`/`PRE_GAME`), `ServerGame.NoteTeamSelectSplit` marks the player left behind (`ServerPlayer.LeftInTeamSelectAt`):
the other player when someone leaves on their own (Back, a new search, a closed game), the dropped player when the other's
link report (`PLAYER_CONN_LOST`) or a kick removed them. A host left alone stays in Select Teams ("Waiting for Opponent")
and matchmaking filled its lobby again; a guest whose host backed out gets "Your opponent has left the match." (OK), but on
prod the guest left behind after the host's link report searched again about 5 s later. Either way a player away from the
controller was matched with one opponent after another. `RefuseSearchAfterSplit` refuses a marked player's next mode-1 search
once if it comes within 30 s (`GAMEMANAGER_ERR_MATCHMAKING_NO_JOINABLE_GAMES`: the game shows "No opponents found..." with
Browse / Create Game Session / Cancel and stays there); the search after that is taken. `IsOpenFor` fills no lobby with a
marked player in it. Tests: `tools/tests/test_versus_afk.ps1` (stand-in players), `tools/e2e/versus_afk_queue.ps1` (game copies).
**HUT searches never fill an open game** (`matchmaking.rs` `open_for`, mode 6): a match whose opponent left, or a lobby
opened for a friend, cannot take a searcher's team, and the searcher gets "An error has occurred transferring your Hockey
Ultimate Team info to your opponent" (production, 2026-12-14 to 24: 37 of 37 failed, one idle host turning away every HUT
search). Two HUT searches are paired with each other; a friend still gets in with `joinGame`. Test: the Blaze harness's
"HUT searches".
A game holds the seats of the players a search is bringing in (`Game.expected`) until they are in or given up: a
third search used to be put into a pair's game before its second player was (seen when the 5 s matching tick fell
between the two joins), who then got GAME_FULL.

A search whose game cannot be made or joined (`SendToMatchMakingGame`, `JoinOpenGame` throwing) is told
`SESSION_TERMINATED` (`SearchFailed`) unless its player got into the game; a rule named twice, unnamed or without a
value is skipped when the game's attributes are built (`ToStringDictionary`).

**Practice alone (Rust only).** A practice search with nobody of its club beside it in the queue gets a game of its
own at the second 5 s pass that finds it alone (`match: <name> practices alone`). The side select locks a practice
about 5 s after it is made, so a game at the first pass could split club mates who started together. A search that
comes before the lock joins it as an open game; a later one gets its own. A practice has 4 places at least
(`PRACTICE_PLACES`): it asks for one per player, and the relay takes a game of 2 for a head-to-head match, which it
does not start with one player ("You have lost your connection to the other player(s)") and ends when either leaves.
The C# server still waits for a second player. The game's own minimums of 2 are lifted by the menu patches
([ui-scripts-and-assets.md](../re/ui-scripts-and-assets.md), Club practice with one player), and the match needs the
game's `online/client/match/solo_practice.cpp`, so the server and the game go out before the roster pack that carries
the menus. Tests: the Blaze harness's "practice searches",
`tools/e2e/club_3v3.ps1 -Practice 1`.
`CancelMatchmakingAsync` removes the search and sends `SESSION_TERMINATED`; with no search queued (already matched,
drained or refused) it answers `GAMEMANAGER_ERR_UNKNOWN_MATCHMAKING_SESSION_ID`. `TopologyFor`: Dedicated if the search
asked `CLIENT_SERVER_DEDICATED` with capacity > 2, or `OnGameServer` (`VersusOnGameServer` and any OSDK game mode),
else `ZamboniTopology`. No provider instance for a Relayed/Dedicated game: `ServerGame.CreateAsync` makes it peer hosted
(topology, host slot 0, the creator's address; logs `game N: no game server instance, peer hosted by X`; before 2026-12-11
the data stayed dedicated and a Play a Friend creator waited forever). `SendToMatchMakingGame` then asks `PeerIfFar` for a head-to-head pair (`HeadToHead`: not
the team modes' dedicated search, no third searcher), which may turn it peer hosted (`PeerWhenFaster`).

**Players' regions** (`state/regions.rs`, C# `Regions.cs`; `PeerOnlyOutsideNorthAmerica`). A player's region is looked up
from the address its game's Blaze connection comes from, the same address the match server has just matched with the
account's tunnel registration at sign-in (`RequireVerifiedPlayers`, `/api/server/verify`); games connect to Blaze directly, not through
Caddy or the tunnel. The table is built into both servers: `online/rust/crates/blazeserver/data/ip-regions.txt` (148,000
runs of IPv4 addresses, 1.7 MB), so no address is sent anywhere. Regions: NA (US, Canada, Mexico, and also Central America, the
Caribbean, Bermuda and Greenland, whose way to the server, in eastern North America, is a North American one), EU, AS, AF, SA, OC (with
Guam and the other Pacific US territories; Hawaii is NA). Unknown (`?`): private, loopback and carrier-grade NAT addresses, IPv6, addresses the data does not list.
- Source: `user-country` of [ip-location-db](https://github.com/sapics/ip-location-db), rebuilt daily from the
  registries' and networks' published files, PDDL 1.0 (free to redistribute, no attribution needed). Refresh every few
  months: `python tools/content/ip_regions.py` (checks the published SHA-256), then rebuild and deploy Blaze, or put the file
  on the server and name it in `IpRegionsFile`. `--look <address>` tells an address's region. The date is in the file's first line.
- Wrong for a player behind a VPN (the VPN's country counts) and for addresses that moved since the table was made. Against
  DB-IP's free table on 2026-12-29, 1.4% of the addresses DB-IP puts in North America are elsewhere in ours.
- Matched pair (Versus, Shootout, HUT): `peer_if_far` / `PeerIfFar` checks both regions before it probes. Logs
  `match: A vs B: regions NA/EU, peer hosted only outside North America -> game server`; the probe's own lines name the regions too.
- `createGame` (Play a Friend, private and league lobbies): always the game server, since who joins is not known and the topology
  can't change later. Two friends in Europe therefore play a private lobby on the server. Logs `NAME: region EU, N ms from the
  server, far F -> game server (the opponent's region is not known yet)` where the host's distance would have made it peer hosted.
- A peer hosted lobby one of the two left (`region_refuses` / `RegionRefuses`): a search from someone not known to be outside North America
  is not put into it (`open_for`), and their `joinGame` gets `GAMEMANAGER_ERR_GAME_ENTRY_CRITERIA_FAILED`.
- Not covered: a game made peer hosted because no game server instance was free (else there would be no match), and
  `VersusOnGameServer: false` or `ZamboniTopology`, which are the operator's own choice for every game.
- Test: `rinkside-blaze-harness peer` ([../workflows/testing-and-rigs.md](../workflows/testing-and-rigs.md), Blaze harness).

**Direct creation.** `CreateGameAsync` (friend games; `LobbyDropInSettings` adds `Ranked` to a mode-3 session with
`ClubRules=1` and no practice club, because the game runs its drop-in setup only for ranked games with club rules
(`nhlsideselectscreen`, per the code comment)); `ResetDedicatedServerAsync` (always `Dedicated`; used by the EASHL
club lobby / Team Play host; the creator is told `ResetServerReason`). Both first run `LeagueGameRules`: a mode-3
game with a GM Connected league (`MudCompetitionId` not 0) gets `ClubRules=0` (was `1`) and `Ejections=1` (was `0`),
so it plays as the game makes it (league team, Club Rules off, standard penalties) instead of taking the Create Game
Session defaults RinkSide gives lobby sessions (`online/client/lobby/session_settings.cpp`).

**Joining.** `JoinGameAsync`: an observer-ticket session joins its ticket's game; otherwise find the game by id, then
`FindByInviter` (friend invite via `request.mUser`; a website Watch has external id high half `0x52535750`
"RSWP" with the game id in the low half), then `FindByXnetSession` (part of the host's XNKID). A caller not in a game
that joins a `Spectatable` game spectates (`Spectate`). Else `RefuseNewGame`, optional `RefuseInGameJoins`, protocol
string must match (`GAME_PROTOCOL_VERSION_MISMATCH`), `HasSpaceForPlayer` (`GAME_FULL`), `AddGameParticipant`.
A player is in one game at a time: `createGame`, `resetDedicatedServer` and a `joinGame` that passes its checks first
take the caller out of any other game (`LeaveCurrentGames`, `PLAYER_LEFT`), as `startMatchmaking` does.

**Who may change a game.** `SignedIn`: `RemovePlayer`, `UpdateMeshConnection`, `SetPlayerAttributes` and the host-only
calls (`CheckHostOnly`) answer `ERR_AUTHENTICATION_REQUIRED` to a connection that never signed in. `Refused` always
refuses a caller outside the game (`not-member`); a member's call kept for the host or admins (`not-admin`, `not-host`,
a kick) is refused only with `EnforceGameManagerRoles`, else logged. A `RemovePlayer` for a player already out of the
game is answered with its `NotifyPlayerRemoved` and nothing else. `SetPlayerAttributes` follows
`BlazePolicy.PlayerAttributes` (own entry; another's for the host or an admin). A player removed by another player's
`RemovePlayer` during play is not charged a forfeit (`RemoveGameParticipant(..., kicked: true)`). `DestroyGameList`
removes only the caller's own list; a player keeps at most `MaxListsPerPlayer` (16) lists, the oldest going first.

**Other RPCs.** `FinalizeGameCreationAsync` / `UpdateGameSessionAsync` (store Xbox session `mXnetNonce` /
`mXnetSession`, broadcast `GameSessionUpdated`); `AdvanceGameStateAsync` (state change, `ServerGame.NoteState`,
`InGameSince` / `MatchStartedAt` / `LastPlayedSeconds`, notify, refresh game lists); `SetGameSettingsAsync` (notes
lobby settings; observers are told settings with all `OpenTo*` flags set); `SetPlayerAttributesAsync` (keeps the
server-set `RS_displayName` / `RS_nameColor` / `RS_nameGlow`); `UpdateMeshConnectionAsync` (`CONNECTED` -> player
state `ACTIVE_CONNECTED` plus join-completed; `ESTABLISHING_CONNECTION`; `DISCONNECTED` -> remove the player, except
on Dedicated games where another player's failed link is ignored); `RemovePlayerAsync` (leave/kick, authorized by
`BlazePolicy.RemovePlayer`); game lists (`GetGameListSubscriptionAsync`, `DestroyGameListAsync`; the SDK declares no
response for `getUserSetGameListSubscription`, so `ZamboniCoreServer.UserSetGameListAsync` answers it via
`GameManager.SubscribeUserSet`). Game lists use `GameList`, filter `Matches` (open/joinable, protocol,
`OSDK_matchExact` rules; room lists show games of room members; observers see only their game) and
`UpdateGameLobbies` batches updates to one pass per 100 ms (`LobbyPassDelayMs`). Browser entries mark spectatable
in-progress games with `RSLIVE`, `RSMODE`, `RSWCH` (`ListedAttributes`). Team Play games (mode 3 or 5) get a
`band` attribute (`Arcade` for Arcade Drop-In, `3v3` when `Skaters=3`, otherwise `5v5`) for the room screen's format label; the client side is
`tools/content/ui_patch.py`, which patches `room.big`'s member row `txtSkillLevel` field. `IsThreeOnThree` (mode 3, `ClubRules=1`,
`Skaters=3` or `33`, or a club game: mode 5, `Skaters=3`) caps the game at 8 players (`ThreeOnThreePlayers`, enforced in `ServerGame.PlayerCapacity`; client side
in `online/client/match/three_on_three.cpp`).

**Arcade Threes** is a Drop-In session with mode 3, `ClubRules=1`, `Skaters=33` and no club practice ID.
It has three-minute periods and a fixed eight-player limit. The browser and presence report that
limit even when the original request reserved more slots. See [EASHL 3 on 3](../online/eashl-3v3.md).

**EASHL club searches: 5v5 or 3v3** (`IsClubThreeOnThree`; Rust `matchmaking.rs` `club_three_on_three`). A mode 5 search whose
first `Skaters` value is `3` is 3v3; `5`, `abstain` or no rule (older games) is 5v5. Searches pair only within a
format, still two different clubs; no other mode is grouped by `Skaters`. A matchmade 3v3 game has `Skaters=3`, 8
places (whatever size the search asks) and a 5v5 club game's period length (`PeriodLength=5`); a 5v5 one is as
before (`Skaters`, when asked, is `5`). A 3v3 search by a party of more than 4 is refused with
`GAMEMANAGER_ERR_MATCHMAKING_NO_JOINABLE_GAMES`, as a search after a team select split is, and logged. The live format
change (Rust `messaging.rs`) and the slots kept for it are for lobby sessions only. Club records and EASHL stats count
both formats alike.

`ZamboniCoreServer.cs`: logs `joinGame` and Rooms/game-browser packets at Debug (component, command, length; no body),
answers the user-set list, and forgets a player on disconnect (`BLAZESERVER_CONN_LOST`).

**ServerGame (one live game).**
- `CreateAsync`: PeerHosted needs no game server. Relayed/Dedicated call
  `GameServerCommunicator.Link.ReserveInstance`; on success it sets `Instance` (host/port) and
  `mHostNetworkAddressList` (Dedicated: an `XboxServerAddress` with site `gos-core` and service id 1161889797,
  because the Xbox client treats a dedicated server as an XLSP server and ignores a plain IP; Relayed: plain IP).
  Dedicated only: a pretend topology host / admin id `123`, `mGameState = PRE_GAME`, and game attribute
  `RSREL = host:port` (the relay's observer port; players' games send faceoff checkpoints there, see
  `documentation/online/spectating-live-join.md`). With no instance available the game silently falls back to PeerHosted.
- Constructor builds `ReplicatedGameData`: game id from `Database.GetNextGameId()` (`zamboni_game_id_seq`), UUID,
  host slot 0 (peer) or 1 (relayed/dedicated), abstained rules replaced (`AbstainedRuleValues`: `PeriodLength=5`,
  `Rules`/`Injuries`/`Fighting`/`Penalties` = 1; "abstain" read as 0 made the game clock run about 30x),
  `NHL_TEST_PERIOD_LENGTH`.
- `AddGameParticipant`: ranked Versus first fetches `RankedPlayerDisplay`; telemetry `topology` once; the join
  transaction; roster `NotifyGameSetup` to the joiner; `NotifyPlayerJoining` to the others; `ReportTrust.Note`;
  `TelemetryForwarder.Joined`.
- `RemoveParticipant`: a Versus game in play with 2 players calls `ResultForwarder.Forfeit` (timing from
  `PlayedSeconds`), unless another player's `RemovePlayer` took the leaver out (`kicked`: no forfeit, the match is
  left without a result); notifies removal; dedicated games end only when the last player leaves (or a 2-player Versus
  match loses one during play), otherwise `HandOverAdmin`; peer games end when the platform host or the last player
  leaves (`RemoveGame` destroys the instance, notifies, updates lobbies).
- `PlayedSeconds`: dedicated games under a local provider or NodeLink count from `MatchStartedAt` (puck drop, set by
  `GameServerEvents.PlayStarted`); peer games count from `IN_GAME` less `PeerLoadAndIntroSeconds = 45`.
- Observer parts: `Observers` dictionary, `PendingObservers`, `AddObserver`, `ObserverRelay`, `ObserverSlot` (last
  slot, or alias 12), the `GameEvent` log (`StateChanged` / `PlayerJoined` / `PlayerLeft`, up to 256) replayed to a
  mid-match observer, the `RSWCH` watch count attribute (pushed at most once a second by `WatchCountChanged`), and
  `RSGO=1` for a joiner into an `IN_GAME` game.
- `GetGameProtocolVersionHash`: FNV-1 hash of the protocol version string (as EA Blaze does).

### Private roster saves (Rust Blaze)

`state/private_roster.rs` handles control type `0x72737472`. Only the platform host of an invite-only
Play vs Friend or non-pro Team Play lobby can set a roster while alone. Matchmaking, leagues,
practice and public games are excluded. The host-only `RSHost` response authorizes applying the creation setting.
The server updates `OSDK_rosterVersion` and `RSRoster`, preserving the live version for Off.
The client transfers the [save directly](../online/client-online.md#private-roster-saves).
Blaze coordinates the peer probe and receives no file data.

On acceptance, `hold` reserves the guest XUID and a single invite id (prefix 0x5252). `RSLoad` counts
all outstanding reservations and loading members. While any remain, the server rejects closing
invites and advancing out of the lobby. A tagged join consumes the reservation under the game lock.
While the native save screen is open, the guest signals the host every ten seconds. The host sends
`saving` to refresh only that unclaimed reservation. The member stays pending until their client confirms
the expected version or they leave. After 100 seconds without a refresh Blaze expires unclaimed seats
and removes unverified members. A custom game has no
ordinary join, observer or mid-game join path. Run the private rosters section of the Blaze harness
conformance suite to exercise both modes, including start attempts during download and after join.

## Authentication, sessions, util

Commands that need the caller's player get it with `ServerManager.RequirePlayer(context)`: the player signed in
on that connection, or `ERR_AUTHENTICATION_REQUIRED`. A command can arrive before sign-in finished or after the
player was forgotten (disconnect, a login that failed while the database was down); prod logged 45
NullReferenceExceptions from these (2026-11-27/28). Used by `UserSettingsLoad`/`LoadAll`/`Save`, `GetAccount`,
legacy `SubmitGameReport` and the game manager's `CreateGame`, `ResetDedicatedServer`, `StartMatchmaking` and
`JoinGame`. Other handlers keep their own null handling (observers, `RemovePlayer`, `UpdateMeshConnection`).
`CancelMatchmaking` without a signed-in player returns `ERR_AUTHENTICATION_REQUIRED`; without a queued search it returns `GAMEMANAGER_ERR_UNKNOWN_MATCHMAKING_SESSION_ID`. Rig: `tools/tests/test_blaze_protocol.ps1`.

- `AuthenticationComponent.XboxLoginAsync` (the only login path): `id = xuid & 0x7FFF...`, name = `mGamerTag` (or
  `Player<id&0xFFFF>`). The XUID is a 32-bit name hash; the match server refuses a new account, rename or link
  whose XUID is another account's, so two accounts never share an id (ones that already did are logged at match
  server start). Observer path (name starts with `@` and `ObserverKey` set): refused if the account id
  belongs to a player; waits up to 10 s for the relay hello (`Observers.WaitHello`), then `Observers.TryLogin`.
  Else, with `RequireVerifiedPlayers` and a `MatchServerUrl`: `ResultForwarder.VerifiedName(xuid, ip)` (`GET
  /api/server/verify`, 4 attempts 1 s apart) and the name is replaced by the account name (`AUTH_ERR_INVALID_TOKEN`
  on failure). `RejectReservedNames`: `@` names refused (`AUTH_ERR_INVALID_PERSONA`). Then creates the
  `ServerPlayer`, `UserSessionsComponent.Remember`, `Clubs.Renamed`. The other RPCs (`GetAccount`, `HasEntitlement`,
  `Logout`, `GetTosInfo`, `ListUserEntitlements2`) return canned or empty data (`GetAccount` requires a player).
- `UserSessionsComponent`: `UpdateNetworkInfoAsync` stores address/QoS and picks the lowest-latency ping site as
  `mBestPingSiteAlias`; `SetPublicAddress` overwrites the XNADDR `inaOnline` (bytes 4..7) with the connection's
  public IPv4 (the game uses `ina` for peers on its own subnet, see `online/client/network/xnet.cpp` `XNetXnAddrToInAddr`);
  `LookupUser(s)Async` (online players, plus every player who has signed in, from `KnownUsers`, so GM Connected league
  members can be looked up by id while offline; signed-in callers only, at most `MaxLookup` (256) ids per
  `lookupUsers`, and another player's `mAddress` is left out of the answer); `UpdateHardwareFlags` (no-op).
- `KnownUsers.cs` (static): each sign-in (`AuthenticationComponent` -> `UserSessionsComponent.Remember`) is kept in
  memory and in PostgreSQL table `known_users` (`blaze_id` PK, `xuid`, `name`, `seen`); `FindAsync(id)`: this server's
  sign-ins, then the table, then the match server's accounts (`ResultForwarder.AccountName` ->
  `GET /api/server/name`, 3 s, one try), which it stores, so a member who never signed in since the table began is
  still named; the write runs off the sign-in (`Task.Run`). An id nobody can name is remembered as a miss for a
  minute (`Misses`, cleared whole past 100,000). `LookupUser(s)Async` await it. Without it a restart or slot switch forgot offline league members,
  and the game's member lookup (`sub_83143C28`: any id it cannot resolve calls the failure callback `sub_831F6388`)
  showed "server not available" when loading a GM Connected league. Test: `tools/tests/test_known_users.ps1 -PgBin <pg bin>`.
- `UtilComponent`: `PreAuthAsync` returns component ids `1,4,5,7,9,10,11,12,13,15,21,25,28,2249,2250,2251,2262,2268,30722`,
  config (`connIdleTimeout 120s`, `pingPeriod 20s`, ...), service names `nhl-2016-xbl2`, platform `xenon`, persona
  namespace `cem_ea_id`, QoS ping sites from `GameServerProviders` plus a bandwidth ping site `qos` (`GameServerIp:17502`),
  `mServiceId 1161889797`. `PostAuthAsync` (telemetry server `GameServerIp:6767`, ticker `:6776`, telemetry opt-out;
  no server for those ports exists in this repo (inferred)), `PingAsync`, `UserSettings*` (database; default
  `skproglevel` / `glproglevel` = "17", see below; `FirstTimeFlag` never saved), `FetchClientConfigAsync` (adds `OSDK_CLUBS_*`
  region keys, `OSDK_CLUBS_MIN_USERS_FOR_GAME=1`, `OSDK_OTP_ROOM_CAT_ID`), `LocalizeStringsAsync` (welcome-back strings
  "Welcome to RinkSide"; the client's patched screen shows the body's last sentence ` Join us on Discord: <link>` as its
  own DISCORD row (with REPORT ISSUE and SPREAD THE WORD rows from the client), so keep that wording, see `WithWelcomeScreen` in documentation/re/ui-scripts-and-assets.md), `FilterForProfanityAsync` (passes everything), `SetClientMetrics` (no-op).

### EASHL pro level (`skproglevel`, `glproglevel`)

The pro level a player reached (skater, goalie) is a user setting the game reads at sign-in and saves itself. It counts
down: 17 is a new pro, 0 the top (Performance Tracker card: Amateur 1 ... Pro 3 = 9 ...). The game works out the level
from the EASHL stat groups (`EashlStats.cs`: games, wins, grades), levels the pro up one step at a time while the
requirements are met (`sub_82A89E00` at the hub, `sub_82A83B20` after a match, `sub_82959A60` per step) and saves the
new number with `userSettingsSave` (`sub_82943698` saves only a lower one). A saved level better than the stats is
reported as "LvlCht" and kept (`sub_8295D440`). With no saved level the game skips all of this, so `UserSettingsLoadAsync`
answers 17 for a player who has none. Saving needs the database. A level-up adds attribute XP and opens Hockey Shop
items, both overridden on the client (`shared/gameplay/pro_unlocks.cpp`: XP stays 2500 per category).
Test switches: `RINKSIDE_TEST_PROGLEVEL=<n>` (every player gets that level), `RINKSIDE_TEST_STATS="Group:index=value,...;..."`
(those stat values for every player, `EashlStats.TestOverride`).

### EASHL player level (`EashlStats.Level`, `EashlLevelSince`)

One level per player, 1 to 100, for skater and goalie games alike (like the newer NHL games' single
player level; not the game's own pro level above, which stays as it is). It is not stored: the
Team Play line's query adds up each counted game's XP (the same finished team games as the line:
`post` set, not quit or disconnected, played to the end; in the Rust port a forfeit's vote too), only
for reports whose `created_at` is at or after `EashlLevelSince` (zamboni-config.yml, UTC date or date
and time, default `2026-12-13`, the release day of levels (v0.33.2); everyone started at level 1). Not a
date: no game gives XP (warning in the log).

XP per game: 100 for playing it, 50 for a win (`swin`, a goalie's `gwin`), the Club Rules overall grade
(`sovr`, a goalie's `govr`, clamped to 0..100), and up to 100 for what the player did (a skater:
goal 15, assist 10, hit 2; a goalie: save 1, shutout 25). At most 350. Level L to L+1 takes
`400 + 20 (L - 1)` XP: level 2 after about 2 games, level 50 at 43,120 XP, level 100 at 136,620 XP (some
650 games). `/players/<name>/otp` answers `level`, `level_xp` (XP into the level), `level_next` (what
the level takes, 0 at 100), `xp` (the total), and the latest counted game's breakdown for the post-match
level card: `last_game` (its id, 0 for none) and `last_xp_game`, `last_xp_win`, `last_xp_grade`, `last_xp_stats`. The Rust port (`eashl_stats.rs` `level`,
`EashlLevelSince` in config.rs) has the same rules. Shown in the game on the lobby player card's LVL,
the scorer card's badge and the F1 menu's Profile tab (renderer.md 7, `online/client/ui/nhl_level_badge.h`).
Rig: `otp_card.ps1` (`-ServerOnly` for both servers) checks Player1 at level 3, 235 of 440 XP.

**A match every opponent left** (Rust port, `state/walkover.rs`). It sends no report, so the players still there get a
share of the 100 and the 50: the time played against three periods of the lobby's length times 1.5, at most 90 %.
It also counts as a game and a win in their record (the player card, and the EASHL tracker at the position they
played, `post`). Stored in `eashl_walkovers`, which the stats' query adds. Goals and other stats stay as they are, and so
do the leavers' record and a club's. Nothing after a forfeit vote (that match does send a report) or when the relay failed.
A club practice (`ClubIDPractice`, `Game::is_practice`) gives none of this, and a report from one is answered but not
stored (Rust port): it has `ClubRules=1` like a match, so club mates could collect wins and XP from it.

## Reports, results, forfeits, trust

Flow for an online game (`GameReportingComponent.SubmitGameReportAsync`): every player's game submits a report that
contains every player's line. Steps: (1) observers get an answer and nothing else; (2) `FromParticipant` (ReportTrust);
(3) EASHL games are noted in `Clubs.NoteEashlGame` and `Clubs.NoteGameReport`; (4) database insert
(`Database.InsertReport`, serialized by a semaphore; under `Enforce` only the reporter's own line); (5)
`TelemetryForwarder.Reported`; (6) `ResultForwarder.Add`; (7) HUT scores to `SportsSeasonsComponent.NoteScores`; (8)
`ResultNotification` back to the sender. `SubmitOfflineGameReportAsync` is a no-op. `GameReportingLegacyComponent`
handles the older report format (`InsertLegacyReport`, tables `*_l`).

- `ReportTrust.cs`: `ReportTrustMode {Off, Log, Enforce}`. A report counts only from a participant of its game and
  only for its own line; an EASHL club game's result needs both clubs to claim the same result (`ClubClaim`).
  `Log` (default) counts as before and logs what `Enforce` would refuse. Participant sets are kept 1 hour.
- `ReportLines.cs`: merges lines per game: `Add` (own vs foreign copies under Enforce), `Result` (home/away lines),
  `Leavers`, `LostLink` (a `DISC` on another line and no `QUIT` on its own: the link dropped for both games, nobody's
  quit), `Side`, `FillFromForeign`.
- `ResultForwarder.cs`: `Add` ignores unfinished reports, HUT (`gameType6`) and EASHL. It posts `/api/server/results`
  `{match_id, mode: ranked_versus|versus, host, guest, host_score, guest_score}` once both players' lines are present;
  match id = the game UUID (a retry counts once). Under Enforce it waits `ReportGrace` (30 s) for the other player's
  own report, then uses the opponent's copy or a forfeit. `Forfeit` / `StartForfeit` / `DecideForfeit`: wait
  `ForfeitWait` 30 s, then post `/api/server/forfeit` `{match_id, mode, quitter, opponent, elapsed, no_forfeit}`;
  `no_forfeit` is true when the game had finished (a report came that does not say a player left; the opponent's
  report flagging the quitter QUIT/DISC, whose own report never came, is not a finished game: `FlaggedByOthers` /
  `Reported`, Rust `flagged_by_others` / `reported`, kept even after the game is gone, since a host's drop ends it
  before the opponent's report comes. 2026-12-02: a ranked host dropped in the 3rd period and the W was voided), both games lost the link, both players dropped; if the game server
  failed the post is cancelled. HUT and EASHL games never start a forfeit. `ClubGame` posts `/api/server/club-game`. `IsRanked` = `Ranked` setting and
  `OSDK_gameMode == "1"`. All posts go through `ResultQueue`.
- `ServerFailures.cs`: game UUIDs whose relay or node failed: result and forfeit void, no rating change (`Fail`,
  `VoidResult`, `CancelForfeit`). Set by `GameServerEvents.ServerFailure`.
- `ResultQueue.cs`: `Post(path, key, body)` writes `<folder>/<path with / as ->-<key>.json`, e.g. `api-server-results-<uuid>.json` (atomic rename), sends with headers
  `X-Server-Key` and `Idempotency-Key` (the match UUID), retries with a doubling delay from 2 s up to 5 min until the
  match server answers (any status < 500 other than 408/429 counts as answered), then deletes the file. `Resume()`
  re-sends leftovers at start (`ResultForwarder.Start`). `Waiting` counts unsent posts (the drain waits for it). The
  body is sent with a Content-Length (the Python match server read chunked bodies as empty).
- `MatchServerClient.cs`: `Players()` reads `GET {MatchServerUrl}/api/players` (rating, record, rank, status), cached
  30 s, for leaderboards.
- `RankedPlayerDisplay.cs`: `FetchAsync` reads `/api/players/<name>` (2 s timeout) and builds the lobby label
  `Name [RANK rating]` / `[PLACEMENT p/r]` plus colour/glow, put into player attributes `RS_displayName`,
  `RS_nameColor`, `RS_nameGlow` (only ranked mode-1 games); `PreserveAttribute` stops a client overwriting them.
  Presentation only: persona and replicated player name are unchanged.

## Presence and telemetry

- `Presence.cs`: a 5 s timer refreshes room populations, then `Push` posts JSON `{players: {name: status}, rooms,
  games, slot, draining}` to `{MatchServerUrl}/api/server/presence` with `X-Server-Key` (resent at least every 20 s
  even if unchanged; observers excluded). Statuses: `In menus`, `Queue: <mode>`, `Lobby: <mode>`, `Playing <mode>`;
  modes from `ModeName` (Ranked, Versus, Team Play, EASHL Drop-In (3v3/5v5), EASHL Club (5v5), EASHL Club (3v3), HUT, Online); a club search says 3v3 too. EASHL club
  games group players by club (cached 60 s, two DB reads). The reply feeds `Slots.SetOutdated`, `Moderation.Set` and `SignOutListed`.
  `StatusOf` also feeds the leaderboard Status column.
- `TelemetryForwarder.cs`: `Start` enables `ZamboniDedicated.Telemetry.TelemetrySink` and runs a `TelemetryUploader` to
  `/api/server/telemetry` (needs `Telemetry`, URL, key). Blaze's own events (source `"blaze"`): `topology` (mode,
  topology, ranked, eashl, capacity, matchmade, protocol), `join` + `roster_order`, `leave` (reason), `end` (report and
  finish). Slots only: no names, addresses or account ids.

## Game server control

- `GameServerLink.cs`: `IGameServerLink` (`ReserveInstance`, `DestroyInstance`, `ResetAllInstances`,
  `InformPlayerJoining`), `ProviderLinkMode`, `GameServerEvents` (`PlayerLeaving(uuid, slot)` ->
  `RemoveGameParticipant(PLAYER_LEFT)`, `PlayStarted` sets `MatchStartedAt`, `ObserverHello`, `ServerFailure` ->
  `ResultForwarder.ServerFailure`), `NodeLinkProvider`.
- `GameServerCommunicator.cs` (default link, `GameServerCommunicator.Link`): ZProtocol client calls via
  `GameServerProvider.SendAsync` to the ping site's provider (`Provider(pingSite)`: unknown site -> the first).
  `ControlIp` maps the host's own public IP to loopback when a local provider runs. `Listen()` accepts the provider's
  callbacks on `CoreServerZProtocolPort` only from allowed addresses (loopback with a local provider, or the providers'
  `Ip`), and handles only `PlayerLeavingCommand`. `PlayerIp` = the player's TCP remote address (given to the relay).
- `NodeLink.cs` `NodeLinkServer` (no Blaze types, so tests compile it alone): game hosts running `rinkside-node`
  (Rust, `online/rust/crates/node`) dial in. Protocol per `documentation/servers/orchestrator-design.md` section 10. Blaze sends
  `{"t":"challenge","v":1,"nonce"}`; the node answers `hello` (`node`, `site`, `nonce`, `ports_total`, `instances`); the MAC
  is verified under that node's key from `NodeKeysFile` (`ParseKeys`); Blaze answers `welcome` (`heartbeat_ms` 1000,
  `keep` list). Frames are `<64 hex MAC> <json>\n` (max 64 KiB), MAC = HMAC-SHA256(session key, dir || seq_be64 ||
  json), session key = HMAC(node key, "rinkside-link-v1" || blaze nonce || node nonce) (`NodeLinkAuth.cs`
  `LinkChannel`; dir 1 = from node, 2 = from Blaze). No encryption: frames carry player IPs in `join`. Blaze sends
  `reserve`, `join`, `destroy`, `reset`, `heartbeat`, `revoke` (observer stream closed), `kick` (vote kick: `uuid`,
  `slot`; `NodeLinkServer.Kick`). Node frames handled:
  `result`, `heartbeat` (`in_use`, `total`, `draining`), `player_leaving`, `play_started`, `observer_hello`,
  `instance_ended` (abnormal -> failure), `alert` (logged); unknown types ignored. A node silent for `LostAfter` (5 s)
  is lost and all its games fail; on reconnect games the node no longer runs fail and the rest are kept, except a
  game whose `Reserve` is still waiting (it fails over by itself). `Reserve`
  placement: a node on the creator's best ping site first, then the emptiest; full or draining nodes skipped; answers
  `ok` / `no_capacity` / `error` with host and port; `ReplyTimeout` 10 s, cut short when the link closes. A reserve
  that got no answer sends a fire-and-forget `destroy` for that game to the node, which may still start it. Under NodeLink a lost relay or host voids its
  games (no forfeit, no rating change). Note: the design doc lists a `drain` command Blaze -> node, but this
  server has no sender for it (only `reserve`, `join`, `destroy`, `reset`, `heartbeat`, `revoke`); the design doc's own
  status notes say Blaze has no caller for the `drain` frame yet, so nodes drain through their `drain_file`.

## Observers and spectating (Observers.cs, Api/Api.cs)

Concept (details in [../online/spectating.md](../online/spectating.md), `documentation/online/spectating-design.md`,
`documentation/archive/netcode-research/observer-spec.md`): an observer is a signed-in session under an `@`-prefixed name that sits in a
relay-hosted (Dedicated) game as a hidden member.
- `ObserverTicket` (name, token, game, expiry, `Used`, `Spectator`, relay `Hellos`, `Replay`).
  `Observers.Mint(key, gameId, now, name, spectator, game)` creates a ticket; the token is
  `ObserverToken.Make(key, gameId, expires, name)` (ZamboniDedicated). Lifetime 6 h; an unused minted ticket holds a
  place in the cap for `PendingWindow` 5 min. Sign-in is accepted only from an address whose relay hello carried the
  token (`NoteHello`, `Said`; loopback addresses count as one sender).
- `Observers.Refusal` (HTTP status): 409 game not in INITIALIZING/PRE_GAME/IN_GAME; 403 private game (no `OpenTo*` in
  `LobbySettings`; the code marks this a HYPOTHESIS) or last slot taken without the alias; 429 over
  `MaxObserversPerGame`. `Spectatable` = observers on, `IN_GAME`, relay with an input stream, takes one now. `Leave`
  removes it and revokes the relay stream (in-process `ObserverStream.Revoke`, or node link `Revoke`). `Mode` =
  `versus` / `hut` / `teamplay` from `OSDK_gameMode`. `DelaySeconds = 0` (no relay delay).
- In-game spectator (C8): `GameManager.Spectate` mints a spectator ticket named `@<gamertag>`; `AddObserver` gives
  game attributes only that player gets: `RSOBS` (token), `RSREL` (relay address), `RSDLY`, `RSMODE`. Observers never
  take a player slot or count, and all their game RPCs are special-cased (`ObserverCaller`).
- API (`Api.cs`, Kestrel on `http://0.0.0.0:<ApiServerPort>`, no TLS; prefix `/<ApiServerIdentifier>`, default `nhl14`):
  `GET /<id>/status` (public: `serverVersion`, `onlineUsersCount`, `onlineUsers`, `queuedUsers`, `activeGames`); with
  `ObserverKey` set also four routes that all need header `X-Observer-Key` (constant-time compare; 403 without):
  `POST /<id>/observers` (body `{"player": "<name>"}` -> `{name, token, relay, gameId, mode, delay}` or 400/404/409/403/429),
  `GET /<id>/observers` (watcher names per game id), `GET /<id>/spectatable` (games a player can watch now, with
  `delay`, `mode`, `watchers`), `GET /<id>/players/<name>/otp` (the lobby player card's Team Play line
  `{games, wins, losses, otl, points, goals, assists, level, level_xp, level_next, xp, last_game, last_xp_game, last_xp_win, last_xp_grade, last_xp_stats}` (goals and assists for the EASHL scorer
  banner; the player level below), `EashlStats.TeamPlayLine`; the name through `KnownUsers.IdByName`: signed in,
  then `known_users`, any case; 404 for no one, 400 for an empty or >40-char name, 503 when the database fails),
  `POST /<id>/players/<name>/sign-out` (after a rename: closes that player's session so the game signs in again under the
  verified new name; 409 `{"busy": true}` while the player is in a game or a search, 404 when not signed in here).
  `Api/PlayerProfile.cs` is a DTO not used elsewhere in this project (inferred from a search of the
  folder). Keep the API behind the host firewall / compose network.

## Rooms (RoomsComponent, component 21 = 0x15)

Own server component (the SDK lacks the types). Layout (`static RoomsComponent()`): one view `RinkSide`
(`ViewId = 1`), categories `OtpCategory = 2` ("Online Team Play") and `UserCategory = 3` ("Player Rooms", user
created), one permanent room "Team Play Lobby" (capacity 100). `VersusCategory = 1` is only an id. Metadata keys:
`OSDK.mode`, `OSDK.type`, `OSDK.games`, `OSDK.allowRoomInvites`; the view carries `OSDK.image0` = `http://<GameServerIp>:
<match port>/l.png` and each room `OSDK.image0` = `.../r.png` (`PictureUrl`), only when the match server URL is http and the
result is <= 31 chars (the game cuts longer ones; see `tools/content/lobby_picture.py`).
Commands: `selectViewUpdates`, `selectCategoryUpdates`, `getViews`, `joinRoom` (by id, or the category's first room with
space; password and ban checks), `leaveRoom`, `createRoom` (name cut to 32 chars, unique, max 50 player rooms, capacity 2..24,
always mode 3), `kickUser` (+ban), `transferRoomHost`, `setRoomAttributes`, `setMemberAttributes`, `lookupRoomData`,
`toggleJoinedRoomNotifications` (no-op), `checkEntryCriteria` (empty). `setRoomAttributes` (members only) keeps the
server's `OSDK.*` metadata (`RoomMeta`) and at most `MaxRoomAttributes` (64) keys. Notifications go out after the command answer
(`Later`, `LaterInOrder`). A player is in at most one room. Public helpers: `PlayersOf`, `RoomIdOf`, `PlayerLeft`,
`Snapshot` (presence), `RefreshPopulation` (the Team Play Lobby also counts everyone in mode-3 search/lobby/game).
Comments cite guest functions `sub_82EABA58` (a boolean metadata value reads as true when it starts with T or Y) and
`sub_82E870C0` / `sub_82F264D0` (a view is hidden unless its room module's checks pass, including a sponsored-event
lookup, so no sponsored event id is sent). These are UI-side facts, not hooks; see
[../re/function-index.md](../re/function-index.md).

## Clubs (EASHL) and playgroups

- `Clubs.cs` (static, PostgreSQL, `Clubs.Enabled` = database on): tables `clubs`, `club_members` (one club per player),
  `club_messages` (invitations/petitions), `eashl_games`. Domain 1, `MaxMembers = 50`, `MaxGms = 10`. Functions:
  `Create`, `Get`, `Find` (filters name, team, region, language, member counts, tags, password option),
  `UpdateSettings`, `Rename`, `Disband`, `RecordGame`, `NoteGameReport` (a club game's `OSDKClubReport` -> both clubs'
  records, needing both clubs to agree under ReportTrust; forwards `ResultForwarder.ClubGame`. Only a club game moves a
  club's record: a Team Play, Drop-In or pickup game records nothing, even between sides that are mostly two clubs'
  members; that once gave clubs a W-L without a club game), `Standings` (2 pts
  per win, 1 per OTL), `Counts`, member/message helpers, `Renamed`, `OnlineClub`.
- `Components/Blaze/ClubsComponent.cs` (component 11): own component; request/response types are the method signatures
  (found by reflection over `[BlazeCommand]`). Implements settings/info, `createClub`, `getClubs`,
  `findClubs`/`findClubs2` (+ Async variants that send each club as a notification), `getMembers` (+Async),
  `getClubMembershipForUsers`, `updateClubSettings`, `changeClubStrings`, `setMetadata(2)`, `updateMemberMetadata`,
  `updateMemberOnlineStatus`, `joinClub`, `sendPetition`, `joinOrPetitionClub` (id 3310; NHL 16 only, not in the SDK),
  petitions and invitations (get/accept/decline/revoke/send), `countMessages`, `removeMember`, `promoteToGM`,
  `demoteToMember`, `transferOwnership`, `disbandClub`. News, records, awards, rivals, ticker, bans return empty
  (`banMember` just removes). `SetSessionClub` puts the club into a player's session (`ClubType`); `PlayerLoggedIn`
  does it at login. Without a database most RPCs answer `ERR_SYSTEM` (`RequireDatabase`).
- `ClubReports.cs`, `ClubPlayerReport.cs`: TDF structs for EASHL club game reports (`OsdkClubReport`,
  `OsdkClubClubReport`, `OsdkClubPlayerReport`, `CustomPlayerReportClubGame`); without them club game pro stats could
  not be decoded.
- `PlaygroupsComponent.cs` (component 6): in-memory parties (a club's dressing room is one, keyed by `mUniqueKey`).
  Commands: create (with `mJoinIfExists`), join, leave, destroy, set attributes (group/member), kick, join controls,
  finalize creation (Xbox session), lookup, reset session. Every command needs a signed-in caller; changing a group
  (attributes, join controls, its Xbox session) needs its membership, another member's attributes its leader;
  `lookupPlaygroupInfo` leaves the leader's address out for non-members. A leader leaving hands over to the longest member; the last
  one out closes it. `ResendState` repeats room and member attributes to a joiner at +0.5 s and +2 s (fix for a
  production issue where a third member waited 26-59 s). `PlayersOf` is used by `QueuedPlayer` and chat.

## Stats, leaderboards, chat, small components

- `StatsComponent.cs`: leaderboards. Folder `main` with board `RinkSide_Elo` (id 1; every match-server account by rating;
  columns rank, name, status, tier, Elo, W, L, GP; the on-screen player card in `shared/frontend/branding_assets.cpp` reads cells by
  position, so keep this order), folder `Club` with boards `ClubRankLB` (every EASHL club by all-time points) and
  `ClubRankSeasonalLB` (by its Online Season: division, season points, goal difference; HUT's columns), folder
  `ClubsSeasonalPlay` (the EASHL Seasons hub's Leaderboards; answered with the Elo board until 2026-12-23) with
  `ClubRankSeasonalLB`, the region boards `ClubRank_region_<name>` (the season board with that region's clubs; `Regions` maps
  ClubSettings' region 1..15 as guest `sub_8313CD30` does), and folder
  `HUTSeasonalPlay` (HUT Online Seasons > Leaderboards) or `HUT` (the HUT hub's Stats > Leaderboards; answered with
  another folder's tree until 2026-12-19, so that screen spun for good) with board `HUTSeasonRankLB`: every HUT club
  (`SportsSeasonsComponent.Standings`: `hut_gamer_info` joined with `hut_general_info` and the `HutSeason` settings) by
  division, season points, goal difference, all-time wins; columns rank, team, overall W-L-OTL, "Division N", PTS, season W,
  L, GP, in the Elo board's order for the player card. A leaderboard screen asks for its folder's tree and then for the default group (empty name, id -1); that
  answer names the board it shows, so the default is the board of the folder the connection asked for last
  (`LastFolder`), else `RinkSide_Elo`.
  **The `Club` folder is a real tree** (`ClubTree`): the club screens load a board by its place, (board, index,
  variation) (guest `OSDK_LeaderboardAdaptor.LoadLeaderboard`), the last two being the screen's dropdowns. Board 0 is Club
  Standings: Season / All-Time (`ClubRankLB`) / Region (the 15 region boards); board 1 Player Stats: Skaters (points, goals,
  assists, wins) and Goalies (wins, save %, shutouts), boards `ClubPlayer*LB` / `ClubGoalie*LB` (`PlayerBoards`). A node's
  children are the ids `CHDS` up to `CHDE`, **not included**; the flat trees of the other folders count it in, so the game
  finds nothing by place there and asks for the default group. Until 2026-12-23 the `Club` folder was flat too: Player Stats
  showed clubs and the dropdowns were empty. The player boards count every pro with an EASHL game by the same query as one
  player's career (`EashlStats.BoardPlayers`), kept 60 s. A centred request for a player not on a board answers their own
  zero row under everyone's; for a club not in a region, no row.
  **By period** (Rust server only, `stats.rs` `Period`): Ranked Versus and every Player Stats board also have a month's and a
  week's board, named with `_month` and `_week` (`RinkSide_Elo_week`, `ClubPlayerGoalsLB_month`). The main folder is a real
  tree too (`main_tree`: board 0 Ranked Versus, its index the period), and Player Stats' index is the position and the period
  ("Skaters All-Time", "Skaters This Month", "Skaters This Week", then Goalies'). Periods are the calendar's, in UTC: the week
  from Monday 00:00, the month from the 1st. A period's player board counts the career query's games made since then,
  walkovers included; the level stays the player's own. A period's ranked board comes from the match server
  (`/api/leaderboard?period=`), by the rating gained: "Gained" takes the Status column's place, so the cells keep the
  player card's order. Save % lists goalies with under 10 games (5 a month, 3 a week: `qualifying_games`) after the others.
  `GET /<id>/boards` (API port, observer key) has the seven EASHL boards of each period, 50 rows each, with how many of
  the first three count as leaders (none with a zero): the match server's `/api/eashl/players` and leaders' name tags.
  **HUT for the website** (`hut/site.rs`, `web.rs`, `web_sell.rs`; API port, observer key): see "The website's HUT tab" in
  [zamboni-hut.md](zamboni-hut.md).
  **Column metadata** is `alignment|width|link|entity link|hidden|property` (guest `sub_82F49640`): a summary card finds its
  values by the property number (`Card`), and a hidden column is one only the card shows (`Hidden`). Season card
  (LeaderboardSeasonsCard): 1 name, 2 W, 3 L, 4 OTL, 5 season, 6 league titles, 7 / 8 cups won / entered, 9 titles, 10
  promotions, 11 relegations, 12 best division, 13 the badge (11 - division). Player Stats card (leaderboardCreatedCard): 2
  name, 9 club, 12 overall, 13 G, 14 A, 15 PTS, 16 to 21 the goalie's W, L, OTL, GAA, SV%, SO, 22 the big line's first half
  (the gamertag), 23 its second (`W-L-OTL   LVL n`, as the lobby's player card), 24 to 26 position, team play and stats
  grades, 27 W. A club's record on its card is read from the columns **named** `wins`, `losses` and `ties` (guest
  `sub_82F48EF0`), so OTL is named `ties`. The card's Monthly Rank is `getMySeasonDetails` (OSDK seasonal play 2257,
  command 4: `MID` club, `DRNK` its season rank; `SeasonalPlayComponent`); without an answer it reads "undefined". The tree
  and EASHL stat values are sent as notifications after an empty answer (`GetLeaderboardTreeAsyncAsync`,
  `GetStatsByGroupAsyncAsync`). Entity ids: an online player's Blaze id, else a stable hash of the name.
- `EashlStats.cs`: stat groups the game asks for by name (`StatPerformanceTracker`, `StatPerformanceTrackerRankedOTP`,
  `StatClubRulesPlayer`, `StatClubRulesPlayerPrev`, `ClubMemberStats`, `GlobalStats`); each group 70 stats wide
  (`Width`; `GlobalStats` is 3), and the index is what the game reads. Values are computed from `reports_otp` columns (sum / games / condition / last-10 average)
  per position (`pos` scope: 0 goalie, 1 D, 3 LW, 4 C, 5 RW, 9 all skaters); a game counts when it is an EASHL game
  (`eashl_games`) played to the end. The game never reports losses, so losses are derived (`SkaterLoss`, `GoalieLoss`).
  `TeamPlayLine(userId)`: the online player card's line (online/client/profile/otp_card.cpp): every finished team game in
  `reports_otp` (`StatGroup.TeamPlay`: Online Team Play with Club Rules on or off, Drop-In, club games; not only
  `eashl_games`, and ranked or not: no Team Play game is ranked, and a Team Play lobby match with Club Rules on reports
  `gameType5` as a club game does, so neither the rank nor the game type can pick them out), at every position
  (`AllPositions`, the goalie's too): GP, W (`swin` +
  `gwin`), OTL (a skater's game not won that went to overtime or a shootout, `games.ovrt`/`games.shoo`, plus the goalie's
  `got`), L (the other games not won), points (`sgls` + `sass`).
- `MessagingComponent.cs`: chat. `sendMessage` (`ChatClientMessage`, defined in `ChatMessages.cs` from the game's own TDF
  member table at guest `0x82327EE0`; the SDK's version does not match and arrives empty) goes to a playgroup's members,
  a user list, a room's members or the sender's game. Type `'gcht'` is chat (text attribute `0xFF02`, max 200 chars, one
  line per 400 ms); `'pctl'` is a club room control message (logged in full). Chat text is never stored or logged; the Rust Blaze forwards each line to the match server's Discord webhook feed (`documentation/servers/discord-webhook.md`).
  Observers' messages reach only themselves. Type `'vkck'` (vote kick) is for the server only: never passed on, handed
  to `VoteKick.Received` (not from a banned player; a chat-muted one may still vote). Type `'frft'` (forfeit) is
  the same, handed to the Rust server's `forfeit_vote::received` (the C# server drops it). A `'gcht'` line from a player
  in `Moderation`'s chat-muted or banned list goes to no one; the sender gets one `'gcht'` line from "RinkSide"
  (`MessagingComponent.Notice`, Rust `messaging::notice`): "You are muted by an admin: your messages are not sent.",
  at most every 30 s, logged as `<name>: game chat not sent, muted by an admin` (never the text). Conformance:
  `game details` (mute, told once, lifted) and `banned` (sign-out) in `crates/blaze-harness/src/conformance.rs`.
- `components/afk_kick.rs` (Rust only; C# ignores it): a player away from the controller loses and is taken out of the
  match. Their own game counts (`online/client/match/afk_kick.cpp`): 120 s without a `pad_activity.h` action, so a held
  stick or the same press again and again is nothing; only while the scoreboard shows, so not in loading, intermissions,
  replays or pauses, or during a shootout's attempts (live play without a scoreboard; not a team
  game's; in Online Shootout the limit is 40 s, two rounds of 10 s attempts), and
  not while their player sits in the penalty box. A notice warns them 30 s before. Then it sends
  type `'afkk'` "afk"; the server answers "out" to them and `gone	<name>` to the others, and has the relay drop them
  (peer hosted: Blaze removes them). Not in a GM Connected league's game, a club practice, or Versus against or with a
  friend; not to a spectator. An older client is not checked, an older server does nothing. What they lose, by mode:
  - Versus and Online Shootout: a forfeit, as for leaving (`state/forfeit.rs`), but no report can undo it
    (`results::away`): with the link cut, their own game says that the opponent dropped.
  - Team Play and EASHL: a game and a loss at their position (`afk_losses`, added by `eashl_stats.rs`), and nothing
    else of that match (no goals, no XP). Their team plays on; the last one of a team leaves the others a walkover.
    No loss when no lineup named their position.
  - HUT: a loss and no coins ([zamboni-hut.md](zamboni-hut.md), "Away in an online match").

  Tests: `tools/e2e/afk_kick.ps1`, `tools/e2e/hut_afk_disconnect.ps1`; the stats in the conformance's `EASHL away`.
- `components/forfeit_vote.rs` (Rust only): forfeit votes in team games (`OSDK_gameMode` 3 or 5 on a dedicated relay).
  Lines (`'frft'`, attribute `0xFF02`): game -> server `side	<0|1>`, `start	<own score>	<other score>	<period>`,
  `yes`, `no`; server -> game `vote	<starter>	<yes>	<needed>	<s left>	<your vote 0/1/2>` (the starter's side only),
  `passed	<losing side>	<starter>` (everyone), `failed	<why>` (the starter's side), `refused	<why>` (the starter).
  Rules: the match started and the starter's side known; from the 2nd period on and trailing by 3 or more (the
  starter's own claim, which every voter can see on their screen); one vote at a time, a team waits 60 s after a failed
  one, none once a forfeit passed. Voters: every human on the starter's side (the starter votes yes; alone, it passes at
  once). One no, a voter leaving, nobody left or 30 s fails it. On a pass: rows in `forfeits` (game id, time) and
  `forfeit_players` (game id, user id, won), both created on first use so the C# and Rust schemas stay identical
  (dbcompat); the relay kicks the losing side's slots, then after 8 s every slot still in the game. `eashl_stats.rs`
  then counts the game for each player with a `forfeit_players` row and a report in it, whatever the report said (quit,
  disconnect, no `gendphase=0` row):
  the winners a win, the losers a loss (no goals against for a forfeit).
- `VoteKick.cs`: vote kick in Online Team Play (`OSDK_gameMode` 3 on a dedicated relay: matchmade and lobby Team Play
  sessions; not EASHL club games or Versus). The game sends `'vkck'` lines in attribute `0xFF02`: `side	<0|1>` (its own
  side, after each match setup; kept per account with the game id), `start	<gamertag>`, `yes`, `no`; the server answers each player with `vote	<target>	<starter>	<yes>	<needed>	<s left>	<your vote
  0/1/2, 3 = you are the target>` (the voters and the target only), `passed	<target>`, `failed	<target>	<why>` or (to the starter) `refused	<why>`. Rules:
  one vote per game; inside one team: the starter's side must be known ("opens once the match has started") and the
  target on the same side ("only a player on your team"), the voters are the target's teammates, at least 2 of them
  (a team of 3 players, so one player can't remove their only teammate); the starter votes yes; `passed` goes to
  every player, `vote`/`failed` only to the voters and the target; it passes when every voter still in the game said yes;
  one no, the target leaving, fewer than 2 voters left or 30 s (`VoteTime`) ends it; a starter waits 60 s
  (`StarterCooldown`) before the next. On a pass the relay drops the target's slot (in-process
  `Dedicated.KickByVote(gameId, slot)`, else node link `kick`), whose `PlayerLeaving` removes them from the Blaze
  game; if they are still in it 3 s later (`RelayGrace`, or at once with no relay slot) `RemoveGameParticipant(...,
  PLAYER_KICKED)`. `ServerGame.RemoveParticipant` calls `VoteKick.Left`. Logs: `started a vote to kick`, `voted yes`,
  `the players voted X out`, `vote to kick X failed: <why>`.
- `NewsComponent` (OSDK dynamic messaging: one message from `NewsTitle`/`NewsText`; `HUT_*` modes get `HutNewsText` with a
  store link; the game numbers `DynamicMessageType` from `MARKETPLACE = 1`, one above the shared enum, so the plain
  message sends `NONE` as 5: the shared value 4 is FEATURE to the game and drew an invisible link button). The Rust server
  adds the newest release's patch notes under `NewsText` (`state/patch_notes.rs`): the bullet points of the GitHub
  release's text, read at start and every 10 minutes, so publishing or editing a release is enough. The game takes 650
  bytes and the page shows 12 lines: longer notes are cut to each point's first sentence, then `+ N more`. A release
  without bullet points, or GitHub not answering at start, leaves `NewsText` alone. Check:
  `python tools/e2e/patch_notes_check.py`. `TickerComponent` (`TickerMessages`), `SurveyComponent` (empty list), `LeagueComponent` (empty),
  `AssociationListsComponent` (empty), `CensusDataComponent` (no-ops), `SeasonalPlayComponent` (commands 6 and 9 answered
  empty so EASHL screens do not error), `OsdkTournamentsComponent` (2271; no tournament), `SportsCupsComponent` (2069; no
  cup).
- `SportsSeasonsComponent` (2070), HUT Online Seasons: 10 divisions x 10-game seasons (`Divisions`, `GamesPerSeason`);
  every matchmade HUT game counts, in the sandbox too. `getDivisionSizes` (8; the game's `GetDivisionSizesRequest {SID}` /
  `Response {DMAP: division -> clubs}`, member tables at guest `0x82161BEC` / `0x82161BF8`) counts every HUT club, one with
  no season game in division 10; the hub and the Leaderboards item's World Table ask for it (before, "command not found"
  left Leaderboards bouncing back to the hub). The World Table draws its bars a cup at a time (guest `sub_8318D810`), so the
  config names one cup, without a name, that every division is in (`CUPL`, the divisions' `CID`): with none it was empty;
  points 2/1/1/0, hold/promotion/title thresholds in `DivisionOf`; a club's record lives in the user setting `HutSeason`
  (JSON `Record`). `RecordResult` (called through `UltimateTeam.SeasonGameFinished` set in `UltimateTeamHost`) ends the
  season on game 10 and pays coins through `ZamboniUltimateTeam.HutHelper.Deposit`. EASHL asks the same component by club
  id (`ClubRecord`): its Online Seasons have the same divisions, points and ten games, without the coins. A club's season is
  the `clubs.season` column (the same JSON), moved by `RecordClubResult` with every club game that counts on the club's
  record, 5 on 5 and 3 on 3 (`Clubs.NoteGameReport`), one at a time. Clubs started at season 1, division 10 on
  2026-12-23; the overall record is the club's all-time one (`ClubSeason` fills `Past*` from it). The game names EASHL's
  season with id 2 (HUT's is 1): `getSeasonConfig` (`SEAS`) then answers EASHL's config and `getDivisionSizes` (`SID`)
  counts the EASHL clubs. `getRecentGames` (7) answers an empty `GAML` list of `RecentGame` structs (`GRES`, `OID`, `SCO`;
  guest tables `0x82161BE0` / `0x83A75000`; an int list carries the wrong element type). `getCurrentSeasonInfo` (5): `PPTS` is the
  hub's Projected (points at the season's pace, -1 = N/A), `PSEA` / `PPPT` the points / projection before the latest game
  (guest names prevPoints / prevProjPoints; until 2026-11-28 the server put previous-season values there, so Projected
  read 0). `getOverallSeasonInfo` (6) answers `OverallSeasonInfo` (guest `0x83A75060`): career counters kept in the
  `HutSeason` record at each season end (`PRO` promotions, `REL` relegations, `HOL` holds, `TITW` titles, `LEAW` titles
  in division 1, `BDIV`/`BPTS` best finish, -1 = "1st season"), all-time W/L/OTL/GF/GA, `STA` the last season's end
  (2 title, 4 promoted, 6 relegated, 8 held) until the next season's first game, `GRT` {group 1: titles}, `CRES` empty
  (no cups). A record from before these fields is backfilled from its `Prev*` season (`Record.Backfill`). Division ids
  go to the client as `Wire(d)` = 11 - d (it takes a higher id as the better division: the hub bar's promotion is
  id + 1, guest `sub_83189D88`), in the config, `CDIV`/`PDIV`/`BDIV` and `getDivisionSizes`; names, `ABBR` (the shield's
  number) and the server's records keep 1 = top. Group `COL` 0xFFFFFF tints the shield (0 drew it black), `ASS` 1 /
  `LASS` 2 are the title trophies (`seasons/trophy/t<n>_1`). `DIVL` goes worst division first: the bar's relegation /
  promotion captions are max(id - 1, first entry's id) / min(id + 1, last entry's id) (guest `0x831D9BAC`, `0x83189FAC`). The hub's playoff sidebar (SportsCups `getCupInfo`) stays
  empty: no playoffs run and the client has no way to hide it. The post-game screen (`seasonalplaypostgameprogress.big`) loads 5, 6, 7,
  then CardHouse `getGameRewards` (2148/1101, [zamboni-hut.md](zamboni-hut.md)); any failure shows "Season data cannot be
  retrieved".
- `UltimateTeamHost.cs`: starts Hockey Ultimate Team (`UltimateTeam.Initialize`): copies the yml files from `hut/` beside
  the binary, loads static card tables from `hut/Static/*.sql` (re-loaded when a file hash changes, tracked in
  `hut_static_files`, one transaction per table, `fcc12_` renamed to `fcc_`), fixes consumable attributes, loads jersey
  numbers and kit uniforms, applies the `Hut*` credit settings and wires the season hooks. The HUT logic itself is in
  `online/zamboni/ZamboniUltimateTeam`. `GetUserIdByConnectionId` / `GetUserNameByUserId` implement `IServerProvider`.

## Database.cs

`Database` (PostgreSQL via `DatabaseConnectionString`; `isEnabled` is false when it cannot connect, and then reports,
settings and clubs are skipped and game ids count from 1 per process). Creates: sequence `zamboni_game_id_seq`; `games`,
`reports_vs` / `reports_so` / `reports_otp` / `reports_hut` (one row per game+user; columns are created on demand from
report fields by `CollectColumns` / `EnsureColumn`, written by `UpsertRow`); legacy `games_l`, `reports_l`,
`so_reports_l`, `otp_reports_l`, `hut_reports_l`; `user_settings` (user id, key, value). Static helpers:
`GetAllUserSettings`, `GetUserSetting`, `SetUserSetting`, `Columns` (cached column set). Club tables come from
`Clubs.CreateTables`; HUT tables from `UltimateTeamHost` / the HUT project. A player's own report line is kept; other
copies only add rows (`WhoReportedTuple`). `GetNextGameId` can overflow at 2^63 in theory (TODO in code).
The Rust port makes the same tables with the same statements (`online/rust/crates/blazeserver/src/db/`); either
server opens a database the other made (`rinkside-blaze-harness dbcompat`, [blaze-rust-port.md](blaze-rust-port.md)).

Connections follow the load (`db/mod.rs` `Db::client`): a query takes the first shared connection that is not busy, and
another opens in the background, up to 16, when every open one has `BUSY` = 2 queries. One unused for `IDLE` = 60 s closes;
one always stays. Those for transactions open as needed, up to 24, and close the same way. `rinkside-blaze-harness dbpool`
checks it; `RINKSIDE_TEST_DB_IDLE_MS` sets a shorter idle time. After 1,000 clients at once PostgreSQL went from 157 MB to
42 MB; before 2026-12-26 it kept 170 MB, as 16 connections were taken in turn and never closed.

PostgreSQL's memory (Rust server): each of a slot's connections (16 shared, up to 24 for transactions) keeps every
different query text it ran, parsed and planned, for as long as it lives. A long text therefore costs its size times the
connections, times two while a deploy runs both slots. The EASHL stats query (`eashl_stats::count_sql`) once repeated its
conditions in each stat and had one text for each position: 1.3 MB a text, and production's PostgreSQL (2 GB of memory)
was killed for it on 2026-12-23 (56 minutes without online matches). It now reads the player's counted games once (`mine`) and
takes the position as a parameter. `rinkside-blaze-harness eashlstats` fails when a connection holds over 14 MB. On the
server, `SELECT pg_log_backend_memory_contexts(pid) FROM pg_stat_activity` writes what each connection holds to
PostgreSQL's log (`CachedPlanSource` and `CachedPlanQuery` are these texts).

## Production and staging layout

Production (Linux VM, `/opt/nhl`, systemd; `tools/deploy/setup.sh`): services `nhl-redirector` (TCP 42124),
`nhl-blaze@a` / `@b` (TCP 16767/16768, API 8082/8083, UDP 17600-17999), `nhl-match`, `nhl-tunnel`, `nhl-bot`. The slots' APIs (8082, 8083)
are loopback-only (the firewall drops other interfaces); an operator reaches them through an SSH tunnel. The relay port
range 17600-27699 is open for UDP and TCP (TCP carries the spectator streams). Each slot
folder `/opt/nhl/slots/<a|b>/` holds `zamboni-config.yml`, `game-server-provider-config.yml`, `build/` (self-contained
`blazeserver`), `result-queue/`, `logs/`, `drain`, and the HUT yml files; `/opt/nhl/slots/active` names the active port.
Secrets (not in the repo): `/opt/nhl/server.key` (match server key), `db.key`, `observer.key`. `setup.sh` creates the
PostgreSQL role/database and the default configs (`StartLocalGameServerProvider: true`, `RequireVerifiedPlayers: true`,
`MatchServerUrl` on loopback). Slot updates: `nhl-blaze-deploy <package>` or `--rollback`
(`tools/deploy/blaze_deploy.sh`); the package comes from `tools/deploy/build_package.ps1`. Agents treat production as
read-only unless told otherwise.

Staging (`tools/deploy/staging`, Docker Compose on a VPS, `rinksidestaging.customrl.dev`): services `db`, `blaze-a`,
`blaze-b`, `redirector`, `match`, `tunnel`; each slot mounts its release read-only (`/app/blaze`) and works in
`data/slots/<slot>` (`/work`, drain file there). Deploys use `rinkside-staging-deploy` (`deploy.sh`, CI
`deploy-staging.yml` on pushes to `staging`). Details: `tools/deploy/staging/README.md`.

Local same-PC run (`online/blazeserver/README.md`): a `zamboni-config.yml` with `CoreServerIp: 127.0.0.1`,
`ZamboniTopology: PeerHosted`, `StartLocalGameServerProvider: false`; run `blazeserver.exe`, then
`tools/e2e/online_local.ps1`; PostgreSQL is optional. Build: .NET 8 SDK with BlazeSDK (branch `nhl14legacy-compatability`),
ZamboniCommonComponents, ZamboniGameServerProvider and ZProtocol checked out beside the repo; `dotnet build
online/blazeserver`. See [../build-and-sdk.md](../build-and-sdk.md).

## Gotchas

- `zamboni-config.yml` is created on first run and that first run uses defaults (including the default database
  connection string). It is read once at start; changing the active slot's file needs a restart that ends matches, so
  change both slots and deploy.
- `ApiServerPort` is a string in the config class; slots set it quoted.
- Slots must not share `CoreServerZProtocolPort`, the provider's `ZProtocolPort` or relay port ranges (each slot resets
  only its own provider at start).
- Game ids come from the shared database sequence; two slots without a database repeat ids.
- Earlier C# versions left HUT off on an empty database because reset/migration queries ran before
  the HUT tables existed. `UltimateTeamHost.Start` now creates the tables first (retained in the
  PR #251 merge with master); the older findings in blaze-rust-port.md describe that earlier baseline.
- The `ClubsGeneration` reset empties `hut_credit_grants` too (since generation 2), so every new club gets `HutStartingCredits`.
- A bid with under 30 s left adds 30 s to the listing (`UpdateTradeAfterBid`), so a 1-2 s listing with a bid does not
  settle when its period ends.
- `GameManager` and several components are `internal` with static state: one core server per process.
- When changing report handling remember both `GameReportingComponent` (new format) and `GameReportingLegacyComponent`.
- A new RPC the game sends that the SDK has no type for needs its own component or a `ZamboniCoreServer` packet intercept
  (see Rooms, Clubs, Playgroups, Messaging, `UserSetGameListAsync`).
- Chat text must never reach logs: keep `MessagingComponent` and the logger filter in `Program.StartLogger` in step.

## Small stub components and global.json (gap fill)

All under `online/blazeserver/Components/Blaze/`, namespace `Zamboni3.Components.Blaze`. Except GameReportingLegacy, these are stubs that answer empty so the game's screens do not error.

### AssociationListComponent.cs
Class `AssociationListsComponent : AssociationListsComponentBase.Server` (Blaze3SDK). `GetListsAsync` returns an empty `Lists` (no friend/block/mute lists are stored). Note the class name is plural while the file name is singular.

### CensusDataComponent.cs
Class `CensusDataComponent`. `SubscribeToCensusDataAsync` and `UnsubscribeFromCensusDataAsync` both return an empty `NullStruct`; no census data is ever pushed.

### GameReportingLegacyComponent.cs
Class `GameReportingLegacyComponent : GameReportingLegacyComponentBase.Server` (the legacy-protocol twin of the GameReporting component; see "Reports, results, forfeits, trust" above). `SubmitGameReportAsync(GameReport, ...)`:
- Requires the reporter with `ServerManager.RequirePlayer` and looks up the game with `ServerManager.GetServerGame(request.mGameReportingId)`.
- Trust check (security fix 4): `Program.ZamboniConfig.GameReportTrust` (`ReportTrustMode` Off/Log/Enforce, as named in code) with `ReportTrust.IsParticipant(gameId, game?.ServerPlayers.Keys, reporterUserId)`. An observer's report is never a participant report. A non-participant report is logged; under `Enforce` it is dropped.
- Under `Enforce`, `mPlayerReportMap` is filtered to the reporter's own user id only.
- If `Program.Database.isEnabled`, the reporter is not an observer, and (participant or not Enforce), calls `Program.Database.InsertLegacyReport(request, reporterUserId)` under a static `SemaphoreSlim ReportInsertLock` (inserts are serialised).
- Always replies by sending `NotifyResultNotificationAsync` with `mBlazeError = 0`, `mFinalResult = true`, `mGameReportingId`, then returns an empty `NullStruct`.
Gotcha: the reply is sent even when the report was dropped, so the client cannot tell.

### LeagueComponent.cs
Class `LeagueComponent`. `GetLeaguesByUserAsync` returns an empty `FindLeaguesResponse`; `GetInvitationsAsync` returns an empty `NullStruct`. No league feature exists server-side.

### SeasonalPlayComponent.cs
Class `SeasonalPlayComponent : OSDKSeasonalPlayComponent` (from `ZamboniCommonComponents`). Adds `[BlazeCommand(6)] Command6Async` and `[BlazeCommand(9)] Command9Async`, which EASHL's Club Info and hub request but the shared component lacks. Both return an empty `NullStruct`: the game reads that as "nothing recorded yet", whereas an error shows "unable to retrieve content".

### SurveyComponent.cs
Class `SurveyComponent : OsdkWebOfferSurveyComponentBase.Server`. `GetSurveyListAsync` returns an empty `mSurveyList`. Reason (code comment): the shared ZamboniCommonComponents placeholder survey ("SurveyTitle") made the game open an empty full-screen panel after connecting.

### online/blazeserver/global.json
.NET SDK pin: `sdk.version` 8.0.0, `rollForward` `latestMinor`, `allowPrerelease` false. Any installed 8.0.x SDK (not 8.1+, not preview) builds the server.
