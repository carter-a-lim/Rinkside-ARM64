# Spectating, end to end

What a player sees and presses (Spectate, Drop In, the spectator's menu): [spectate-and-drop-in.md](spectate-and-drop-in.md).

Spectating lets a player watch a live relay-hosted match from inside their own running game, or from the website's Watch button, with no second game copy for players. The spectator is a normal game process that runs a hidden "observer role": it joins the Blaze game as an '@' member, receives every player's confirmed input from the relay over a TCP stream, and replays the match locally in lockstep without sending anything. Code lives in `online/client/observer*.cpp/h`, `online/client/spectating/rink_feed.cpp`, `online/client/spectating/spectate_remote.cpp`, `online/client/spectating/spectate_ui.*` (game); `online/blazeserver` (mint, tickets, fences); `online/zamboni/ZamboniDedicated` (relay stream); `online/matchserver/spectate.py` (website side). Design docs: `documentation/online/spectating-design.md`, `documentation/online/spectating-live-join.md`, `documentation/online/spectate-ui.md`, `documentation/online/spectating-test-plan.md`, `documentation/archive/netcode-research/observer-spec.md` (the spec and the contract list C1-C11). Related: [simulation-and-netplay.md](../game/simulation-and-netplay.md), [client-online.md](client-online.md), [blaze.md](../servers/blaze.md), [zamboni.md](../servers/zamboni.md), [matchserver.md](../servers/matchserver.md), [hooking-guide.md](../re/hooking-guide.md).

Status words used by the code and docs: CONFIRMED / HYPOTHESIS. The in-repo docs say much of this was built and run in rig runs (live-j2, relay-1, relay-4, watch-N, pd-N, native-1), but some UI paths and the rink feed are explicitly "not verified". This doc marks the same limits.

## Where is ...

| Concept or task | File and symbol |
|---|---|
| Is the observer role on right now | `online/client/spectating/observer_session.cpp` `nhl::observer::On()`; declared in `online/client/spectating/observer.h` |
| Turn role on/off (NHL_OBSERVER env, or a Blaze game with RSOBS) | `observer_session.cpp` `OnGame`, `TurnOff`, `Abort`; `SpectateSession` class in `observer.h` |
| Who calls `OnGame` every net pump | `online/client/match/match_rules.cpp` (end of the function that reads game attributes) |
| Role hooks that mute the observer's sends / setup (spec 6.2) | `online/client/spectating/observer.cpp` (`extern "C" REX_FUNC(sub_...)`) |
| TCP stream client, relay frames to merged records | `online/client/spectating/observer_feed.cpp` `StreamThread`, `FeedMerge`, `ApplyFrame`, `Queue` |
| Frame parsers, per-slot input rules, sync self-check (pure, unit-tested) | `online/client/spectating/observer.h` `ParseTick`, `ParseLive`, `ParseLobby`, `SlotRules`, `SyncCheck`, `FastForward` |
| Catch-up x8 clock | `observer_feed.cpp` `SetFast`, `kFastScale`; `observer.h` `kFastFrom`, `kFastUntil`; throttle hook `sub_83367988` |
| Mid-match join at latest faceoff (SNAP / C1) | `online/client/spectating/observer_join.cpp` `JoinGate`, `ForceSynching`, `Load`; checkpoint format `online/client/spectating/c1.h`; capture `online/client/spectating/c1_capture.cpp` |
| Menu walk for `NHL_OBSERVER=1` copies | `online/client/spectating/observer_walk.cpp` `Walk`, `OnAssetOpen`, `kAnchors` |
| Spectator camera (4 presets, keys) | `online/client/spectating/observer_camera.cpp` `ObserverCameraRefresh`, `InputThread`; hooked from `shared/gameplay/camera_director_lock.cpp` |
| Versus/HUT observers (2-player comm) | `online/client/spectating/observer_versus.cpp` `PairComm`, `ApplyPair`; rules `PairRules` in `online/client/spectating/observer_modes.h` |
| Full 12-player lobbies (alias index) | `online/client/spectating/observer_alias.cpp`; `observer.cpp` `sub_83214580` |
| Intermission A taps / own-flag 0x4 answer | `observer_join.cpp` `SpectatorATick`, `AutoConfirm`; `observer_alias.cpp` `sub_8360C910`; `shared/input/input_block.cpp` |
| Website Watch in the game (long-poll + join) | `online/client/spectating/spectate_remote.cpp` `Run`; `observer_session.cpp` `RequestSpectate`; `online/client/social/friends_invites.cpp` `AcceptGameInvite` |
| Live rink feed to website | `online/client/spectating/rink_feed.cpp` `Run`, `Sample`, `Post` |
| Spectator UI state/commands for patched movies | `online/client/spectating/spectate_ui.cpp` `ServeAsset`, `Current`, `Run`; movies `online/client/spectating/spectate_ui_assets.inc` (included by `shared/frontend/branding_assets.cpp`), `online/client/spectating/spectate_ui_assets.h` |
| Blaze mint endpoint, `/observers`, `/spectatable` | `online/blazeserver/Api/Api.cs` |
| Tickets, tokens, caps, refusals, mode, delay | `online/blazeserver/Observers.cs` |
| Spectate join, fences, attributes (RSOBS etc.) | `online/blazeserver/Components/Blaze/GameManager.cs` (`Spectate`, `ObserverCaller`, `ObserverMesh`, `ObserverAttributes`); `online/blazeserver/ServerGame.cs` (`AddObserver`, `WatchCountChanged`, `ObserverRelay`, `ObserverSlot`) |
| '@' sign-in | `online/blazeserver/Components/Blaze/AuthenticationComponent.cs` |
| Relay observer stream (TCP, frames, replay log, SNAP) | `online/zamboni/ZamboniDedicated/ObserverStream.cs`; token `ObserverToken.cs`; wiring in `Dedicated.cs` |
| Faceoff archive agreement / compare | `ObserverStream.cs` `TakeSnap`, `Vote`, `Decide`; `CheckpointCompare.cs` |
| Match server Watch requests, watchers, rink SSE | `online/matchserver/spectate.py` (`Observers`, `RemoteSpectate`, `RinkFeed`); routes in `online/matchserver/matchserver.py` |
| Operator rink copies | `tools/e2e/rink_observer.ps1` |
| Rig run with a third observer copy | `tools/e2e/otp_match.ps1 -Observer [-ObserverJoinAt s]` |
| Unit/server checks | `tools/tests/test_observer_feed.cpp`, `tools/tests/test_observer_pair.cpp`, `tools/tests/test_observers.cs/.ps1`, `tools/tests/test_observer_relay.cs/.ps1`, `online/matchserver/test_spectate.py`, `tools/re/check_spectate_assets.py`, `tools/content/test_spectate_texts.py` |

## 1. The big picture

### 1.1 Roles and data flow

```
 players' games --UDP DirtySDK--> relay (ZamboniDedicated) --CombinedInputs--> players
                                     |  also: TCP observer port = same number as the relay's UDP port
                                     v
        TICK / LIVE / LOBBY / SNAP frames (little-endian, framed)
                                     |
 spectator game (observer role) <----+      (spectator sends nothing after its hello)
   StreamThread -> g_frames -> FeedMerge -> OCUQ (OnlineControllerUpdateQueue) -> sim
```

Players also send faceoff checkpoints (C1) to the same TCP port (`RSC1 1/2` hello); the relay re-publishes the first one per faceoff as a SNAP frame, which late joiners use (section 5).

### 1.2 Two ways in

1. **In-game spectating (contract C8, the way players watch).** A signed-in player who is in no game sends JoinGame for an IN_GAME game. Blaze (`GameManager.Spectate`) turns it into a spectate join: it mints a ticket named `'@' + gamertag` and sends a spectator-only `NotifyGameSetup` whose game attributes carry `RSOBS` (token), `RSREL` (relay `ip:port`), `RSDLY` (delay, always 0), `RSMODE` (teamplay|versus|hut), and `RSGO` "1" for a match in progress. The game's network pump hook (`match_rules.cpp` -> `nhl::observer::OnGame`) sees RSOBS on the current game and turns the role on (`SpectateSession::kStart`), starting the stream. Entry points: the game browser row "In Progress" / A (stock JoinGame, patched UI), or website Watch (below). No menu walk.
2. **Internal mode `NHL_OBSERVER=1` (test rig, rink feed).** The role is on from process start; `observer_session.cpp` starts the stream at static init from `NHL_OBSERVER_TOKEN` / `NHL_OBSERVER_STREAM`; `observer_walk.cpp` presses the menus; the first game joined is the observer's. Not for players.

Website Watch (C10): site `POST /api/spectate` -> match server stores one request per account -> the viewer's own open game long-polls `GET /api/spectate/pending?wait=25` (`spectate_remote.cpp`) -> `nhl::observer::RequestSpectate(gameId)` -> `online::AcceptGameInvite(gameId)` fakes an accepted Xbox invite -> the game's invite flow sends JoinGame -> Blaze's C8 path as in 1. The game then POSTs the result to `/api/spectate/ack`.

### 1.3 Safety rules (what keeps spectating off the players)

- Default off everywhere: Blaze without `ObserverKey` refuses '@' sign-ins and has no mint endpoint; the relay without `NHL_DEDICATED_OBSERVER_KEY` opens no TCP port; the game without role on only calls through (every hook starts `if (!On()) return __imp__...`).
- Observers are never in `ServerPlayers`, `ReplicatedGamePlayers`, relay `_players`, `CombinedInputs`, roster mask, votes, kicks (observer-spec 4.1, 5.3).
- The observer game sends nothing: `sub_83142DB0` (osdk enqueue) is dropped, input driver `sub_8313A930` replaced, etc. (section 3.2).
- Spectating delay is 0 by decision (spec section 11.1/12: `Observers.DelaySeconds = 0`). Older docs mention 5/30 s; the code has no delay knob.

## 2. Environment variables, config keys, attributes, formats

### 2.1 Game environment (observer / spectate related)

| Variable | Where read | Effect |
|---|---|---|
| `NHL_OBSERVER=1` | `observer_session.cpp` (`g_env`), `observer_walk.cpp` (`g_walk`), `spectate_remote.cpp` | Role on from start; walk menus; the website-Watch poller never starts |
| `NHL_OBSERVER_TOKEN` | `observer_session.cpp` (stream start), `observer_walk.cpp` (game id = first `:` field), `rink_feed.cpp` (game id) | Token `<gameId>:<expiryUnix>:<mac>:<name>` |
| `NHL_OBSERVER_STREAM` | `observer_session.cpp` | Relay `ip:port` for the TCP stream |
| `NHL_OBSERVER_MODE` | `observer_session.cpp` (`g_mode`), `observer_walk.cpp` `ReadMode` | teamplay\|versus\|hut. Only checked against the game's own mode (`observer_versus.cpp CheckMode`); the walk currently joins by accepted invite so mode only logs/warns |
| `NHL_ONLINE_IP` | `observer_feed.cpp StreamThread` | Local address the stream socket binds (rig: several copies on one PC) |
| `NHL_LIVE_JOIN=0` | `observer_join.cpp` (`g_on`) | Turns the faceoff live join off: spectator plays the match from kickoff |
| `NHL_C1_DIR` | `observer_join.cpp NewestC1`, `c1_capture.cpp` | Rig: players write `c1_<X>_s<slot>.bin` there; spectator can read them (stream SNAP preferred) |
| `NHL_C1_AGREE=0` | `c1_capture.cpp` | Turns off faceoff agreement (players load the relay's decided archive for X: the majority's, else the first taken) |
| `NHL_VERSUS_REPEAT` (on unless `0`) | `observer_versus.cpp RepeatWanted`, `online/client/netplay/versus_repeat.cpp` | The observer's value must equal the players'; the mint answer cannot carry it |
| `NHL_DEV_PAD`, `NHL_DEV_PAD_REAL` | `observer_walk.cpp` (set via `_putenv_s`) | Scripted pad file (default a temp file) and "real pad also works" (default 1) |
| `NHL_PROBE=1`, `NHL_DET_CAMGATE=1` | probe / camera gate | Rig-wide; the observer logs and warns (`NoteCamera`) when CAMGATE is off and camera id is 5/0xB |
| `NHL_RINK_FEED`, `NHL_RINK_FEED_KEY`, `NHL_RINK_FEED_SCALE` | `rink_feed.cpp` | Match server base URL, post key, coordinate multiplier (default 1) |
| `NHL_SPECTATE_UI=0` | `shared/frontend/branding_assets.cpp` (`PrepareSpectateAssets`, `SpectateStateMovie`) | Serve the stock (unpatched) movies |
| `NHL_ONLINE`, `NHL_ACCOUNT_TOKEN`, `NHL_MATCH_SERVER` | `spectate_remote.cpp` start gate, `online/client/profile/account.h` | Needed for website Watch polling |
| `NHL_APT_TRACE=1` | (UI debug, per `documentation/online/spectate-ui.md`) | Logs the menus' `trace()` as `[apt] ...` |

### 2.2 Server environment and config

| Key | Where | Meaning |
|---|---|---|
| `ObserverKey` (`zamboni-config.yml`, `ZamboniConfig.ObserverKey`) | Blaze | Shared secret; empty = observers off. If unset in file, taken from `NHL_DEDICATED_OBSERVER_KEY` (`Observers.ShareKey`); if set, written to that env var for in-process relays |
| `NHL_DEDICATED_OBSERVER_KEY` | relay (`ObserverStream.Open`) | Same secret; unset = no observer port |
| `NHL_DEDICATED_OBSERVER_MAX` | relay | Max observers per relay (default 64) |
| `NHL_DEDICATED_LOBBY_GROUP` | C# relay (`LobbyAssembler`) | Fragment size marking message end for C3b LOBBY frames; the Rust relay reads each fragment's size header instead ([../servers/zamboni.md](../servers/zamboni.md)) |
| `MaxObserversPerGame` (default 50) | `ZamboniConfig` | Mint answers 429 past it |
| `ObserverAliasSlot` (default false) | `ZamboniConfig` | Observer takes game index/slot 12 (A2-12) instead of capacity-1 |
| `RINKSIDE_OBSERVER_KEY`, `RINKSIDE_BLAZE_API`, `RINKSIDE_RINK_KEY` | match server (`--observer-key-file`, `--blaze-api`, `--rink-key-file`) | See section 8 |

### 2.3 Game attributes (Blaze to game)

| Attribute | Set by | Meaning | Read in game |
|---|---|---|---|
| `RSOBS` | `GameManager.Spectate` (only in the spectator's own NotifyGameSetup) | Relay token for `'@'+gamertag` | `OnGame` (`SpectateSession` token flag, StartStream) |
| `RSREL` | same; `ServerGame` also gives players RSREL | Relay `ip:port` | `OnGame` (port is stored for `RelayPort()`, used by `c1_capture.cpp` too; stream address uses `online::ServerAddr()` plus that port) |
| `RSDLY` | same | Delay seconds (always 0) | `DelaySeconds()` (-1 on the env path) |
| `RSMODE` | same, and list entries | teamplay\|versus\|hut | `Mode()` |
| `RSGO` | `ServerGame.AddObserver` when game is IN_GAME | Joiner goes straight to the match load screen | `GoToMatch()` -> UI `go` flag |
| `RSWCH` | `ServerGame.WatchCountChanged` (at most once a second per game) | Number of observers | `WatchersOnThisGame()` |
| `RSLIVE` "1" (+ RSMODE, RSWCH) | `GameManager` game-list entry attributes (C9) | Marks a spectatable match in browser list entries only | Patched `gamebrowser.big` (UI) |

### 2.4 Wire formats

Token: `<gameId>:<expiryUnix>:<mac>:<name>`; mac = first 32 lowercase hex of HMAC-SHA256(key, `"<gameId>:<expiryUnix>:<name>"`). Expiry = mint + 6 h (`Observers.Lifetime`). Test vector in observer-spec section 2 (key `test-key`, game 42, expiry 1900000000, `@Observer1`).

Relay hello (client to relay, one ASCII line, at most 512 bytes, within 5 s): `RSOBS 1 <token>\n`. Answer `OK\n` or `NO <bad-token|expired|wrong-game|full|not-a-player|bad-size|bad-checkpoint>\n` then close. After `OK` the client must send nothing.

Frames (relay to observer): `u32 len` (bytes after it) | `u8 type` | body, little-endian. Max accepted by the game: 1 MiB, len 0 breaks.

| Type | Name | Body | Game parser |
|---|---|---|---|
| 1 | TICK | `u32 n` (relay tick) \| `u8 flags` (bit0 catch-up) \| `u8 rosterVersion` \| `u8 count` \| count x {`u8 slot`, `u8 kind` (1 Empty, 2 Guaranteed, 3 Supersedable, 4 Disconnected), `u16 len`, bytes} | `ParseTick` |
| 2 | LIVE | `u32 n`, newest relay tick the stream may send; about once a second | `ParseLive` |
| 3 | LOBBY | `u32 n` \| `u8 senderSlot` \| `u16 len` \| payload (the 'osdk' receive buffer: `"gamedata"`, router type at byte 8, body) | `ParseLobby` |
| 4 | SNAP | faceoff checkpoint bytes (`RSC1`, version, X, ...; see `c1.h`) | `StreamThread`: keeps newest by X (`SnapX`) |

Lobby messages forwarded before the match's first TICK round go over the observer's DirtySDK connection; later ones only as LOBBY frames (C3b).

A HUT or GM Connected match's team records come the same way (`RSTD 1\n` + `u32 length` + body, answered `OK`; to spectators as
frame 7, TEAMS: [spectate-and-drop-in.md](spectate-and-drop-in.md)). Team Play and EASHL players send only the two teams' and jerseys' ids that way (`RSTD` + `TMS1` + four u32, every player's copy, as its match setup is done), for a copy that joins before the first faceoff's checkpoint.

Player checkpoint hellos on the same TCP port: `RSC1 1\n` + `u32 length` + body (answered `OK`), and `RSC1 2\n` (agreement; answered `C1 <length>\n` + the checkpoint more than half the match's players sent for that faceoff, same take tick and archive, or `SAME\n` when the sender's own take tick, archive and scales are that checkpoint; with no majority once every player sent one or 1 s after the faceoff's first upload, the first checkpoint taken for it, so a split is still healed). A faceoff is its ordinal and take tick with X within 1800 records of its first upload's (the ordinal starts over every period and repeats within seconds in overtime and shootouts; copies' X can differ). The answer is kept: every copy gets the same one. Only from a connected player's address, one vote per player at that address; up to 64 KB. The faceoff's SNAP is that decided checkpoint.

Rink batch (C6): see section 7.

## 3. Game side: the observer role (`online/client/observer*.cpp`)

### 3.1 `observer.h` (API and pure helpers)

Declares the whole API used by the other files. Groups:

- **Contract C9 (front-end/any thread):** `Active`, `CatchingUp`, `CatchUpSecondsLeft`, `DelaySeconds`, `RequestLeave`, `CameraPreset`/`SetCameraPreset`/`NextFollowPlayer`, `WatchersOnThisGame`, `LiveGamesHint` (always nullptr), `RequestSpectate` (enum `SpectateRequest { Started, Busy, NotOnline, Failed }`), `RemoteSpectatePending`, `GoToMatch`.
- **Role internals:** `On`, `Abort`, `OnGame`, `Mode`, `LeaveRequested`, `NoteBehind`, `ResetRole`, `ResetCamera`.
- **Feeder:** `StartStream`, `StopStream`, `ResetFeed`, `SetSlotMap`, `FeedMerge`, `NormalSpeed`, `NewestSnap`, `RelayPort`, `FeedIdle`, `NoteOwnSync`, `InjectLobby`.
- **Join:** `JoinAct { kPush, kDrop, kHold, kPushAgain }`, `JoinGate`, `JoinReset`, `JoinApplyXEntry`, `SpectatorATick`, `AutoConfirm`.
- **Misc hooks' entries:** `NoteCamera` (called from `online/client/netplay/sim_camera_gate.cpp`), `OnAssetOpen`, `OnStartMatch` (walk).
- **Header-only, guest-free, unit-tested by `tools/tests/test_observer_feed.cpp`:**
  - `SpectateSession` (state machine: with `active` from env it takes the first game and stops when the game changes; otherwise starts when a game with a token appears; `Stopped()` remembers `done_` so the same game does not restart after an abort until the copy has left it).
  - `ParseLive`, `ParseLobby`, `ParseTick`, structs `TickFrame`, `TickEntry`, `LobbyFrame`, `Contribution`.
  - `SlotRules`: the multi comm's input rules (nothing counts until every slot has sent a real input, the start gate; Empty then repeats the slot's saved bytes; a later slot puts in nothing until its first input; Disconnected or a missing slot after it appeared drops once and stays gone).
  - `FastForward(fast, live, sim)` with `kFastFrom = 60`, `kFastUntil = 30` relay ticks (x8 from more than 2 s behind, back to x1 within 1 s).
  - `SyncCheck`: matches sync records `{tag, state, time}` from players (carried in their inputs) with this copy's own by game time (4096 kept).

### 3.2 `observer_session.cpp` (on/off switch, C8/C9)

- `g_active` starts as `NHL_OBSERVER=1`; `g_session` is a `SpectateSession`.
- Static initializer `g_stream` starts the stream at process start (`wait=true`: 5 s delay so logging exists) when `NHL_OBSERVER=1`.
- `OnGame(game, attribute)` (every net pump, from `match_rules.cpp`): updates `g_watchers` (RSWCH), `g_go` (RSGO), `g_relay_port` (port of RSREL), `g_game`, `g_pump_ms`; clears the pending remote-spectate flag when a game arrives (logs "joined ... without RSOBS: not spectating" if no token); then `g_session.Update`:
  - `kStart`: needs RSREL else error and `Stopped`; `ResetRole()`, mode from RSMODE, delay from RSDLY, `g_active=true`; stream address = `online::ServerAddr()` (the Blaze server address the game reaches) with `RelayPort()`, falling back to RSREL itself (comment: RSREL names the provider's own address which a copy on the provider's network may not reach, run watch-3); `StartStream(token, stream, false)`.
  - `kStop`: `TurnOff("left the game")` (stream stopped, clock x1, camera reset, behind 0).
- `RequestSpectate(gameId)`: `NotOnline` if online is disabled or the pump has not run for 5 s (`kPumpFreshMs`); `Busy` if role on, a game in registry, `frame_pacing::InGameplay()`, or a request pending; `Failed` for id 0 or above 32 bits; otherwise sets pending (60 s limit `kPendingLimitMs`) and calls `online::AcceptGameInvite`; returns `Started`.
- `RemoteSpectatePending()`: true until RSOBS seen, join fails, or 60 s.
- `RequestLeave()`: sets `g_leave`, clock x1. The feeder (in a match) pushes a record dropping every slot; before the match the setup window closes so stock timeouts fail setup (state 9) and the game leaves by its stock path. HYPOTHESIS (in code comments): those stock flows take the copy out of the Blaze game back to the menus; the direct native under Apt `_LeaveSession` was not found.
- `CatchUpSecondsLeft()` = the backlog over the rate it closed at in the last 4 s, smoothed; -1 while unknown. `NoteBehind` is fed by `FeedMerge`.

### 3.3 `observer.cpp` (role hooks; each is a guest-function override, lockstep-relevant unless noted)

Constants: `gd = *0x83BFE99C` (online game data, +0xA4 the 1-based local index), `0x83D18BEC` NhlLocal, `0x83D18BF1` local slot byte, `0x83C19FDC` 'osdk' receiver, `0x83BC7410` MagnumManager, `0x83C1D220` SitcomData ("S"). Setup window = 180 s from the first `sub_83214580` call that finds gd+0xA4 = 0 (`InSetupWindow`, ended by `RequestLeave`).

All of these run during online setup or in the net pump / sim thread; they exist to make a copy with no player slot of its own run stock setup and then play. "Simulation" below = affects lockstep input path; "setup" = pre-match online setup; "UI" = none of these are UI only.

| Hook | What it is (per code comments) | What it changes (observer only unless noted) | Phase |
|---|---|---|---|
| `sub_83147D98` | '@'-filtered member list builder | Records the count of members kept (`g_filtered`) | setup |
| `sub_83214580` | Local index lookup | If gd+0xA4 stays 0 sets it to N+1 (N = filtered count); N = 12 -> index 12 and `SetAliased(true)`; N > 12 -> `Abort("more than 12 players")`; starts setup window | setup |
| `sub_83148028` | ConnectionWaiter | Returns 1 at once (nobody hears the observer's index broadcast) | setup |
| `sub_83142DB0` | 'osdk' send list enqueue | Dropped: the observer sends nothing | setup + sim |
| `sub_8320FA60` | ParallelSync post | Only the first post is sent (type 8, tells the relay the lobby streams are up so it replays the pre-match lobby); then dropped | setup |
| `sub_8320FD20` | TurnChooser done | Dropped | setup |
| `sub_832120B0` | GameInterface interceptor | Dropped (no lineup/GameTeam/settings send) | setup |
| `sub_832148F0` | Local GameTeam build (state 3, inner 2) | Dropped (observer has no team; the memcpy faulted) | setup |
| `sub_83216E30` | CreatedPlayer build (club state 4) | Dropped | setup |
| `sub_8313A930` | Input driver (P5 and after each tick) | Replaced by `FeedIdle`: after end-of-match switch pushes empty records | sim |
| `sub_83217878` | Setup state 3 | After state becomes 4, clears the own-flag valid byte of the local slot (`0x83D18BEC`+0x1C4+8*slot) so own flags never enter records | setup |
| `sub_83213168` | PlayerSetup builder | Records each built setup (+guest flag) while `sub_83216400` runs | setup |
| `sub_83216400` | PlayerSetup list builder | On observer sets setup+0x48 (local side) = 0 (the pinned `_GI "1"`); every copy logs `[voice] match setup`, and only non-observer copies call `nhl::voice::SetSide`; `[observer] player setups` is logged only when logging (observer or `NHL_PROBE`) | setup |
| `sub_83213C88` | Multi comm setup (ConnApi-to-game-index table at comm+0xC60) | When logging (observer or `NHL_PROBE`), reads the table and calls `SetSlotMap` | setup |
| `sub_83210B60` | Multi comm receive | Dropped (observer gets no CombinedInputs; feeder replaces it) | sim |
| `sub_83210FB8` | 2-player comm link-down | Skipped on observer: no type-6 drops from its own relay link dying | sim |
| `sub_8320F290` | 'osdk' receive (r6 payload, r7 length) | Holds messages whose router type has no handler yet (and all after) in `g_held`. On a player copy too (`!On()` branch): the same hold with `PlayerDeliverable`, 5 s `kPlayerHoldMs`, 512 max, to stop a null-handler crash (crash reports 2026-11-08). Drops messages shorter than 9 bytes or with a type of 12 or more (the router has 12 handler slots, `sub_83141C18`). A player's held messages are dropped when the 'osdk' receiver at `0x83C19FDC` changes (the game was left) | setup + sim |
| `sub_831423A0` | Net pump | After the pump delivers held messages in order (`Deliver` calls `__imp__sub_8320F290`) | sim |
| `sub_8320F790` | Setup state 5 (Magnum exchange) | After it: logs; observer zeroes both Magnum blobs (`0x83BC7410`, 0x61A80 bytes) and sets `g_magnum_ran` | setup |
| `sub_83148310` | Magnum receive buffer chooser | Observer uses the sender's side (PlayerSetup+0x54 of its game index) | setup |
| `sub_832169B8`, `sub_8320FAD0`, `sub_8320FBB8`, `sub_8320FDE8` | Setup timeouts (inner-state-0 start; ParallelSync wait/poll; TurnChooser 10 s wait) | Within the 180 s setup window they are extended so the observer keeps waiting; after it the stock timeout fails setup (state 9) | setup |
| `sub_82EC4120` | OSDK ulcl vfn 0x1C: is `name` the signed-in user | If not matched and name starts with '@' retries with name+1 (a C8 spectator's roster entry is `'@'+gamertag`; fixes run watch-4 null call) | setup |
| `sub_8331EBF8`, `sub_8331E750` | STORYTELLER / PRE_FACEOFF enter | After: sets S+0x24 bit 0x01000000 (presentation-ready latch) so the observer is never later than players into SYNCHING | sim |
| `sub_8313E798` | StartMatch prep | Always resets camera-log flag and calls `nhl::det::SimRngStartMatch()`; observer: `ResetFeed()` + walk `OnStartMatch()` | sim |
| `sub_8313EA38` | Stock merge | Replaced by `FeedMerge` | sim |
| `sub_8330C890` | SITCOM state setter | Logging only (observer or probe): "SITCOM a -> b at index n" | sim (log) |
| `sub_8313D6C0` | Router dispatch | All copies: drops a message whose type is 12 or more or whose handler/vfn is missing instead of calling address 0 (first 20 warnings logged) | sim |

Other items: `ResetRole()` (called at role start) clears setup window, held messages, G2 alias and pair rules. `InjectLobby` appends a stream LOBBY payload to the held queue and drops malformed payloads. Spec 6.2 listed more hooks (e.g. `sub_8320FD20`, `sub_832120B0`); the table above is what the code actually has. `online/client/netplay/sync_vote.cpp` also hooks `sub_831417E0` (the per-frame sync check, `manager` in r3): on an observer it returns at once, so the observer never checks, rewinds or counts desyncs; on players it remembers the manager for the relay's SyncVote and calls through. See [simulation-and-netplay.md](../game/simulation-and-netplay.md).

Gotcha: one guest function takes one hook (probe.h). `sub_83214580`, `sub_8320F290`, `sub_8313D6C0`, `sub_831423A0`, `sub_8313E798` are shared between observer and player logic in this file; check this file before adding another hook on them.

### 3.4 `observer_feed.cpp` (stream client and feeder)

Constants: OCUQ `0x83C17054` (+0x10 queued frames, 2 per record), facade `0x83C175CC` (+0x10 QueueManager, +0xCC state; 9 = match over `kMatchOver`), QM +0x40 merge stopped, +0x44 count, +0x4C slot list, record size 0xFC, `kMaxAhead = 600` records, `kDepth = 32` decoded records kept per slot, `kFastScale = 8.0`, render throttle 4 ms.

- **`StreamThread(gen, target, token, wait)`**: connects (binds `NHL_ONLINE_IP` if set), sends `RSOBS 1 <token>\n`, reads answer up to 64 bytes with a 5 s timeout; on anything but `OK` retries every 2 s (logs `NO <why>`). After `OK` reads frames into `g_frames` (TICK), `g_lobby` (LOBBY), `g_live` (LIVE) and `g_snap` (SNAP, keeps the one with the highest X). On EOF it ends and does not reconnect (a reconnect replays the whole match). Never touches guest memory. A generation counter `g_gen` plus `g_socket` implement stop/replace (`StopStream`, `StartStream`).
- **`FeedMerge(ctx, base, qm)`** (the replacement for `sub_8313EA38`): per call takes frames while any slot has fewer than 32 records (`ApplyFrame` -> `SlotRules::Apply`, or `ApplyPair` for Versus/HUT), then while every QueueManager slot (QM+0x4C[i] != -1) has a queued head: base = first slot's record, fold others with guest `sub_831456F0` (stops with an error if the position masks overlap), set byte3 = 2, run `JoinGate` (live-join decision), push via guest `sub_8313DA90` (OCUQ vfn 0x14); retry the same heads when the push says full. Records are never started from `sub_8313A500` / `sub_8313B1C8` (phantom own-slot entry, r8 finding 8).
- **`Queue`**: maps relay slot to game index via `g_map`; a drop is a zeroed record with byte3 = 2 and mask at +0xA = 1<<g; wire bytes are decoded with guest `sub_831454F8` (through its tail guard in `versus_repeat.cpp`), sync-checked (`CheckTail`), then unpacked with `sub_83145230` against a feeder-owned previous-state record per game index (guest scratch `g_mem`, 12x0x100 prev + decode/out/merge/wire buffers).
- **Catch-up**: sim tick = last pushed relay tick minus OCUQ backlog (`QueuedRecords`); `NoteBehind` feeds the UI; `SetFast` toggles `rex::chrono::Clock::set_guest_time_scalar(8.0)`; hook `sub_83367988` (PlaybackUpdate, render task) sleeps 4 ms per render frame while fast.
- **`ReleaseLobby(sim, all)`**: hands LOBBY frames to `InjectLobby` when the sim's tick reaches the frame's n (all once the match is over).
- **`FeedIdle`** (called from the `sub_8313A930` hook): when facade state = 9 or QM+0x40 set, marks `g_over`, clock x1, sets QM+0x40, keeps at least 4 frames of empty 0xFC records queued so the sim ticks to the horn and stock post-game.
- **`PushLeave`**: on `RequestLeave` in a match, pushes one record with the mask of all QueueManager slots dropped.
- **Self-check**: `CheckTail` reads sync records (byte1 bit 0x80, after the first d[0] bytes) per relay slot; `NoteOwnSync` (called from the `sub_8320EDB0` hook in `online/client/diagnostics/desync_trace.cpp`) gives this copy's own; mismatches log `[observer] sync mismatch idx=...` and play continues.
- Gotchas: mutex discipline (`g_mutex` stream/game thread; `g_sync_mutex` sim/game thread); `g_started` is set by `ResetFeed` at StartMatch; `StartStream` clears queues only on the runtime path (`wait=false`).

### 3.5 `observer_join.cpp` (live join at the latest faceoff)

Disabled by `NHL_LIVE_JOIN=0`. Full design in `documentation/online/spectating-live-join.md`. State machine `Step { kPreGame, kHold, kAtX, kLive }` in `JoinGate` (called per merged record from `FeedMerge`):

1. **kPreGame**: pushes the first record again and again (one at a time) until this copy's game-start milestone is taken (`mgr+0x15`, `mgr = *(*0x83C1E89C + 0x174)`).
2. **kHold -> X**: `NewestC1(from)` takes the newest SNAP (`NewestSnap()`) else a file in `NHL_C1_DIR` (`c1_<X>_s<slot>.bin`, lowest slot first). Records before X's window (`kXWindow = 48`) are dropped (`kDrop`); X is the record whose byte 2 equals the checkpoint's `seq_x` and whose 12 flag entries are all-valid 0x10; no X within the window logs the window and waits for the next checkpoint. The index of a record is `n - g_n_first`.
3. **kAtX**: `JoinApplyXEntry` (called from `c1_capture.cpp`'s skip-check hook, see `online/client/netplay/det_clock.cpp` `c1::OnSkipCheck`) sets the frame-skip counter and staged flags on every frame until X's A tick (the players' counter is read at that tick's own check; set on X's first frame only, the copy ran one frame ahead while everybody's 0x200 stayed up); hooks below force SYNCHING and restore.
4. **kLive**: pushes everything; the x8 catch-up runs to live. Later whistles need nothing: the copy takes its own milestones.
5. **Out of step while kLive** (`ResyncGate`, issue #699; not for a joiner who plays): ten sync records in a row that differ, or 60 of its own unmatched (`OutOfStep()`), hold the feed 15 ticks behind live. If the players' next faceoff then arrives while this copy is not at one itself, it starts again from their checkpoint as in step 2 (`[join] out of step: starting again from the players' faceoff X`). A copy still waits when it stopped for a faceoff the players did not have: they send no state between faceoffs. Rig: `-Churn "watch 3; wait 170"` with `NHL_TEST_P3_ENV="NHL_TEST_WHISTLE=0"`, so the spectator misses the players' whistles (its "replayed the match in step" verdict fails by design): run rs1 came back at the next faceoff 7 times of 7; without the fix (rs2) it matched 1 faceoff of 9.

Hooks in this file:

| Hook | Guest function | Change |
|---|---|---|
| `sub_8337D6E0` | Milestone driver (AI0, 0x8340A8B0) | After it returns, if a force is pending, sets AD+0xC9 = 1 (clock stopped) on X's A tick |
| `sub_8330C830` | SITCOM driver (AI0, 0x8340A978) | On X's A tick runs `ForceSynching`: flush busy scripts (`sub_834D51B8`, `sub_834D2630`), clear take byte `0x83C60F00` and sync recording, then run the driver or call setter `sub_8330C890(2)`; sets restore pending |
| `sub_83426430` | The milestone restore (r3 manager) | At R's entry, `Load`: writes archive, take tick, SitcomData (0x48 bytes), line bytes, FightMachine, sync counter, controllers over this copy's state; forces GameModeFlags (`0x83AC5F60`+0x10) online byte to 1 if 0 (run watch-8 reseed bug); sets probe stream index to R |

All of the above run in the simulation (lockstep-sensitive). `SpectatorATick` (called from `online/client/netplay/sim_sync_jobs.cpp` each A tick) detects the intermission (SITCOM state 10 and S+0x3C >= 2) and arms `AutoConfirm` (2 s window) which `shared/input/input_block.cpp` uses to tap A on pad 0 (FE intermission screens). Checkpoint format and capture: `online/client/spectating/c1.h` (`Checkpoint`, `Serialize`, `Parse`), `online/client/spectating/c1_capture.cpp` (players; TCP sender, agreement `RSC1 2`, `NHL_C1_TEST_SKEW` rig switch). The timed period screen (Coach Feedback in Team Play, Game Scouting Report in Versus / HUT) takes no A from a spectator until every entry shows 0x4000 (`sub_829EE838`), set as its 30 s run out: players who resumed earlier left it over his picture for the next period (player reports, 2026-12-24). `story_barrier.cpp` answers that query yes for a spectator in an intermission, and the taps go on up to 15 s after it while a screen is still up (`midjoin::ScreenUp`). Rig: `otp_match.ps1 -Churn "watch 3; skip 3; cameras 3"`; 0.36.0 fails both steps.

**What every copy forgets at R** (relay matches only). Two things carried over a faceoff are in no checkpoint, so a copy that started late decided differently for its skaters, and was apart from the players until the next faceoff:

- `ai_agents.cpp` `RenewAiAgents`: the "RealAI" agents, one per computer skater and kind of decision, each with its own countdown (managers at `*(*0x83C1E89C + 408)`, agents at manager `+516`..`+520`, 1408 bytes, skater `+1280`, countdown `+1288`). Every copy makes the agents it has like new ones, which is what a late copy gets when a skater first needs one. The game's own reset leaves some fields; deleting them crashes, since other objects point at them.
- `event_memory.cpp` `ForgetEvents`: the match's event list (`*(*0x83C1E89C + 360)`: `+0` count, `+8` newest; an event: `+4` newer, `+8` older, `+12` type, `+20` tick, `+32` flag). A skater's "did I hit him just now?" looks back from the newest event and can reach over the faceoff. For callers in the skaters' code, `sub_833BC660` and `sub_833BC888` find nothing from before it: each older event is marked in its three spare bytes at `+33` (the game removes old events, so a count or a pointer kept from the faceoff goes wrong). Statistics, commentary and rules see the whole list. A late copy has one event more, a `ZonePossessionTime` (105) at its first puck drop, from the statistics' own uninitialised state; it has the drop's tick, so no search changes.

### 3.6 `observer_walk.cpp` (menu walk, `NHL_OBSERVER=1` only)

A thread `Walk` presses buttons through the scripted dev pad (`shared/diagnostics/dev_pad.cpp`) by appending lines to the pad file, keyed to anchors from `OnAssetOpen` (called from `shared/filesystem/loose_tree_device.cpp`). Anchors (`kAnchors`): `languageselect.big`, `01_legal.big`, `03_pressstart.big`, `pressstart.big`, `nhlmainmenubackground.big`, `nhl_proshopnotification.big`, `selectexperience.big`, `selectstyle.big`, `selectcontrols.big`, `nhlsideselectscreen.big`, `nhlteamselectscreen.big`, `01_selectteams08.big`, `nhlposlockscreen.big`, `onlinepostgame.big`. Sequence: language picker A; START until main menu or first-run prompts (A each until sign-in starts); A on the welcome; then joins the token's game as an accepted invite (`online::AcceptGameInvite(game id from token)`, "as the website Watch"); A at setup screens, A at position lock; waits `OnStartMatch`; after the match A on the post-game menu. Every wait times out and goes on blind. A rig must not also walk the observer another way.

### 3.7 `observer_camera.cpp` (spectator camera)

Presets (`Preset`): broadcast (requested camera id 2 plus TV override `state+0x430 = 1`), follow puck (id 1), follow player (id 6 with target `state+0x490`, players 0-39). `ObserverCameraRefresh` is called inside the lock in `shared/gameplay/camera_director_lock.cpp` after the original `sub_834665C0` (camera state refresh); it forces `NHLCameras (0x83B6DD00)+0x1BC` (requested id) and `+0x1FD` (set main camera) and remembers the pre-override id in `g_saved`, restored when the role stops. All three ids avoid 5 and 0xB (the only values the sim reads, `sub_834C6C90`), so the sim sees the same cut-ins as a non-broadcast player (render-only, but the id is lockstep-sensitive via a8 camera gating). API: `CameraPreset`, `SetCameraPreset`, `NextFollowPlayer(dir)`, `ResetCamera`. `InputThread` (started once) polls real pad 0 and keyboard: LB/Q previous preset, RB/E next, Y/Tab next player (keyboard only when the window is focused). HYPOTHESIS marks in the file: id 1 frames play around the puck; id 6 follows the index in +0x490. Team Play and Be A Pro (2026-12-24): there the game builds its Be A Pro camera, on this copy's own player, for ids 2, 3, 4 and 8 (`sub_834672F8` asks the director's vfn 0x19C, `sub_83455770`); a spectator has no player, so classic was a black picture. `sub_83455770` answers no on a spectator's copy for the two camera call sites, as in Versus and HUT. Broadcast draws the TV camera (0xB) under id 2. The game keeps end 0 for 0xB but turns id 2's end (`NHLCameras+458`, `sub_83434428`) when the teams swap ends, so the TV camera followed the puck's mirror image through the 2nd period; a spectator's broadcast keeps end 0. Rig: `-Churn "watch 3; skip 3; aim 3 12"` with `-Env "NHL_CAM_PROBE=1"` measures how far off the puck the camera looks (62 degrees before). Follow player keeps to skaters on the ice (`PlayersOn`), moves on when his player leaves it, and Next Player skips the bench.

### 3.8 `observer_versus.cpp` and `observer_modes.h` (Versus / HUT)

Modes other than the team modes 3/5/7/8/9/10 (`TeamMode`; tested by `sub_8313D450`) use the 2-player comm. `PairComm(base)` reads OSDK_gameMode at `0x83C172E4`; the feeder then uses `ApplyPair` / `PairRules` instead of `SlotRules`. `PairRules`: slots learned as frames name them, game index = rank of relay slot; stock = Empty posts nothing; the repeat (on by default, `NHL_VERSUS_REPEAT=0` off; copy's own env, must equal the players') = gate once both slots have sent anything but Empty, then Empty repeats. A slot missing from a frame reads as kind 5; the 2-player comm never turns Disconnected/missing into a drop. Hook `sub_83210EE8` (2-player comm receive) is muted on an observer; on a player it runs only while gd+0xA4 is 1 or 2. `CheckMode` logs "OSDK mode N: 2-player|multi comm" once per match and warns when the named mode differs (the game wins). `ResetPair` is called by `ResetRole` and `ResetFeed`. Unit tests: `tools/tests/test_observer_pair.cpp`.

### 3.9 `observer_alias.cpp` (full 12-player lobbies, A2-12)

With 12 players the local index is set to 12 (alias of player 12's slot) and `SetAliased(true)` (only effective while `On()`). Hooks:

| Hook | Guest function | Change |
|---|---|---|
| `sub_832122C8` | Type-2 receiver (lineup codes) | Runs with gd+0xA4 = 13 (`kFreeIndex`) while aliased |
| `sub_832170E0` | CreatedPlayer apply (EASHL) | Same |
| `sub_831423E0` | Drop handler | Same |
| `sub_8360C910` | Flag test (flag block r3, slot r4, mask r5) | On the observer, for the 29 call-site return addresses in `kOwnFlagTests` where the slot is the local slot byte: mask 4 answers via `sub_8360DAD8` (every valid entry shows it) so the FE leaves intermissions/pauses with the players; otherwise, if aliased, answers 0 |

Blaze gives such an observer `mSlotId` 12 (`ObserverAliasSlot`). Note the 0x4 answer applies to every observer, aliased or not.

## 4. Spectator UI (`online/client/spectating/spectate_ui.*`, `online/client/spectating/spectate_ui_assets.*`)

See `documentation/online/spectate-ui.md` (what players see, "To check" list). Mechanism: patched Apt movies appended with one ActionScript block each; the Apt side loads `fe/ion/game/rinkside/rsstate.big` every second (overlay_0 uses `rshud.big`) and `rscmd_<name>.big` for commands. The host serves them from `spectate_ui::ServeAsset(path)`, called for every loose-asset open in `shared/filesystem/loose_tree_device.cpp` (before the `NHL_LOG_ASSET_OPENS` log, so those opens never appear in it).

- `Current()` builds `branding::SpectateState {on, catching, pending, failed, go, watchers, camera, notice_id, notice}` from the C9 API (`Active`, `CatchingUp`, `CameraPreset`, `WatchersOnThisGame` (0 for spectators), `RemoteSpectatePending`, `GoToMatch`) plus `chat::UpdateNotice`. `failed` is true once when a pending Watch ended without spectating.
- Commands (`Run`): `cam0..cam2` -> `SetCameraPreset`; `next`/`prev` -> `NextFollowPlayer(+-1)`; `leave` -> `RequestLeave`; `notice` logs the scorebug notice. Ignored with a warning when not spectating.
- Cache bypass hooks: `sub_824968A8`, `sub_82496950`, `sub_824963E8` (Apt movie list searches) make names containing `rinkside/rs` miss, so each `loadMovie` reopens the file (otherwise rsstate would open once per launch). UI-only.
- `HudShowsNotices()`: true for 3 s after overlay_0 polled `rshud.big`.
- `online/client/spectating/spectate_ui_assets.inc` (1017 lines, included by `shared/frontend/branding_assets.cpp`): patch functions `WithLiveGames` (game browser `gamebrowser.big`: "In Progress" rows, Spectate legend, RSLIVE), `WithSpectatingTag` (scorebug overlay_0/overlay_27 tag and update notice), `WithSpectatorMenu` (pause menus `onlinepauselimited.big`, `offlinepause.big`: Camera, Stop Spectating, N Watching), `WithWatchRequests` (online zone popup "Joining match to spectate..."), `StateMovie`. Entry points `PrepareSpectateAssets` (called from `PrepareAssets`; logs `[spectate-ui] ... patched` / `left stock: <why>`), `SpectateStateMovie`. Texts: `tools/content/spectate_texts.py`, added to the text DB by `tools/content/roster_default.py`. Check script: `tools/re/check_spectate_assets.py`.

## 5. Mid-match join: how a joiner reaches live

Short version (full version `documentation/online/spectating-live-join.md`):

1. The relay replays every TICK frame from the match's first round after `OK` (the newest 256 KB of the log in memory, older 64 KB blocks in a temp file), preceded by the newest SNAP.
2. The spectator runs stock setup and the pre-game from record 1; `JoinGate` pushes the first record repeatedly until its own game-start milestone is taken (`mgr+0x15`).
3. It picks the newest SNAP (under about 20 s old in the design), drops records until X, forces SYNCHING at X's A tick, loads the checkpoint at R (see hooks table in 3.5), then plays everything with the x8 clock to LIVE.
4. At every later faceoff the copy takes its own milestone (it is now the players' state).
5. Period-end: the FE intermission needs A taps and the own-flag 0x4 answer (3.5, 3.9).

Why the stream starts at record 1 (decode bases, heading, pre-game records, lobby messages): see the doc, section 4.

## 6. Server side

### 6.1 Blaze (`online/blazeserver`)

- **`Observers.cs`**: `ObserverTicket` (name, token, game id, expiry, `Used`, `Spectator`, `Hellos`, `HelloSeen`, `Replay`); `Observers` static: `ShareKey`, `Mint`, `NoteHello` (relay says a good hello came from an address), `WaitHello`/`HelloFrom` (an '@' sign-in is accepted only from an address that said that name's hello; loopback addresses count as one machine; waits up to 10 s), `TryLogin`, `Taken`, `Refusal` (409 game not INITIALIZING/PRE_GAME/IN_GAME; 403 private/closed, or full lobby with the last slot held and no alias; 429 cap), `Spectatable`, `Leave`, `Forget`, `Mode` (OSDK_gameMode "1" versus, "6" hut, else teamplay), `DelaySeconds = 0`, `Roster`. `Lifetime` 6 h, `PendingWindow` 5 min, `Sessions` by connection id, `InPlay` relay games in play, `MintLock`.
- **`Api/Api.cs`** (only when `ObserverKey` set; header `X-Observer-Key`, constant-time compare):
  - `POST /<ApiServerIdentifier>/observers` body `{"player":"<gamertag>"}` -> `{name, token, relay, gameId, mode, delay}`; 403 bad key, 400 bad body, 404 player not found or game has no observer relay (the route does not exist when `ObserverKey` is empty); otherwise `Observers.Refusal`'s status as-is (409 game not INITIALIZING/PRE_GAME/IN_GAME, 403 private/closed/full, 429 cap). Mints under `Observers.MintLock`.
  - `GET /<ApiServerIdentifier>/observers` (C2) -> `{gameId: [names]}` for games with observers.
  - `GET /<ApiServerIdentifier>/spectatable` (C2b) -> `{gameId: {delay, mode, watchers: [gamertags of C8 spectators]}}` for games a player can watch now.
- **`Components/Blaze/AuthenticationComponent.cs`**: '@' names sign in only with a valid ticket, skip `RequireVerifiedPlayers`, are refused if the account id equals a signed-in player's, and need the relay hello from that address; others stay refused by `RejectReservedNames`.
- **`Components/Blaze/GameManager.cs`**: JoinGame by an observer session joins its ticket's game (`AddObserver`); a signed-in player with no game who joins a game that `Observers.Spectatable` accepts, with the same `mGameProtocolVersionString`, goes through `Spectate(game, player)` (mints a ticket `'@'+name`, sets `RSOBS/RSREL/RSDLY/RSMODE`). `FindByInviter` / `FindByXnetSession` handle the website Watch's fake invite (inviter tag `RSWP` in the high 32 bits, see `online/client/social/friends_invites.cpp AcceptGameInvite`; XNKID halves hold the id big-endian). Fences (`ObserverCaller`, `RefuseObserver`): CreateGame / ResetDedicatedServer / StartMatchmaking refused with PERMISSION_DENIED; AdvanceGameState, SetGameSettings, UpdateGameSession, FinalizeGameCreation succeed with no effect; SetPlayerAttributes only its own entry (`_GI` forced "1"); `ObserverMesh` (UpdateMeshConnection: only about itself; on CONNECTED sends state change + join completed to the observer only, then its mid-match event replay); RemovePlayer self only (`Observers.Leave`); messaging dropped. Game-list entries of spectatable matches get `RSLIVE/RSMODE/RSWCH` (C9).
- **`ServerGame.cs`**: `Observers` (by account id), `Watchers()` (players + observers, used for fan-out of game/player notifications, never game chat), `PendingObservers`, `ObserverRelay(out relay)` (only dedicated-server games with an input stream; relayed H2H games do not take observers), `ObserverSlot(alias)` (capacity-1 or 12), `ObserverSettings`, `AddObserver` (builds the observer's roster entry with `_GI "1"`, sets `RSGO` for IN_GAME, sends its own NotifyGameSetup with the roster = players by slot then the observer), `WatchCountChanged` (RSWCH), a per-game event log (max 256) for mid-match joiners, `NoteState` (maintains `Observers.InPlay`).
- **Other**: `Presence.cs`, `RoomsComponent.cs` hide observers from room lists and counts; `ServerManager.cs`, `GameServerLink.cs`, `NodeLink.cs` (node link frames `observer_hello`, `revoke`), `Program.cs` (subscribes `ObserverStream.Hello += Observers.NoteHello`, calls `ShareKey`); `ZamboniConfig.cs` keys above. `GameReporting*Component.cs`, `MessagingComponent.cs` treat observers as no-ops.
- Tests: `tools/tests/test_observers.cs` + `.ps1`.

### 6.2 Relay (`online/zamboni/ZamboniDedicated`)

- **`ObserverToken.cs`**: `Mac`, `Make`, `Check` (order: format, MAC with `FixedTimeEquals` -> `bad-token`, then `wrong-game`, then `expired`).
- **`ObserverStream.cs`**: class `Observer` (address, name, socket, endpoint, DirtySDK `Connection`); `ObserverStream` opens only with `NHL_DEDICATED_OBSERVER_KEY` (`Open`). `AcceptLoop`/`Serve`: per-address 20 hellos/min (`CountHello`), 512-byte / 5 s hello, `RSC1 1|2` goes to `TakeSnap` (only if `IsPlayer(peer)`, 12 to 64 KB, magic `RSC1`), `RSOBS 1` token check, `_revoked` names -> `expired`, `_maxObservers` -> `full` (a live stream of the same name is not counted and is dropped: one stream per token); on success sends `OK`, the latest SNAP, creates the `Observer`, raises `Hello` event, then waits (any further byte drops). `Tick`/`Lobby`/`PreMatchLobby`/`TickFrame`/`LobbyFrame`/`LiveFrame` build frames into a shared log of 64 KB pooled blocks (32 MB in memory then spill file); one fan-out thread (`FanOut`, `Kick`/`Wake`) sends with non-blocking gather sends (256 KB per observer per turn, 256 KB socket buffer); an observer behind is dropped after 30 s (5 min for its first catch-up). `Revoke(gameId, name)` static and instance. `LobbyAssembler` strips NetGameLink fragment headers (HYPOTHESIS: 12 bytes; `NHL_DEDICATED_LOBBY_GROUP`). SNAP: each upload is a vote for its faceoff (`Vote`: its ordinal, with X within 1800 records of the first vote's, since the ordinal starts over every period and copies' X can differ after presentations; `SlotsAt` votes per address); `Decide` keeps the faceoff's answer: the take tick and archive more than half the players voted for, or with no majority (all voted, or 1 s after the first vote) the first checkpoint taken; that checkpoint is appended as a type-4 frame by the tick thread (`Kick`) and is the `RSC1 2` answer; the newest 32 faceoffs are kept, oldest out. With no observer connected the fan-out still wakes to spill the log past 32 MB.
- **`Dedicated.cs`** (observer parts): `_observerStream` created from bind/port/gameId; `IsPlayer`, `PlayersAt`, `PlayerCount`, `SlotsAt` wired for checkpoints; `KeepObservers`, `ObserverPacket` (admits a ConnectionRequest from an observer's TCP-peer address before players are matched, except a pending player reservation on non-loopback addresses takes precedence; loopback never becomes a player once it carried an observer), `ObserverReceive` (acks/resend/sync processed; Readiness sets Ready; LobbyMessage/PlayerInput dropped and counted; more than 300 packets/s drops it), `SendObserverReady`, roster updates, 30 s silence timeout; tick log lines `{"k":"observer","ev":"join|connect|leave"}`. Observers are never in `_players`, the roster mask, CombinedInputs, votes or kicks.
- **`CheckpointCompare.cs`**: logs whether copies' faceoff archives agree. **`Managed.cs`/`ManagedCommand.cs`**: managed relay stdout `{"ev":"observer_hello"}` and stdin `{"cmd":"revoke"}` (C11). **`ZamboniSynth/SynthClient.cs`**: test client. Test: `tools/tests/test_observer_relay.cs` + `.ps1`.

## 7. Rink feed (website live 2D rink, contract C6)

`online/client/spectating/rink_feed.cpp`: a thread started at static init only if `NHL_RINK_FEED` is set (no hook). Needs `NHL_RINK_FEED_KEY` and `NHL_OBSERVER_TOKEN` (game id = digits before the first `:`); else logs `[rink-feed] off`. Waits for guest memory, then samples at 10 Hz (`kHz`): puck object `*0x83C1D274`, players `*0x83C1D318[0..39]` (0-19 home, 20-39 away; 18, 19, 38, 39 goalies), position from the trajectory body (`object+0x20`, `nhl::trajectory::kPosition` in `online/client/diagnostics/trajectory_body.h`); players sent as `[side, indexInTeam, worldX, worldZ]`, puck `[x,y,z]`. Score/period/clock come from `nhl::live_score::Shown()` (`online/client/match/live_score.h`); null until a scoreboard shows. Every 10 samples POSTs `{"t": <AD 0x83C87508+0xA8 tick>, "hz": 10, "samples":[...]}` to `<base>/api/rink/<gameId>` with header `X-Rink-Key` over WinHTTP (3 s timeouts, at most 3 posts in flight, failures logged first and every 60th). All reads use `ReadProcessMemory` from its own thread (a sample can mix two ticks). HYPOTHESES in code: units are metres with x along the rink's length (the website draws 61 x 26 m; `NHL_RINK_FEED_SCALE` multiplies); benched players stand outside the boards; `t` is the copy's sim tick not the relay tick.

Server side: `online/matchserver/spectate.py` `RinkFeed` (`ingest` validates via `clean_batch`, keeps 90 batches per game, 64 games, idle 90 s; `stream` is the SSE writer with 15 s heartbeat, 4 h max, `end` event when quiet; 200 streams max, 8 per viewer address, `RINK_STREAMS_EACH`). Operator script `tools/e2e/rink_observer.ps1` mints observers and starts copies (one per game; `-BindIps` for more than one on a PC). `-BlazeApi` must be `https://` or a loopback address (the observer key goes to it): use an SSH tunnel to `127.0.0.1`.

## 8. Match server (`online/matchserver/spectate.py`, routes in `matchserver.py`)

- `Observers` polls Blaze `GET <blaze api>/spectatable` every 5 s (`WATCHERS_POLL`) only while presence lists a game (`active`), drops a list older than 20 s; gives `watchable`, `can_watch`, `watchers`, `delay`. `SlotObservers` does it per Blaze slot for blue/green deploys; `blaze_apis(value)` parses `--blaze-api` (`a=<url>,b=<url>` or one URL); a game on a draining slot is offered to nobody.
- `RemoteSpectate`: `request(uid, gameId, mode)` (one per account, TTL 60 s, returns `sent` or `no_client`), `pending(uid, wait)` (long-poll on a per-account Condition; 400 held max server-wide), `ack`, `status` (`none|waiting|joining|expired|failed` or the game's result `joined|busy|not_online|failed`), `client_open` (15 s). Results tuple `SPECTATE_RESULTS`.
- Routes (`matchserver.py`): `GET /api/lobbies` adds `watchable`, `watchers`, `rink`; `POST /api/spectate` (10 per account per 5 min), `GET /api/spectate/pending?wait=N` (max 25), `POST /api/spectate/ack`, `GET /api/spectate/status`, `POST /api/rink/<gameId>` (key `X-Rink-Key`, 64 KB), `GET /api/rink/<gameId>/stream`. Flags: `--blaze-api` / `RINKSIDE_BLAZE_API`, `--observer-key-file` / `RINKSIDE_OBSERVER_KEY`, `--rink-key-file` / `RINKSIDE_RINK_KEY`. Constants in `spectate.py`: `SPECTATE_TTL`, `CLIENT_TTL`, `SPECTATE_HOLD`, `SPECTATE_MAX_HELD`, `RINK_*`. Details in [matchserver.md](../servers/matchserver.md). Tests: `online/matchserver/test_spectate.py`.

Game side of the poll: `online/client/spectating/spectate_remote.cpp` `Run`: after 10 s startup delay, only when `nhl::online::Enabled()` and `nhl::account::Available()`; loops `account::WaitSpectateRequest(25, &ask)` (`online/client/profile/account.cpp`); 204 means ask again at once (but wait 5 s if answered early); other statuses back off 5 s doubling to 120 s; a 200 calls `RequestSpectate(ask.game_id)` and `account::AckSpectate(ask.id, result)` with `Started` -> `"joined"`, `Busy` -> `"busy"`, `NotOnline` -> `"not_online"`, else `"failed"`. Never starts when `NHL_OBSERVER=1`. HYPOTHESIS: `RequestSpectate` may be called from any thread.

## 9. Rig and checks

- Rig: `tools/e2e/otp_match.ps1 -Observer` (copy 3, `127.0.0.4`, profile `out\online-local\p3`; mints with `X-Observer-Key`, sets `NHL_DEDICATED_OBSERVER_KEY`, default `-Seconds 180`, `-Budget 660`), `-ObserverJoinAt <s>` for a mid-match join. Compare digests with `tools/analysis/digest_compare.py` (p1/p2, p1/p3, p2/p3). See [testing-and-rigs.md](../workflows/testing-and-rigs.md) and `documentation/online/spectating-test-plan.md` (ordered checks: unit tests, server checks, rig, C8 from lobby, Watch, UI screenshots, rink, node path, CPU, server perf).
- Pass criteria in the spec: observer digests equal players' on every common row; players' timing unchanged versus a base run; relay log shows the observer in no CombinedInputs/roster mask/vote.

## 10. Gotchas and known limits

- Unverified items in the in-repo docs (do not assume they work): website rink coordinate units, bench positions, some UI paths ("To check" in `documentation/online/spectate-ui.md`), whether the game's browser lets a user pick an in-progress entry (the docs list it as hypothesis), the exact Apt `_LeaveSession` leave path.
- One hook per guest function (see 3.3 gotcha). The role hooks run on every copy, so a bug in a call-through path affects players.
- The stream thread never reconnects after EOF; a relay stop ends spectating.
- Lobby-message ordering: pre-match lobby messages ride DirtySDK, later ones TCP LOBBY frames; pause-menu writes must stay ordered with ticks (spec risk 5).
- Only relay (dedicated game server) games are watchable; relayed H2H games and peer-hosted games answer 404/PERMISSION_DENIED.
- A same-IP observer and player (NAT) share a join key on the relay; loopback is special-cased, other addresses prefer the pending player reservation.
- Observer sessions appear as `@Name` and are hidden from player-visible lists by the server; a site that lists room members must filter `Observer != null`.
- Spectator delay is gone (0 everywhere); `RSDLY` and `delay` fields are kept for compatibility.

## 11. `online/client/spectating/spectate_ui.h` (public header of the spectator UI host)

Header-only interface (26 lines) for `online/client/spectating/spectate_ui.cpp`, namespace `nhl::spectate_ui`. Includes only `<cstdint>`, `<memory>`, `<string_view>`, `<vector>`. See section 4 for the implementation.

| Symbol | Contract |
|---|---|
| `std::shared_ptr<const std::vector<uint8_t>> ServeAsset(std::string_view path)` | Called for every guest open of a loose asset (`shared/filesystem/loose_tree_device.cpp`). Returns the bytes to serve instead of the file, or `nullptr` to serve the real file. Serves `fe/ion/game/rinkside/rsstate.big` (state, rebuilt from the C9 spectator API in `online/client/spectating/observer.h`) and `rscmd_<name>.big` (commands; the open itself is the command). |
| `bool HudShowsNotices()` | True while the match scorebug (overlay_0) is loaded and polling `rshud.big`. The scorebug then shows the update notice in its own drop-down message, so the overlay card need not. Implementation: `g_hud_at` within the last 3000 ms. Referenced from `online/client/spectating/spectate_ui_assets.inc` comments. |

Command names accepted via `rscmd_<name>.big`, per the header: `cam0`..`cam2` (camera preset), `next` / `prev` (followed player), `leave`. The movies poll `rsstate.big` every second. Gotcha: callers outside the loose-asset device should not need this header; `HudShowsNotices` is the only query other UI code uses (overlay card suppression).
