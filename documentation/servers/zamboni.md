# Zamboni game servers (relay, provider, synth)

This is the hub doc for `online/zamboni/` plus the Rust node. `online/zamboni` is vendored code from the
ZamboniDevelopment project (MIT, see each LICENSE) that RinkSide modified. It holds four projects:
**ZamboniDedicated** (the per-match UDP game server / relay for Online Team Play, shootouts and optional
Versus), **ZamboniGameServerProvider** (a ZProtocol TCP server that starts one relay per game; Blaze links
it in-process), **ZamboniSynth** (fake-player load generator) and **ZamboniUltimateTeam** (Hockey Ultimate
Team). The Rust `rinkside-node` is an out-of-process replacement for the provider.

This area is split over three files:

| File | Covers |
|---|---|
| `documentation/servers/zamboni.md` (this file) | Layout, relay (`ZamboniDedicated`), provider, `ZamboniSynth` |
| `documentation/servers/zamboni-node.md` | `rinkside-node` (Rust): control protocol, Blaze link, relay supervision, tick-log shipping |
| `documentation/servers/zamboni-hut.md` | `ZamboniUltimateTeam` (HUT): RPCs, packs, cards, trades, configs, database |

Related docs: `documentation/servers/blaze.md` (the Blaze server that hosts the provider and HUT),
`documentation/servers/matchserver.md` (telemetry and tick-log endpoints), `documentation/online/spectating.md`
(observers), `documentation/workflows/testing-and-rigs.md` (rigs and tests), `documentation/servers/orchestrator-design.md`
(the node design; contract A/B/C), `documentation/archive/netcode-plan-detail.md`, `documentation/archive/netcode-research/`.

## Where is ...

| Concept or task | File and symbol |
|---|---|
| The relay class (tick loop, packet dispatch, players, lag kick) | `online/zamboni/ZamboniDedicated/Dedicated.cs`, class `Dedicated` |
| Per-tick order of work | `Dedicated.Tick` |
| Build and send the combined-input tick | `Dedicated.BuildAndSendCombinedInputs` |
| Catch-up (extra) ticks | `Dedicated.BuildAndSendCatchUpTick` |
| Lag / dropout kick rules | `Dedicated.CheckLaggingPlayers`, constants `LagKick*`, `Dropout*` |
| Join slot reservation (matchmaker to relay) | `Dedicated.AddJoiningPlayer`, `TakeJoiningSlot`, `JoinKey` |
| Per-player input queue, fold, consumed count | `Player.EnqueueInput`, `Player.TakeInputForTick` (`Player.cs`) |
| Roster mask and version | `Roster.UpdateRoster` (`Roster.cs`) |
| Sync-record desync vote | `SyncVote.cs` (`SyncVote.Judge`, `SyncVote.HasRecord`) |
| Reliable UDP layer (seq, ack, resend, RTT) | `Protocol/ReliableConnection.cs`, `Protocol/RttEstimator.cs` |
| Wire decode / encode | `Protocol/PacketDecoder.cs`, `Protocol/PacketEncoder.cs`, `Protocol/Packets/**` |
| Lobby message fragment grouping | `Protocol/LobbyFragmentGrouper.cs`; `LobbyAssembler` in `ObserverStream.cs` |
| Tick clock (precise 30 Hz) | `TickClock.cs`, `Dedicated.TickClockLoop` |
| Network trouble simulator | `LagSim.cs`, `LagProfile.cs`, env `NHL_DEDICATED_LAG` |
| Telemetry (relay side) | `Telemetry/RelayTelemetry.cs`, `PlayerStats.cs`, `TelemetrySink.cs`, `TelemetryUploader.cs` |
| Tick log (replay / referee input) | `Telemetry/TickLog.cs`, env `NHL_DEDICATED_TICKLOG` |
| Observer (spectator) stream | `ObserverStream.cs`, `ObserverToken.cs`, env `NHL_DEDICATED_OBSERVER_KEY` |
| Faceoff checkpoint comparison | `CheckpointCompare.cs` |
| Managed mode (child of rinkside-node) | `Managed.cs`, `ManagedCommand.cs`, flag `--managed` |
| Standalone / positional CLI | `Program.cs` |
| ZProtocol server that starts relays | `online/zamboni/ZamboniGameServerProvider/GameServerProvider.cs` |
| Relay port pool and 80% alert | `ZamboniGameServerProvider/PortPool.cs` |
| Provider config file | `ZamboniGameServerProvider/GameServerProviderConfig.cs` (`game-server-provider-config.yml`) |
| Relayed (head-to-head) topology | `ZamboniGameServerProvider/H2HRelay.cs`, `H2HRelayInstance.cs` |
| Test players / load | `online/zamboni/ZamboniSynth/` |
| Hockey Ultimate Team | `documentation/servers/zamboni-hut.md` |
| Rust orchestrator | `documentation/servers/zamboni-node.md` |
| Rust port of the relay, its differences | `online/rust/crates/relay`, section "Rust port" below |
| Black-box relay checks and benchmark | `online/rust/crates/relay-harness` (`documentation/workflows/testing-and-rigs.md`) |

## Layout and how the pieces fit

```
Blaze server (online/blazeserver)
  |  ZProtocol v3: one JSON line per TCP connection (Reserve / Destroy / ResetAll / PlayerJoining / PlayerLeaving)
  |  (or NodeLink to rinkside-node, see zamboni-node.md)
  v
GameServerProvider (in the Blaze process when StartLocalGameServerProvider, else standalone exe)
  |  one instance per game, a UDP port from PortPool
  v
Dedicated  (30 tps relay, in-process)   or   H2HRelay (UDP forward between 2 peers)
  ^  UDP, DirtySDK-style reliable packets
Game clients (the recompiled game; players, plus observers over a TCP stream on the same port number)
```

Project references: `ZamboniGameServerProvider` references `ZamboniDedicated` and the external
`ZProtocol` project (`../../../../ZProtocol/ZProtocol.csproj`, outside `online/zamboni`; contains
`ZProtocol`, `ReserveRequest`, `ZamboniTopology`, response and command packets). `ZamboniSynth` references
`ZamboniDedicated`. `ZamboniUltimateTeam` references the BlazeSDK projects (`Blaze3SDK`, `BlazeCommon`, `Tdf`)
and is hosted by `online/blazeserver/UltimateTeamHost.cs`. All C# projects target `net8.0`, NLog 6.2.0.

`online/zamboni/README.md` lists the RinkSide fixes over upstream (read it for the "why" of each). Note: its
lag-kick numbers (unacked over 1 s for 3 s in a row, silent 750 ms) are stale; the constants in `Dedicated.cs` are authoritative
(see the kick rules below).

Production runs the provider **in the Blaze process** (`StartLocalGameServerProvider: true`, written by
`tools/deploy/setup.sh`; the `ZamboniConfig` default is `false`) so every relay is an in-process `Dedicated`. See `documentation/servers/orchestrator-design.md` section 2 for what exists today.

---

## ZamboniDedicated

### Program.cs (standalone CLI)

`Program.Main`. If `args[0] == "--managed"` it calls `Managed.Run` and exits with its code. Otherwise
positional args: `tps maxClients port logLevel standalone` (defaults 30, 12, 6767, Info, **true**).
`logLevel` is an NLog ordinal 0-6. Logging goes to console and `logs/server-<date>.log`
(`Program.StartLogger`). Runs until Ctrl+C or until `Dedicated.Stopped`. With `standalone=true` the relay
admits anyone who sends a ConnectionRequest (up to maxClients) and does not call `PlayerLeavingAction`.

### Dedicated.cs: class `Dedicated`

Constructor: `Dedicated(int ticksPerSecond, int maxClients, int port, bool standalone, ulong gameId = 0)`.
Binds UDP `port` in the constructor (throws `SocketException` if taken). Honours `NHL_DEDICATED_BIND=<ipv4>`
(answer from that address only; for a second local test stack). `gameId` 0 means no telemetry and no observer
token match. Public API: `Start()`, `Stop()`, `AddJoiningPlayer(slot, ip)`, `RevokeObserver(name)`, events
`PlayerLeavingAction(byte slot)`, `PlayStarted`, `Stopped(Dedicated)`.

Threads: `NetworkThread` (`ReceiveLoop`: decode, optional `LagSim`, enqueue into `_incomingPacketQueue`),
`MainThread` (`MainLoop`: the tick), plus optional `TickLog` writer, observer accept/fan-out threads and
`LagSim` workers. A `SocketException` ConnectionReset/Refused in `ReceiveLoop` is swallowed (Windows reports
a closed player's port that way; unhandled it took Blaze down).

Tick (`Dedicated.Tick`), in order:
1. `_telemetry.Tick`
2. `ProcessIncomingPackets` (drain the queue: signals, acks, sub-packets)
3. `BuildAndSendCombinedInputs` (one tick of everyone's input to everyone)
4. `BuildAndSendCatchUpTick` (if `NHL_DEDICATED_CATCHUP` is not `0`)
5. `KeepaliveConnections` (resend overdue, sync pings, stall kick)
6. `CheckLoading` (before the match only: load deadline, start check)
7. `KeepObservers`
8. `CheckLaggingPlayers` (lag/dropout kick)
9. `CheckSyncVote`
10. forward expired lobby fragments (`_lobbyGrouper.Expire`)
11. `LogConnectionStats` (NETSTATS lines)
12. `_observerStream.Kick()` (one wake of the observers' fan-out)

Tick clock: default loop sleeps until about 1 ms before each deadline. With `NHL_DEDICATED_TICKCLOCK=1`
`MainThread` runs above-normal priority and `TickClockLoop` uses `TickClock` (see below).

Game-flow state:
- A player joins: matchmaker calls `AddJoiningPlayer(slot, ip)`; the game's ConnectionRequest from that address
  takes the next queued slot (`TakeJoiningSlot`) and `CreatePlayer` sends ConnectionAccept and a roster update.
  `_joiningPlayers` is `Dictionary<string, Queue<byte>>` keyed by `JoinKey`: players behind one router share an
  address so each address holds a queue; every loopback address collapses to the key `"loopback"` (same-PC
  tests register 127.0.0.1 from Blaze while the game sends from 127.0.0.2).
- Ready: each player sends a Readiness sub-packet. When **all** present players are ready: `_matchStartedMs`
  is set, each player's `MatchStartSequence` is recorded, a Readiness(true) is sent to everyone and to ready
  observers. Players joining later get their own start sequence. `StartIfAllReady` runs on each ready and on every
  tick before the match (`CheckLoading`), so a player leaving or kicked while loading no longer leaves the loaded
  players waiting. Load deadline (`Protocol/LoadDeadline.cs`): a player still not ready `LoadDeadline.LimitMs`
  (60 s) after the first ready is kicked (`still loading ...`; gated by `NHL_DEDICATED_LAGKICK` like the lag kick).
  Prod 2026-11-24/25: one player's game never finished loading in 5 lobbies of 8-12 and the others waited 1-25
  minutes; in 115 started lobbies the last ready came at most 5.5 s after the first. A head-to-head relay game
  (`_maxClients == 2`) is not started with one player left.
  Upstream rig (2026-11-25, 3 on 3, Player3's game suspended once loading): the relay kicked it after 30 s silent and
  started the other two at once (before: no start). Their games still do not play on: about 25 s later each ends
  the match on its own (game report, back to the box score), so a stuck load now ends in roughly 85 s instead of
  never. Playing on without the dropped player needs the game's own load wait (client side) changed.
- Play started: the first sync record seen after `_matchStartedMs >= 0` raises `PlayStarted` once (the puck
  drop; the games record only while the clock runs). Blaze times ranked forfeits from it.
- Input: each `PlayerInputSubPacket` is checked first: a kind above 15 (the combined block has 4-bit kinds) or
  whose low bits (bit 8 masked off, a flag the game's parser also masks) are not 1..4, a payload over
  `MaxInputBytes` (252: the games copy each entry into a 252-byte buffer), or a sender with `MaxPendingInputs`
  (1024; a game bursts about 600 after a 4 s outage) already queued gets the sender kicked (`Kick`, `bad input: ...`) and the input
  is never queued. A kick rather than dropping the input or sending `Empty`: either of those leaves the
  sender's own copy applying inputs nobody else has, while a kick is a roster change every remaining copy
  gets the same way. Then it is queued per player (`Player.EnqueueInput`). Each tick every connected
  player contributes `TakeInputForTick()` (an `Empty` input if none queued). Each recipient gets a
  `CombinedInputSubPacket` with the **other** players' inputs in slot order plus
  `RecipientInputsConsumedSinceLastTick` (how many of their own inputs were used). Nothing is sent until some
  player has ever sent an input; after `SendConsecutiveEmptyTicksAmount` (4) empty ticks sending pauses; after
  `ServerShutdownAfterNConsecutiveEmptyTicks` (324000 ticks = 3 h at 30 tps) the relay stops.
- Leave: `RemovePlayer` clears the slot, forgets the sync-vote state, broadcasts a roster update and (non
  standalone) invokes `PlayerLeavingAction(slot)` if anyone subscribed. When the last player leaves, `Stop()`.
- Head-to-head: when `_maxClients == 2` and the match started, a player leaving sets `_headToHeadOver`: no more
  ticks or roster updates (the remaining game crashed when left alone). Blaze ends the game for the other
  player. Alone, the combined input is the header only (no made-up Disconnected entry).
- Cleanup (`Cleanup`): Disconnect to all players and observers' games, flush counters, end telemetry, close
  the tick log, raise `Stopped`, then close observer streams (their last flush takes up to 2 s; a managed
  relay exits on `Stopped`, so it skips that flush), close the socket, join the receive thread (1 s).
- Errors: `Tick` catches any exception, logs it at Error (at most one line per 5 s with a count) and the next
  tick runs: relays live in the Blaze process, where an exception leaving the tick thread ended the server.
  A UDP send the OS refuses (`ReliableConnection.SendNow`) is dropped like a lost datagram (Debug log).
  Datagrams that do not decode are counted, not dumped: one `NETSTATS N undecodable datagrams` Info line per
  stats interval (5 s) when there were any; per-datagram detail at Debug.

Kick and lag rules (constants in `Dedicated.cs`). `NHL_DEDICATED_LAGKICK=0` disables `CheckLaggingPlayers` and
`CheckSyncVote`; `=vote` disables only `CheckLaggingPlayers`. The two stall kicks in `KeepaliveConnections` are
**not** gated by this variable and always apply. All lag rules start at match start (or the player's later join):

| Rule | Constant(s) | Value |
|---|---|---|
| Stall kick before the match | `StallKickLoadingMs` | 30000 ms silent (the connection request counts as heard, so a player that sent only that is kicked too) |
| Stall kick during the match (`KeepaliveConnections`) | `StallKickMs` | 5000 ms silent |
| Keepalive sync ping | `KeepaliveMs`, `SyncIntervalMs` | 500 ms idle send; 200 ms after a received packet |
| Grace after match start | `LagKickGraceMs`, `JoinSettleMs` | 30000 ms from `max(match start, player join)`; and 5000 ms after the player's first ack past the start |
| Still loading before the match | `LoadDeadline.LimitMs` | kicked 60000 ms after the first player's ready |
| Never reached the match | `LoadLimitMs` | kicked 60000 ms after start without acking the first post-start packet |
| Lagging = oldest unacked packet age | `LagKickUnackedMs` / `LagRecoveredUnackedMs` | 1000 ms to start, below 500 ms to end |
| Lag kick | `LagKickSustainMs`, `LagKickSilenceMs` | lagging 10000 ms in a row, or silent 5000 ms |
| Dropout | `DropoutMs`, `DropoutWindowMs`, `DropoutKickCount` | a silence of 1500 ms counts; the 4th within 90 s kicks |
| Silence logged | `HiccupLogMs` | 300 ms |
| Sync-vote kick | `SyncVote.OutOfStepKickMs` | 60000 ms out of step (env `NHL_DEDICATED_DESYNC_KICK_MS`, 0 = never drop) |

`Kick(player, why)` logs `LAGKICK ...` at Warn, emits a telemetry `kick` event, sends a Disconnect and calls
`RemovePlayer`. Grep the log for `LAGKICK`, `DESYNC`, `NETSTATS`, `ENDPOINT`, `LOBBYFRAG`, `INPUTDUMP`, `VOTEKICK`.

Vote kick (Online Team Play, decided by Blaze `VoteKick.cs`): `Dedicated.KickByVote(gameId, slot)` (static, relays in
Blaze's process, registered by game id in `ByGame`) or the managed relay's stdin `kick` queues the slot in
`_voteKicks`; `Tick` takes it right after `ProcessIncomingPackets` (`TakeVoteKicks`: `VOTEKICK <player>` at Warn,
telemetry `kick` "vote", Disconnect, `RemovePlayer(player, "vote kick")`), so the others see the same roster update
and `PlayerLeaving` as for a lag kick.

Catch-up ticks (`BuildAndSendCatchUpTick`): a game that stalled keeps queueing inputs (up to about 61); while
any player has more than `CatchUpBacklog` (4) pending inputs, one extra round follows every tick in which each
backlogged player contributes its next input and every other player an `Empty` entry (needs 2+ connected players). No input is skipped or folded; the consumed counts keep every copy
in step. Off with `NHL_DEDICATED_CATCHUP=0`. Lockstep-sensitive: this changes what the games simulate per tick.
Each player has a budget (`Player.CatchUpCredit`): at most `CatchUpBurstMs` (20 s) of catch-up rounds at a
stretch, earned back at one round per `CatchUpRefillTicks` (6) ticks. A stall's backlog drains in about 10 s
and fits; a client sending two inputs a tick to run every copy at double speed gets at most a sixth extra,
then its queue grows to `MaxPendingInputs` and it is kicked. A player out of budget keeps its backlog (its
inputs arrive later) until credit returns.

Stranger endpoints: `NoteStranger` logs `ENDPOINT` once per unknown endpoint (first 64) that shares an address
with a player (likely a NAT port change); counted in telemetry as `endpoint_changes`.

Environment variables read by `Dedicated` (all test/ops knobs; none required):

| Variable | Effect |
|---|---|
| `NHL_DEDICATED_BIND` | bind the UDP socket (and observer TCP listener) to this IPv4 |
| `NHL_DEDICATED_LAGKICK` | `0` no kicks; `vote` only the sync vote |
| `NHL_DEDICATED_DESYNC_KICK_MS` | sync-vote out-of-step drop time (default 60000; 0 never) |
| `NHL_DEDICATED_CATCHUP` | `0` disables catch-up ticks |
| `NHL_DEDICATED_TICKCLOCK` | `1` uses `TickClock` |
| `NHL_DEDICATED_LOBBY_GROUP` | C# relay only: bytes of a full lobby fragment; enables `LobbyFragmentGrouper` and sizes `LobbyAssembler`. The Rust relay (`rinkside-relay`, prod) ignores it and always groups by each fragment's size header (below) |
| `NHL_DEDICATED_LAG` | `LagSim` profiles (test only; also enables `INPUTDUMP` debug lines) |
| `NHL_DEDICATED_DUPLICATE` | Rust relay: unset, every round and sync brings a copy of the packet before it unless that is acknowledged already (below); `1` every packet does; `0` only for a while after a resend |
| `NHL_DEDICATED_LOSSY_COPIES` | Rust relay: how many of the packets before each one go out again with it, for 30 s after a player asked for a resend (default 4; `1` as other players). A dropout of up to about 4 ticks is then repaired by the first packet after it, not a round trip later: 14 freezes and 2.1 s frozen against 16 and 2.7 s in 40 s of play at 60 ms with a 70 ms dropout every 1.5 s (`loss` check, 2026-12-24). An overdue acknowledgement alone does not count: far, clean players have those |
| `NHL_DEDICATED_RTT_RESEND` | `1` resend timers follow the measured RTT |
| `NHL_DEDICATED_TICKLOG`, `_TICKLOG_SAMPLE`, `_TICKLOG_DAYS` | tick log (below) |
| `NHL_DEDICATED_OBSERVER_KEY`, `_OBSERVER_MAX` | observer stream (below) |
| `NHL_DEDICATED_TELEMETRY_STDOUT` | `1` (set by Blaze's in-process provider when its telemetry is on; Rust relay): telemetry lines go to stdout as `{"ev":"telemetry","line":"..."}` |
| `NHL_DEDICATED_TELEMETRY_URL`, `_TELEMETRY_KEY` | test only, managed mode: post telemetry there (see Managed.cs below) |

### Player.cs and Roster.cs

`Player`: identifier, `IpEndpoint`, its `ReliableConnection`, `Slot`, `Ready`, the pending-input list with
weights, lag bookkeeping (`LagSinceMs`, `DropoutsMs`, `InMatchSinceMs`, `MatchStartSequence`, `JoinedMs`) and
counters (`StarvedTicks`, `Folds`, `InputsReceived`). Input rule (`EnqueueInput`): when the queue's tail is a
`Supersedable` input (weight below 255), the new input, of **any** kind, replaces it (a "fold", weight +1);
otherwise the new input appends with weight 1. A `Guaranteed` tail is never replaced.
Each queue entry stands for N original inputs and the consumed count sent to the owner is the sum of the
weights of the entries taken that tick (capped at 255). This keeps the owner's game applying the same inputs
as everyone else's; counting at replacement time desynced copies. Players never receive their own inputs.
`Roster`: `Mask` (bit i set = slot i present) and `Version` (byte, wraps mod 32, +1 per `UpdateRoster`).

### SyncVote.cs

Judges game-state sync records carried in inputs. A record exists when byte 2 of the input payload has bit
`0x80`; it is the last 12 bytes: tag byte (a per-copy frame count, ignored), 3 more bytes, then two big-endian
u32: game state and game time. `Add` keys records by game time; `Judge` (called from
`Dedicated.CheckSyncVote`) evaluates a time once all players' records are in or after `WaitMs` (2000 ms), and
only with records from 3+ currently connected players. Records from departed players do not supply
quorum: a pending vote with zero current contributors otherwise indexed an empty group list and
threw on the relay tick thread; one or two current contributors could incorrectly declare drift or
recovery. With fewer than three current contributors the expired record is discarded without a
judgment. Majority state wins; others are "out of step" (logs `DESYNC ... out of step`, then
`back in step`), and are returned for dropping only after `OutOfStepKickMs` out of step. A player with no
record of its own at a time 3+ others agree on keeps counting as out of step. No majority is logged at most
every 5 s. Sync records are only consumed after `_matchStartedMs >= 0`. Game side: `online/client/netplay/sync_vote.cpp`
(with 3+ players the game stops rewinding the lobby and leaves it to this vote). The record layout comes from
the game (as the code comments state: the tag byte comes from `sub_83210970`, which counts the frames a copy ran
in play and records every 10th; the state is a sum of every player's and the puck's position from
`sub_835443F8`). The vote goes by state alone; the tag differs between copies that ran one frame more or less.
These guest functions run in the simulation; the relay only reads their output.
Tests: `tools/tests/test_sync_vote.ps1` / `.cs` covers expired votes with zero, one, two and three current
contributors, and recovery without quorum, alongside the existing drift/kick checks.
`powershell -File tools/tests/test_sync_departures.ps1 -Out out/sync-departures` builds the full relay and
drives six UDP clients: three submit a partial vote and leave, while the other three continue beyond
the vote timeout. It checks continued input rounds and the surviving roster on both default and
precise clocks, and retains transcripts, the runner and tick logs in `-Out`.
See [the November 25 investigation](../online/desync-investigation-2026-11-25.md) for the production
evidence and the limits of this fix.

### Protocol/ (wire format, reliable layer)

Wire format (DirtySDK-style UDP, from analysed captures; big-endian):
- Header, 8 bytes: u32 `rawSeq` then u32 `ack`. `rawSeq` = `(additionalSubpackets << 28) | (unknown << 24) |
  sequence(24 bits)`. `PacketHeader.IsSignalPacket` = sequence 1..4; `IsReliablePacket` = sequence >= 256.
  `ReliableConnection.SequenceMax` = 16777215 (as an ack: "nothing accepted yet").
- Signal packets (no body; the value rides in `ack`): `SignalType` `ConnectionRequest`=1 (ack = player
  identifier), `ConnectionAccept`=2, `Disconnect`=3, `ResendRequest`=4 (ack = missing sequence).
  Types: `ConnectPacket`, `ConnectionAcceptPacket`, `DisconnectPacket`, `ResendRequest`, interface `ISignalPacket`.
- Reliable body: sub-packet entries. Each entry is `payload [12-byte SyncBlock] kindByte` (kind last; bit
  `0x40` = `SyncBlock.SyncFlag` says a sync block precedes it). With `additionalSubpackets > 0` earlier entries
  are followed by a trailing size (1 byte if <= 0xFA else 2 bytes: `251 + (b1 | ((b0-251) << 8))`) and decoded
  last-first (`PacketDecoder.DecodeReliableSubPackets`). `PacketEncoder` never bundles: the relay sends one
  sub-packet per packet.
- `SyncBlock` (12 bytes): reflected timestamp u32, local timestamp u32, reported latency i16, packets since
  last sync u8, and a size byte (12). Used for RTT and acks of liveness.
- `SubPacketType`: `Sync`=0x00, `LobbyMessage`=0x01, `PlayerInput`=0x03, `CombinedInputs`=0x04 (outbound only),
  `Readiness`=0x09, `RosterUpdate`=0x0B (outbound only). The decoder throws on `CombinedInputs`/`RosterUpdate`.
- `PlayerInputSubPacket`: kind byte (`InputPayloadKind` `Empty`=1, `Guaranteed`=2, `Supersedable`=3,
  `Disconnected`=4) plus payload.
- `CombinedInputSubPacket` (encode only): byte consumed count, byte roster version, one 4-bit input kind per
  other player (packed two per byte), a length byte for every entry except the last, then the payloads.
  `PlayerCount` is set by the relay but not written to the wire.
- `ReadinessSubPacket`: two flag bytes + 5 padding bytes (7). `RosterUpdateSubPacket`: version byte + u32 mask.
  `LobbyMessageSubPacket`: opaque payload (a NetGameLink stream fragment). `SyncSubPacket`: sync block only.

`ReliableConnection` (one per player or observer): outgoing sequence starts at 256 and so does the expected
incoming one. Keeps unacked packets and their send times. `AcknowledgeUpTo`, `TryAcceptIncoming` (returns the
gap's first missing sequence; the relay then sends a `ResendRequest`, at most once per 50 ms via
`RequestResend`). Resends are capped go-back-N bursts: `RetransmitFrom` resends the requested sequence and up
to `RetransmitBurst` (24) after it, a request the last burst already covers waits `RetransmitRequestIntervalMs`
(150); `RetransmitOverdue` (every tick) starts a burst when the oldest packet waited `RetransmitTimeoutMs` (300).
A connection that needed a resend gets every packet twice for `RedundantForMs` (5000). `BuildAndSendSyncPing`
sends a Sync sub-packet carrying the echo and local timestamp; `OnSyncReceived` feeds `RttEstimator`
(smoothed, RFC 6298 1/8 gain, `TimeoutMs = max(100, srtt + 67)`). Stats counters (`ResendRequests`,
`Retransmits`, `Redundant`, `IncomingAccepted/Old/Ahead`, ...) feed NETSTATS and telemetry.
Outgoing packets pass `LagSim` when enabled.

Copies of rounds (Rust relay, 2026-12-24): the game takes packets in order, so one lost round froze the picture for a
round trip and more. Each round now brings a copy of the one before it. Harness check `loss`, 40 s, 2% lost:
freezes over 80 ms 6 before, 0 with it (60 ms round trip, 434 ms frozen before); 8 before, 0 with it (180 ms, 1,664 ms
frozen before). A burst that takes the round and its copy still needs a resend: about 9 freezes, 265 ms at worst, no better
than before. `NHL_DEDICATED_RTT_RESEND=1` made no difference in the same runs and stays off. Cost: about twice the
packets to players away from the server (rounds are 20-70 bytes in small matches).

Receive buffers: the relay asks for 1 MB and the tunnel for 4 MB (the default is 208 KB; production had dropped 59,058
datagrams on full buffers by 2026-12-24, `nstat -az UdpRcvbufErrors`). Linux gives at most `net.core.rmem_max`, so the
server needs a higher limit: production has 7500000 (and `rmem_default` 1048576, which also covers relays that ask for
nothing) in `/etc/sysctl.d/90-rinkside-net.conf` since 2026-12-24.

`LobbyFragmentGrouper<T>` (`NHL_DEDICATED_LOBBY_GROUP=<bytes>`): the game reassembles lobby messages in
arrival order with no sender field, so two senders' fragments must not interleave. While one sender's message
is open (a fragment as long as a full fragment keeps it open), other senders' fragments are held; held ones
release in order. `HoldLimitMs` 500 releases a stalled message. The fragment header layout is unproven
(experiment D3): a fragment shorter than the full size ends a message (inferred from the code comments).

The fragment layout is now known (rig tick log 2026-12-19: 150 fragments, 125 messages, every one closed exactly):
a 12-byte header, `osdk`, the stream's kind (`osdk`, `brcs`, `sync`), then the whole message's size as a big-endian
u32, followed by up to 200 bytes of the message (full fragments are 212 bytes). The Rust relay
(`crates/relay/src/protocol/lobby_group.rs`, `observer/lobby_assembler.rs`) groups every relay's lobby messages by
that size, always on: a sender's message stays open until its fragments carried that many bytes, so one that ends
on a full fragment closes at once. Without grouping (prod until 2026-12-19, the variable was never set) two
humans' CreatedPlayer records (653 bytes, 4 fragments, sent by every copy at once while the match loads) reached
the other copies interleaved, the game's single reassembly buffer lost one of them, and those copies built a CPU
player in place of that human: an EASHL split at the puck drop with the minority his copy and the other sender's.
Relay harness check `lobby-messages`.

### TickClock.cs, LagSim.cs, LagProfile.cs

`TickClock(periodMs)`: `WaitNext()` returns how many ms late a tick started when that re-anchored the schedule
(half a period or more late), else 0. Uses a Windows high-resolution waitable timer (P/Invoke to
`kernel32`) with a 0.3 ms spin tail, else `Thread.Sleep` plus a 1 ms spin tail. Test and bench:
`tools/tests/test_tick_clock.ps1`, `tools/tests/bench_tick_clock.cs`.

`LagSim` (test only; `LagSim.Instance` is null unless `NHL_DEDICATED_LAG` parses): per-endpoint network
trouble on both receive (`Dedicated.ReceiveLoop`) and send (`ReliableConnection.SendRaw`). Spec:
`<ip>[:port]` then settings, `;` separates profiles; positional `delay,jitter[,loss[,start[,length[,every]]]]`
and/or named `delay= jitter= loss= start= length= every= burst=<chance>:<mean packets> hitch=<every s>:<ms>
cut=<mean s between>:<mean ms>` (Rust relay only: a dead link for a time, as Wi-Fi drops; `burst` counts packets instead) `
seed= dir=up|down|both`. `up` is packets to the relay. Jitter is queue-like (no reordering). First matching
profile wins; seeded runs are reproducible. A bad spec logs `LAGSIM spec ... not understood` and disables it.
`LagProfile` is dependency-free so `tools/tests/test_lag_profile.ps1` compiles it alone. Never set in production.

### Telemetry/

- `TelemetrySink` (static): queue of NDJSON lines for the match server's `/api/server/telemetry`
  (`MaxQueued` 20000, `MaxBatchBytes` 256 KiB). `Enabled` is false until a forwarder turns it on, so a relay
  run on its own produces no telemetry; in the Blaze process `online/blazeserver/TelemetryForwarder.cs` enables
  it and drains it every 10 s. The Rust relay is always a child process: with `NHL_DEDICATED_TELEMETRY_STDOUT=1` it
  hands its lines to the node code in Blaze on stdout (`sink.rs`, `Piped`, a thread of its own), and Blaze posts them
  with its own, so a relay never holds the match server's key. Without it (a remote node) they are not made; production
  recorded no `player` or `ticks` lines from 2026-12-03 until this was added. Line format `TelemetrySink.Line`: `{v:1, src, game, ts(ms), kind, ...}`; null fields
  are omitted. Slots only; never an address or name.
- `TelemetryUploader`: posts batches (`X-Server-Key` header, `application/x-ndjson`) every 10 s or on
  `TelemetrySink.Wake`; on any failure it drops the queue (counted) so nothing piles up.
- `RelayTelemetry` (per relay, tick thread only; created only when `gameId != 0 && TelemetrySink.Enabled`):
  every `IntervalMs` (10000) a `ticks` line (`interval_ms_p50/p99/max`, `back_to_back`) and a `player` line per
  slot; events `join`, `ready`, `start` (reason `loaded` or `play`), `kick`, `syncvote`, `leave`, `end`.
- `PlayerStats` fields per interval: `rtt_ms`, `jitter_ms`, `uplink_gap_max_ms`, `resend_requests`,
  `retransmits`, `arrival_offset_ms_p50/p95`, `backlog_max`, `folds`, `empty_ticks`, `catchup_ticks_caused`,
  `silences` (gaps >= 300 ms), `endpoint_changes`. Tests: `tools/tests/test_relay_telemetry.ps1`.
- Event/line contract and the receiving side: `documentation/servers/matchserver.md` (`online/matchserver/telemetry.py`).

### Telemetry/TickLog.cs (tick log)

`NHL_DEDICATED_TICKLOG=<dir>` turns it on (default off); `_TICKLOG_SAMPLE` (0-1, default 1) logs that share of
matches; `_TICKLOG_DAYS` (default 14) deletes older `tick-*.jsonl` when a new log starts. File:
`<dir>/tick-<game>-<utc yyyyMMdd-HHmmss>-<port>.jsonl`. One JSON object per line, each with `t` (ms on the
relay clock) and `k` (kind). The tick thread only queues (`MaxQueued` 8192; extras are dropped and counted);
a `TickLog` writer thread writes. Kinds:

| `k` | Fields |
|---|---|
| `setup` | `game`, `port`, `max`, `tps`, `unix_ms` (wall clock at t=0); always first |
| `join` / `leave` | `slot`, `shared_address` / `why` |
| `roster` | `v`, `mask` |
| `lobby` | `slot`, `seq`, `n` (forwarding order), `p` (base64 bytes) |
| `ready`, `start`, `play` | `slot` (ready); `start` = all ready; `play` = first sync record |
| `tick` | `n`, `cu` (1 = catch-up), `rv`, `e`: per player `{s slot, k input kind, c consumed count, p base64 payload}` |
| `observer` | `ev` = `connect`/`join`/`leave`/`snap`, plus `name`, `why`, `x`, `bytes` |
| `end` | `dropped`; written last; on disk when `Close()` returns |

Tick lines are formatted by `TickLog.Format` from pooled `TickLine` objects (byte-identical to the
anonymous-object serialisation they replaced). Ticks with nothing sent leave a jump in `n`. The Rust node
ships these files off-host: `documentation/servers/zamboni-node.md`; the match server stores them
(`online/matchserver/ticklogs.py`).

### ObserverStream.cs, ObserverToken.cs (spectating)

Specs: `documentation/archive/netcode-research/observer-spec.md`, `documentation/online/spectating-live-join.md`,
`documentation/online/spectating.md`. Active only when `NHL_DEDICATED_OBSERVER_KEY` is set (`ObserverStream.Open`
returns null otherwise); `NHL_DEDICATED_OBSERVER_MAX` caps observers (default 64). Observers are **never** in
`_players`: no slot, no roster bit, no vote, no kick.

- A TCP listener on the same port number as the UDP port (bound to the same address as the relay).
  Hello line `RSOBS 1 <token>\n`; answer `OK\n` or `NO <why>\n` (`bad-token`, `wrong-game`, `expired`, `full`,
  `not-a-player`, `bad-size`, `bad-checkpoint`) and close. Max 512 hello bytes, 5 s timeout, 20 hellos per
  address per minute.
- `ObserverToken`: `"<gameId>:<expiryUnix>:<mac>:<name>"`, mac = first 32 lowercase hex chars of
  HMAC-SHA256(key, `"<gameId>:<expiryUnix>:<name>"`). Blaze mints it, the relay checks it with the same shared
  key (`ObserverToken.Make/Check`, fixed-time compare). `Revoke(name)` (static by game id, or the managed
  stdin command `revoke`) ends the stream and refuses that name. One stream per name: a good hello drops any
  live stream with the same name (and does not count it toward `full`).
- Frames after `OK` (little-endian: u32 length of what follows, u8 type): `TICK`=1 (u32 relay tick, flags bit0
  catch-up, roster version, count, then per connected player slot/kind/u16 length/input), `LIVE`=2 (about once a
  second: newest tick the stream may send), `LOBBY`=3 (lobby messages forwarded once TICK rounds began),
  `SNAP`=4 (a faceoff checkpoint `RSC1`). A joiner gets the newest SNAP, then the whole log from its first
  round. Lobby messages forwarded before the first round go to the observer's game over its DirtySDK connection
  (`PreMatchLobby`, `SendLobby`).
- Checkpoint uploads: a player's game connects to the same TCP port from its own address with `RSC1 1` (store)
  or `RSC1 2` (faceoff agreement). Only from player addresses (`IsPlayer`). Every upload is a vote for its
  faceoff (an address has as many votes as players at it, `SlotsAt`). A faceoff is its ordinal
  (SitcomData+0x44), not `x`: copies' `x` can differ after presentations. The ordinal starts over every
  period, so a vote joins a faceoff only with `x` within 1800 records (60 s) of its first vote's and the same take
  tick (offset 16: overtime faceoffs and shootout attempts repeat ordinals seconds apart, and an attempt once got
  an overtime faceoff's decision, issue #368; two milestones never share a take tick); a checkpoint
  with no ordinal (not version 2) is its `x`'s alone. Votes are grouped by take tick and archive (what a copy loads). A faceoff is
  decided (`Decide`) as the checkpoint more than half the match's current players voted for; failing that,
  once every player voted, once the votes still to come could not make another checkpoint a majority (at once
  in a 2-player match, issue #367), or `AgreeWaitMs` (1000 ms, under the game's 1.5 s) after its first vote, as
  the first checkpoint taken for it, so a split (a 2-player match's two differing archives) is still healed. The
  decision is kept: every `RSC1 2` for that faceoff gets `C1 <len>\n` and the same checkpoint, or `SAME\n` when
  its own take tick, archive and height-scale trailer are the decision's (`SameLoad`: no ~20 KB echo; an older
  client reads any non-`C1` answer as keep-your-own). An `RSC1 2` waits for the decision (woken by `Agreement.Done`), and it is appended as the SNAP. Known limit: with no majority the first uploader
  still decides (always so in a 2-player match). The 32 newest faceoffs are kept, oldest out.
  `CheckpointCompare` compares all players' checkpoints per faceoff (`C1 record X: N copies agree|differ in ...`).
- Observer's game as a connection: `Dedicated.ObserverPacket` / `ObserverReceive` treat an observer's address as
  a hidden DirtySDK peer (accept, roster, readiness, acks only; a flood, over 300 packets/s
  beyond its answers to ours, or 30 s of silence drops it). On loopback a player reservation does not take an observer's address.
- Performance design: one shared log of pooled 64 KiB blocks (256 KiB in memory, older blocks spill to a temp
  file, unlinked as it opens on Linux; 32 MiB before 2026-12-26, which a match never reached, so it grew by 0.1 MB a
  minute or more to its end), one fan-out thread, non-blocking sends, drop an observer 30 s behind (5 min for a joiner's first
  catch-up). The fan-out is also woken to spill when nobody watches. A taken TCP port disables observers,
  never the match.
- `ObserverStream.Hello` (static event) fires on a good hello so Blaze can pin an observer's sign-in to that
  address (managed relays emit it as the `observer_hello` event).
- `LobbyAssembler` (in `ObserverStream.cs`): rebuilds whole lobby messages (starting at the literal `gamedata`)
  from fragments for LOBBY frames: the buffer the game's `osdk` receive (`sub_8320F290`, per the code comment)
  takes. Layout is a hypothesis (comment in code). UI-independent; it does not change player inputs. A message
  that grows past 65535 bytes (the LOBBY length field) is dropped.
- Tests: `tools/tests/test_observers.ps1`, `tools/tests/test_observer_relay.ps1` (uses `SynthClient.CombinedLog`).

### Managed.cs, ManagedCommand.cs (child of rinkside-node)

`ZamboniDedicated --managed --port <1-65535> --max-players <1-12> [--tps n (30)] [--log-level 0-6 (2)]
[--game-id n]`. Parsed by `ManagedArgs.Parse` (all values numeric, unknown flag fails). Runs
`new Dedicated(tps, maxPlayers, port, standalone:false, gameId)`; NLog goes to **stderr only**; writes no files
(except the optional tick log via env). stdout is flushed JSON lines (single lock); stdin is JSON lines:

| stdin `cmd` | Effect | stdout reply |
|---|---|---|
| `{"cmd":"join","id":u32,"slot":u8,"ip":"<ip>"}` | `AddJoiningPlayer` | `{"ev":"join_result","id":N,"ok":bool}` |
| `{"cmd":"stop"}`, or stdin EOF | stop | `{"ev":"stopped"}` then exit |
| `{"cmd":"revoke","name":"<n>"}` | `RevokeObserver` | `{"ev":"revoked","name":"<n>"}` |
| `{"cmd":"kick","slot":u8}` | `KickByVote` (vote kick) | `{"ev":"kicked","slot":N}` |
| anything else | ignored | `{"ev":"error","msg":"..."}` |

Other stdout events: `{"ev":"ready","port":N}` (first line), `player_leaving` (`slot`), `play_started`,
`observer_hello` (`name`, `ip`), `stopped`. Exit codes: 0 ok (including self-stop), 2 bad arguments, 3 UDP bind
failed, 4 stop did not complete within 1500 ms (`StopGraceMs`). Test only: with `NHL_DEDICATED_TELEMETRY_URL=<base url>`
a managed relay turns `TelemetrySink` on and posts its own lines to `<url>/api/server/telemetry` (header `X-Server-Key` =
`NHL_DEDICATED_TELEMETRY_KEY`), from one loop that flushes once more before the process exits; the relay harness's fake
match server uses it (`online/rust/crates/relay-harness`). The node never sets it, so production relays send none. The design doc (`documentation/servers/orchestrator-design.md`
section 5) does not list `--game-id`, `revoke`, `revoked` or `observer_hello`; the code does. Smoke test:
`tools/tests/test_managed_relay_smoke.ps1`. `ManagedCommand.cs` has no NLog dependency so it compiles alone.

Faceoff agreement uses the version-2 checkpoint's ordinal at offset 20 rather
than local queue-removal count X or record-header sequence. The header sequence
is producer metadata which the native simulation does not read (r8 feeder seam,
claim 4); it can differ for the same faceoff. The newest 32 ordinals are retained.
The ordinal starts over every period: a stored checkpoint answers only for X within `FaceoffMaxApart`
(1800 records, 60 s) of its own and only with the same take tick (issue #368: overtime faceoffs and shootout
attempts repeat ordinals seconds apart); one further away (the same ordinal in a later period) replaces it.
Without this the first faceoff after each intermission got the 1st period's opening checkpoint (0.31.5, 0.31.6).
Checkpoint X/R and spectator SNAP handling are unchanged. Rebuilt clients check
the ordinal before loading the archive. Both rebuilt client and relay are needed.

### CheckpointCompare.cs

`Parts` parses an `RSC1` version-2 checkpoint (R, take tick, ordinal, seq, skip counter, 96 bytes of staged
inputs, archive, sitcom 0x48, line, fight, sync counter, controllers). `Add`/`Judge` group copies per faceoff
and log differing parts and where bytes part (`Where`). Waits `WaitMs` (5000) for missing copies. Written to
diagnose faceoff-time divergence (prod game 2901 per the code comment). Client side: `online/client/spectating/c1_capture.cpp`,
`online/client/spectating/c1.h` (see `documentation/online/spectating.md`).

---

## Rust port (`rinkside-relay`)

`online/rust/crates/relay` (package and binary `rinkside-relay`) is a drop-in for `ZamboniDedicated`: the same
`--managed` flags, stdin commands, stdout events and exit codes (so `rinkside-node` runs it unchanged: set
`relay.command` to it), the same positional standalone CLI, UDP wire format, observer TCP stream, telemetry lines
and tick-log files, and the same env switches. Its module layout (one module per C# file) and why it uses plain
threads rather than tokio: `crates/relay/README.md`. It is judged by the black-box harness
`crates/relay-harness` (`documentation/workflows/testing-and-rigs.md`, "Relay harness"), which passes against the
C# relay first: all 23 checks pass on both, with the default and the precise tick clock. Build:
`cargo build --release -p rinkside-relay` in `online/rust`. Not deployed anywhere yet: production and the
node configs still run the C# relay (in Blaze's process or as `ZamboniDedicated --managed`).

Ported: everything in `ZamboniDedicated`, including `LagSim`/`LagProfile` (`lagsim.rs`: the same `NHL_DEDICATED_LAG`
syntax, queue-like delay workers per link and direction, and .NET's seeded `System.Random` re-implemented, so a
seed drops and holds the same packets as C#; the `INPUTDUMP` debug lines are there too). Known differences from the
C# relay:

- Default tick clock: the same loop (run every due tick; sleeps the exact time left, not whole milliseconds that end up to 1 ms early or late), but Rust's
  sleep uses a high-resolution timer on Windows, where .NET's `Thread.Sleep(1)` waits a 15.6 ms timer tick. Rounds
  go out closer to 33.3 ms apart (bench: C# p50 31.1 ms, p99 47.6 ms). The precise clock
  (`NHL_DEDICATED_TICKCLOCK=1`) sleeps with the same std timer and spins the last 0.3 ms, re-anchoring as before.
  Input latency is the same as C#'s on Windows and Linux, with either clock: an input goes into the first tick that
  starts after it arrives (bench `inputs_missed_tick_pct` 0-0.3 %, input-to-round p50 17-19 ms, half a tick, for
  both). An earlier Linux bench showing Rust at 31.7 ms against C#'s 7.9 ms measured the bench's single send clock
  against each relay's start-up time, not the relay ([rust-linux.md](rust-linux.md), "Relay").
- Start-up errors: a taken UDP port is exit 3 in managed mode as before; in the standalone CLI the C# relay died of
  an unhandled `SocketException`, the port logs it and exits 1. A bad `NHL_DEDICATED_BIND` is a clean bind error
  (exit 3 / 1) instead of an unhandled `FormatException`.
- Log lines keep the NLog layout and message texts, but the call site is the Rust file and line (`kicks.rs(…)`
  instead of `Dedicated.cs(…)`), Trace-level packet dumps are one short line, and debug-level decode errors use
  the Rust wording.
- An observer revoked while its hello is still being registered is dropped right after (the C# relay had the same
  window and kept such a stream until it closed).
- A reservation for a slot at or above `--max-players`: C# threw inside packet processing (packet dropped,
  logged); Rust logs a warning and drops the packet. Kept as in C#: a second reservation for an occupied slot
  replaces that player, and a full standalone relay does not answer a repeated ConnectionRequest of its own player.
- The tick log's lines are formatted when queued rather than on the writer thread (same bytes); its clock starts
  when the relay is constructed rather than when its tick loop starts (C#'s `setup` line had t 0 for that reason),
  and `unix_ms` stays the wall clock at t 0.
- The observer frame log copies at most 256 KB per observer per send instead of a gather send straight from the
  blocks; the memory cap is 256 KB (C# 32 MB); the harness joins late with most of the match in the file (`observer-late-join`).
- A panic on the tick thread is caught and logged like C#'s tick exceptions (`ServerTick: N failed`); a panic on an
  observer connection thread ends only that connection.


## ZamboniGameServerProvider

Starts one game server per Blaze game, over ZProtocol v3 (contract A in `documentation/servers/orchestrator-design.md`; byte
format also in `documentation/servers/zamboni-node.md`).

- `Program.cs` (`Main`): standalone exe; optional arg 0 = log level name; console commands `status`,
  `loglevel [level]`, `exit`. Not used when Blaze links the provider in-process (Blaze constructs
  `GameServerProvider` itself; see `online/blazeserver/Program.cs`, `GameServerCommunicator.cs`).
- `GameServerProvider.cs`: class `GameServerProvider`. `Config` (static) loaded by `InitConfig` from
  `game-server-provider-config.yml` in the working directory (created with defaults if missing; YamlDotNet,
  PascalCase keys). `Start()` begins `Listen()`: a `TcpListener` on `IPAddress.Any:ZProtocolPort`; one command
  per connection; sources must be in `MatchmakingServers` (others: `Blocked packet from`). Wrong `Version` is
  dropped. Commands (all from `ZProtocol`):
  - `ReserveInstanceCommand`: take a port from `PortPool` (none: reply `Status.NoCapacity`; Blaze then keeps
    the game peer hosted); on the first crossing of 80% `PortAlert` logs `PORT_ALERT in_use=.. capacity=..` and
    sends a `port_alert` telemetry event (via `TelemetrySink` if enabled, else a direct POST to
    `<MatchServerUrl>/api/server/telemetry` with `X-Server-Key`). `Topology == ZamboniTopology.Dedicated`
    creates `DedicatedInstance`, any other value `H2HRelayInstance`. Reply `ReserveInstanceResponse` with
    `GameInstanceInfo(PublicIp or auto-lookup, port)`. (Config.PublicIp `auto` calls an external IP service
    lazily via `PublicIp`.)
  - `DestroyInstanceCommand` (by Guid): stop, return port, Ok/Error.
  - `ResetAllInstancesCommand`: stop and remove every instance whose `GameProtocolVersion` is listed.
  - `PlayerJoiningCommand`: `instance.AddJoiningPlayer(slot, ip)`, Ok or Error.
  - `SendAsync(ip, port, command)` (static): used to send `PlayerLeavingCommand` back to Blaze and by Blaze's
    `GameServerCommunicator` to reach providers.
  - `PlayStarted` (static event, `RaisePlayStarted`): heard only by an in-process Blaze
    (`GameServerEvents.PlayStarted`), which uses it to time ranked forfeits from the puck drop.
- `GameServerProviderConfig`: `MatchmakingServers` (source allowlist; default 127.0.0.1 only, so a remote
  Blaze must be listed), `PublicIp` (`auto`: looked up once with a 10 s timeout; a failed lookup is retried at
  the next reserve, which answers `Error` meanwhile and leaks no port), `ZProtocolPort` 3737, `PortRangeStart`
  17600, `PortRangeEnd` 17700 (half-open, so 100 ports), `MatchServerUrl`, `MatchServerKey`.
- `PortPool`: FIFO queue of ports (freed ports go to the back), `Capacity`, `InUse`, `AlertPercent` 80; `TryTake`
  reports `alert` once when use first reaches 80% and again only after use dropped below it; `Return`.
- `GameInstance` (abstract): `Start`, `Stop`, `AddJoiningPlayer`, `InformPlayerLeaving`.
  `DedicatedInstance` runs an in-process `Dedicated(30, MaxPlayers, port, standalone:false, gameId)`, relays
  `PlayerLeavingAction` to Blaze at `<reserve source IP>:MatchMakerZProtocolPort` as `PlayerLeavingCommand`
  (no timeout set on the TCP connect or read, no retry; a failure is logged and dropped) and `PlayStarted` to `GameServerProvider.RaisePlayStarted`.
  `H2HRelayInstance` wraps `H2HRelay`: a UDP socket that forwards packets between the two players Blaze
  announced (`AddJoiningPlayer` -> `Announce(slot, ip)`, false once two other slots are announced). A datagram is
  taken only from an announced address (every loopback address counts as one): the first from an address binds
  that slot's endpoint, and with one player on that address a new source port replaces it (NAT rebinding);
  anything else is dropped. `InformPlayerLeaving` does nothing. If `Start` or the reply fails, the reserve
  removes the instance and returns its port.
- Known upstream bugs (from `documentation/servers/orchestrator-design.md` section 11, not fixed): an instance that fails to
  start stays in `Servers` and leaks its port; `ReadFrameAsync` has no line-length limit (in ZProtocol).

Topology values: `ZamboniTopology` (in the external ZProtocol project). The Rust node maps `0` and `1` to the
H2H forwarder and `2` to a relay process; the in-process provider treats anything other than `Dedicated` as
H2H. Production uses `ZamboniTopology: PeerHosted` (written by `tools/deploy/setup.sh`; also the default in
`online/blazeserver/ZamboniConfig.cs`) and the dedicated relay for Online Team Play; `VersusOnGameServer`
(default `true`) puts every other online game (Versus, Online Shootout, HUT, Play a Friend) on the relay too; clients need
the Versus repeat (`online/client/netplay/versus_repeat.cpp`, on by default). A matched pair whose direct path is faster plays peer
hosted instead (Blaze `PeerWhenFaster`, [blaze.md](blaze.md)).

### GameInstance.cs and DedicatedInstance.cs (per-file detail)

`online/zamboni/ZamboniGameServerProvider/GameInstance.cs`: `public abstract class GameInstance`, the base
for one reserved game server.
- Init-only properties: `GameId` (ulong), `Guid`, `Topology` (`ZamboniTopology`), `GameProtocolVersion`
  (string?, matched by `ResetAllInstancesCommand`), `Port` (ushort). Protected init-only:
  `MatchmakerIpAddress`, `MatchmakerZProtocolPort` (where `PlayerLeavingCommand` is sent back).
- Abstract: `Start()`, `Stop()`, `AddJoiningPlayer(byte slot, string ipAddress)` returning bool,
  `InformPlayerLeaving(byte slot)`.
- Subclasses: `DedicatedInstance` (below) and `H2HRelayInstance`. Created by `GameServerProvider` on
  `ReserveInstanceCommand` (see the section above).

`online/zamboni/ZamboniGameServerProvider/DedicatedInstance.cs`: `internal sealed class DedicatedInstance :
GameInstance`, the in-process dedicated relay (used when `Topology == ZamboniTopology.Dedicated`).
- Constructor `(ushort port, ReserveRequest request, string matchmakerIpAddress)` copies `GameId`, `Guid`,
  `Topology`, `GameProtocolVersion`, `MaxPlayers` and `MatchMakerZProtocolPort` from the request, and `Port`
  and the matchmaker IP from the caller. Nothing starts until `Start()`.
- `Start()`: `new Dedicated(ticksPerSecond: 30, maxClients: MaxPlayers, port: Port, standalone: false,
  gameId: GameId)`, then `Dedicated.Start()`, then subscribes `PlayerLeavingAction` to `InformPlayerLeaving`
  and `PlayStarted` to a private handler that calls `GameServerProvider.RaisePlayStarted(Guid)`. The
  subscription happens after `Start()` (inferred: an event raised inside `Start()` would be missed).
  The 30 Hz tick rate is hard-coded here (not from config).
- `Stop()`: `Dedicated?.Stop()`, then unsubscribes both handlers. It uses `Dedicated!` after the null-safe
  call, so calling `Stop()` on an instance whose `Start()` never ran throws `NullReferenceException`
  (matches the "failed start" leak noted above; caller behaviour on that exception is (unknown)).
- `AddJoiningPlayer(slot, ip)`: false if `Dedicated` is null, else `Dedicated.AddJoiningPlayer(slot, ip)`.
- `InformPlayerLeaving(slot)` is `async void`: `await GameServerProvider.SendAsync(MatchmakerIpAddress,
  MatchmakerZProtocolPort, new PlayerLeavingCommand(slot, Guid))`. Being `async void`, an exception from the
  send is not observable by the caller. The target is the reserve source IP, i.e. Blaze.
- Class and wire details of `Dedicated` itself: see "ZamboniDedicated" above.

---

## ZamboniSynth (test players)

`online/zamboni/ZamboniSynth` plays M matches of N fake players against a relay with the relay's own Protocol
classes. README: `online/zamboni/ZamboniSynth/README.md`. Used by the rig (`tools/analysis/rig_report.py` reads its
output; `documentation/workflows/testing-and-rigs.md`).

- `Program.cs`: options `--host` (start relays in this process on ports `relay-port + i`), `--matches`,
  `--players` (2-12), `--seconds`, `--relay-ip`, `--relay-port` (6767), `--client-port` (40000; client k of
  match i uses `client-port + i*players + k`), `--out` (default `out/synth`), `--desync MATCH:SLOT`. Steps all
  clients every 33.3 ms (busy-waits the last 16 ms), runs for `--seconds` after all matches start (30 s start
  timeout), then writes `synth.txt`, `clients.csv` (and `relay.log` with `--host`). Exit 0 if every match
  started, 1 if not, 2 for usage errors.
- `SynthClient.cs`: connect (ConnectionRequest every 200 ms), wait for a roster with all players, send
  Readiness, then one input per step. Every 5th input is `Guaranteed` with a 12-byte sync record that is the same
  across copies of a match (`state = hash(match, gameTime)`; `--desync` flips bit 0 from game time 20 on); the
  rest are `Supersedable` random-walk sticks. Behaves like the game: strict in-order receive, a
  `ResendRequest` on every packet after a gap, burst resend of 24 on a request. Collects tick intervals
  (`TickIntervalsMs`), resend counts and duplicates; `CombinedLog` optionally keeps every CombinedInputs payload.
- Environment: the relay in `--host` mode reads the normal `NHL_DEDICATED_*` variables (for example
  `NHL_DEDICATED_LAG`; see the lag test in the README).

---

## Project files (.csproj, .sln)

All three projects are .NET SDK-style, `OutputType` Exe, `TargetFramework` net8.0, `ImplicitUsings` and `Nullable`
enabled. NLog is pinned at 6.2.0 everywhere. Build with `dotnet build <file>.csproj` or the `.sln`.

### online/zamboni/ZamboniDedicated/ZamboniDedicated.csproj and ZamboniDedicated.sln
- Relay executable and library. Only dependency: `NLog` 6.2.0. No project references.
- Other projects reference this csproj to run relays in-process (`Dedicated`, `ObserverStream`, and so on).
- The `.sln` holds just this one project (Debug and Release, Any CPU).

### online/zamboni/ZamboniGameServerProvider/ZamboniGameServerProvider.csproj and ZamboniGameServerProvider.sln
- Packages: `NLog` 6.2.0, `YamlDotNet` 17.1.0 (config loading, see `GameServerProviderConfig.cs`).
- ProjectReference to `..\ZamboniDedicated\ZamboniDedicated.csproj` and to `..\..\..\..\ZProtocol\ZProtocol.csproj`
  (outside `online/zamboni`; resolve relative to the csproj folder, so it only builds if that checkout layout exists).
- The `.sln` lists three projects: this one, `ZProtocol` (as `..\ZProtocol\ZProtocol.csproj`, a different relative
  path than the csproj uses) and `ZamboniDedicated`. Gotcha: the `ZProtocol` path in the `.sln` and in the csproj
  disagree; the csproj reference is what `dotnet build <csproj>` uses.

### online/zamboni/ZamboniSynth/ZamboniSynth.csproj
- Packages: `NLog` 6.2.0. ProjectReference to `..\ZamboniDedicated\ZamboniDedicated.csproj` (needed for `--host`
  in-process relay mode). No `.sln` in this folder.

## Tests and related scripts (all under `tools/`)

`test_managed_relay_smoke.ps1` (managed relay stdio and exit codes), `test_orchestrator_e2e.ps1/.cs` (node plus
real relays), `test_relay_net.ps1/.cs`, `test_relay_telemetry.ps1/.cs`, `test_sync_vote.ps1/.cs`,
`test_tick_clock.ps1/.cs` (and `bench_tick_clock.cs`), `test_lag_profile.ps1/.cs`, `test_observers.ps1/.cs`,
`test_observer_relay.ps1/.cs`, `test_no_port_topology.ps1/.cs`, `test_node_link.ps1/.cs` (Blaze side of the
node link), `rig_report.py` (pass/fail per scenario folder; `test_rig_report.py`), `probe_ticks.py`.
Details live in `documentation/workflows/testing-and-rigs.md`.

## Gotchas

- Lockstep: changes to which inputs go to which tick (`BuildAndSendCombinedInputs`, catch-up ticks, input folds,
  consumed counts) change what every game simulates and can desync copies. UI-independent; server side only.
- The relay knows players by exact endpoint (address and port). A NAT port change makes a player's packets go
  unanswered (`ENDPOINT` log line).
- `Dedicated` binds its UDP port in the constructor; a taken port throws before `Start()`.
- Only the relay's own address may answer a game (`NHL_DEDICATED_BIND` for second local stacks).
- `README` numbers in `online/zamboni/README.md` for the lag kick differ from the code; trust the constants.
- A kick means Disconnect plus `RemovePlayer`; the Blaze server then ends or forfeits the game by its own rules.
- Static state: `LagSim.Instance`, `TelemetrySink`, `ObserverStream.Streams`, `SyncVote.OutOfStepKickMs` are
  process-wide; with in-process relays (Blaze, `ZamboniSynth --host`) all relays share them.

## Protocol/Packets/** reference (per file)

All under `online/zamboni/ZamboniDedicated/Protocol/Packets/`, namespace `ZamboniDedicated.Protocol.Packets[.Signaling|.SubPackets]`. These are pure data/serialisation types with no I/O: framing, sequencing and acks live in `Protocol/PacketDecoder.cs`, `PacketEncoder.cs` and `ReliableConnection` (see "Protocol/" above). All multi-byte integers are big-endian. Tick/lockstep content (input payloads) is opaque to these types; they only move bytes.

| Concept | File and symbol |
|---|---|
| A whole datagram (header + sub-packets) | `Packet.cs` `Packet` |
| 8-byte header, bit layout, signal/reliable tests | `PacketHeader.cs` `PacketHeader`, `FromRaw`, `ToRawSeq` |
| Sub-packet contract | `ISubPacket.cs` `ISubPacket` |
| 12-byte timing block | `SyncBlock.cs` `SyncBlock` |
| Connect / accept / disconnect / resend signals | `Signaling/*.cs` |
| Sub-packet kinds (wire byte) | `SubPackets/SubPacketType.cs` |
| Client input, relay broadcast, readiness, roster, lobby bytes, sync-only | `SubPackets/*SubPacket.cs` |

### Packet.cs: `Packet`
Sealed class: `Header` (`PacketHeader`, init-only) and `SubPackets` (`IReadOnlyList<ISubPacket>`, default empty). `ToString` pretty-prints header and each sub-packet (used by packet logging). Signal packets carry an empty list.

### PacketHeader.cs: `PacketHeader`
Readonly struct. Fields: `AdditionalSubpackets` (0..15), private `Unknown` (0..15, a "meta" nibble; meaning unknown), `SequenceNumber` (24 bits), `Acknowledgment` (u32). The constructor throws `ArgumentOutOfRangeException` for nibbles above 0xF or a sequence above `ReliableConnection.SequenceMax`.
- Raw word: `rawSeq = (AdditionalSubpackets << 28) | (Unknown << 24) | SequenceNumber`; `FromRaw(rawSeq, ack)` / `ToRawSeq()` convert. The ack is the second u32 and is not masked.
- `IsSignalPacket` = sequence 1..4; `IsReliablePacket` = sequence >= 256; `SignalType` (nullable) = the sequence cast to `SignalType` when it is a signal. Sequences 5..255 are neither (unknown use).
- Gotcha: because `Unknown` is private and is not exposed, a decoded header re-encodes with the same nibble only through `ToRawSeq`.

### ISubPacket.cs: `ISubPacket`
Members: `Kind` (`SubPacketType`), `Sync` (`SyncBlock?`, settable; the optional sync block that rides with the entry), `EncodedSize` (body bytes, excluding sync block and kind byte), `Decode(ReadOnlySpan<byte> payload)` and `Encode(Span<byte> destination, out int bytesWritten)`. The kind byte, the `SyncFlag` bit and the trailing size bytes are written by `PacketEncoder`, not by the sub-packet.

### SyncBlock.cs: `SyncBlock`
Readonly record struct, 12 bytes (`Size`), `SyncFlag` = 0x40 (set in the entry's kind byte when the block is present).
Layout: `[0..4)` `ReflectedTimestamp` u32, `[4..8)` `LocalTimestamp` u32, `[8..10)` `ReportedLatencyMs` i16, `[10]` `PacketsSinceLastSync` u8, `[11]` = 12 (the size byte, written by `Encode`, ignored by `Decode`). `Decode(ReadOnlySpan<byte>)` and `Encode(Span<byte>)` are the only methods. Used for RTT (`RttEstimator`) via `ReliableConnection.BuildAndSendSyncPing` / `OnSyncReceived`.

### Signaling/
Signals are headers only (empty `SubPackets`, `additionalSubpackets` 0, `unknown` 0). The payload value rides in the header `Acknowledgment` field. Each record struct implements `ISignalPacket.ToPacket()`.

| File | Type | Sequence (`SignalType`) | Ack field carries |
|---|---|---|---|
| `SignalType.cs` | enum `SignalType` | `ConnectionRequest`=1, `ConnectionAccept`=2, `Disconnect`=3, `ResendRequest`=4 | n/a |
| `ConnectPacket.cs` | `ConnectPacket(uint PlayerIdentifier)` | 1 | player identifier; `FromHeader(header)` parses it |
| `ConnectionAcceptPacket.cs` | `ConnectionAcceptPacket(uint PlayerIdentifier)` | 2 | player identifier (no `FromHeader`: outbound only) |
| `DisconnectPacket.cs` | `DisconnectPacket(uint PlayerIdentifier)` | 3 | player identifier (no `FromHeader`) |
| `ResendRequest.cs` | `ResendRequest(uint MissingSequenceNumber)` | 4 | first missing reliable sequence; `FromHeader` parses it |
| `ISignalPacket.cs` | interface | n/a | `Packet ToPacket()` |

### SubPackets/SubPacketType.cs
`SubPacketType : byte`: `Sync`=0x00, `LobbyMessage`=0x01, `PlayerInput`=0x03, `CombinedInputs`=0x04, `Readiness`=0x09, `RosterUpdate`=0x0B. Direction (from the decoder/Dedicated, see "Protocol/" above): `CombinedInputs` and `RosterUpdate` are relay-to-client only.

### SubPackets/ per type
| Type (file) | Wire body | `EncodedSize` | Notes |
|---|---|---|---|
| `SyncSubPacket` | empty (only the `SyncBlock`) | 0 | `Decode` throws `ArgumentException` if payload is not empty |
| `LobbyMessageSubPacket` | raw bytes (`Payload`) | `Payload.Length` | Opaque NetGameLink lobby fragment; `Decode` copies, `Encode` writes back. Forwarded without the sender's sync block (`Dedicated` clears `Sync`) |
| `PlayerInputSubPacket` | `[InputKind byte][Payload...]` | `1 + Payload.Length` | Client input for one tick; also used as the per-player entry inside a combined packet. `Decode` and `Encode` both work |
| `CombinedInputSubPacket` | see below | formula below | Encode only; `Decode` throws `NotImplementedException` |
| `ReadinessSubPacket` | `[ready][ready][5 padding bytes]` | 7 | `Decode`: `Ready = p[0] != 0 && p[1] != 0`; the ctor `ReadinessSubPacket(bool)` zero-pads; `Encode` writes both flag bytes then `Padding` |
| `RosterUpdateSubPacket` | `[Version u8][Mask u32]` | 5 | Built from a `Roster` (`Version`, `Mask`); `Decode` also exists though the relay only sends it |

`InputPayloadKind : byte` (in `PlayerInputSubPacket.cs`): `Empty`=1, `Guaranteed`=2, `Supersedable`=3, `Disconnected`=4. The payload meaning is game-defined (unknown here).

`CombinedInputSubPacket` encoded layout, N = `OtherPlayers.Count` (entries are `PlayerInputSubPacket`, one per other player in roster order (inferred from `Dedicated.BuildAndSendCombinedInputs`)):
1. byte 0: `RecipientInputsConsumedSinceLastTick`; byte 1: `RosterVersion`.
2. `ceil(N/2)` bytes of 4-bit input kinds, entry i in nibble `i % 2` (low nibble first) of byte `i / 2`.
3. `max(0, N-1)` length bytes, one per entry except the last (last length is implied by the remaining bytes); a payload over 255 bytes would overflow this (cast to byte; (inferred) not expected).
4. The payloads back to back.
`EncodedSize = 2 + (N+1)/2 + max(0, N-1) + sum(payload lengths)`. With N = 0 (last other player left a head-to-head game) only the 2 header bytes are sent. `PlayerCount` is carried on the object for logging but is not written.

### Gotchas
- `EncodedSize` excludes the kind byte and sync block; the encoder adds them (see `PacketEncoder`).
- `ReadinessSubPacket.Decode` indexes `payload[1]`, so a body shorter than 2 bytes throws; ready is true only if both flag bytes are non-zero.
- Several `ToString` implementations are only for logs; do not parse them.
