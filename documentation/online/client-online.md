# Client online stack (online/client/, non-spectating, non-GM Connected)

For Apple Silicon, see [macOS matchmaking and tested features](../macos.md#rinkside-matchmaking). The Mac build shares the Versus transport, roster and profile code. Direct Play uses a separate, experimental two-controller protocol.

This is the game-side code that makes NHL Legacy's own EA online mode (DirtySock + Blaze client + NetGameDist
lockstep) run against RinkSide's servers: Xbox Live emulation, redirecting every `*.ea.com` lookup to our Blaze server,
the UDP game tunnel, friends/invites, roster checks, and every hook that changes how Online Versus, Online Team Play,
EASHL (Drop-In, Club, Lobby) and HUT online behave between the lobby and the end of a match. It also holds the
netcode diagnostics (probe, digest, desync trace) and the faceoff checkpoint capture (C1). It all lives in
`online/client/`; it is compiled into the game exe next to the generated recompiled code and hooks guest functions
(`sub_XXXXXXXX`) or guest imports (`__imp__NetDll_*`, `__imp__Xam*`). Servers it talks to: [../servers/blaze.md](../servers/blaze.md),
[../servers/zamboni.md](../servers/zamboni.md), [../servers/matchserver.md](../servers/matchserver.md).
Spectating and GM Connected files of the same folder are in [spectating.md](spectating.md) and [gm-connected.md](gm-connected.md).

Everything here is inert unless `NHL_ONLINE=1` (set by the launcher) except where a section says otherwise
(rules hooks key off the joined Blaze game, probe off `NHL_PROBE`; `hut_goalie.cpp` and `hut_store.cpp` are always active;
a few XNet hooks such as `XNetConnect`, `XNetQosLookup`, `XNetRandom` answer the same whether online is on or not). How hooks are written: [../re/hooking-guide.md](../re/hooking-guide.md).
Related: [../game/simulation-and-netplay.md](../game/simulation-and-netplay.md), [../game/probes-and-diagnostics.md](../game/probes-and-diagnostics.md),
[../architecture.md](../architecture.md).

## Where is ...

| Concept or task | File and symbol |
|---|---|
| Is online on, server/local IP, tunnel config | `online/client/network/online.cpp` `Cfg()`, `JoinTunnel`; `online/client/network/online.h` `Enabled`, `ServerAddr`, `LocalAddr` |
| Flash taskbar when an online match is found or loading | `online/client/social/friends_invites.cpp` `OnAssetOpen` requests `online/client/match/attention.cpp` for the first game-setup screen after joining and online loading screens (including EASHL); `NHL_NO_TASKBAR_FLASH` disables it |
| Online player card (Team Play lobby header) shows the Team Play line | `online/client/profile/otp_card.cpp` (hooks `sub_8326ED88`, `sub_8326EDE8`), section 1.7 |
| Env var reading for online (`NHL_ONLINE*`) | `online.cpp` `Cfg()` |
| Every `*.ea.com` name resolves to our server | `online/client/network/xnet.cpp` hook `__imp__NetDll_XNetDnsLookup` |
| XLSP site ("gos-core") for DirtySock | `online/client/network/xnet.cpp` hook `__imp__XamCreateEnumeratorHandle` (msg 0x58039) |
| Fake "signed in to Live" state, privileges | `online/client/network/xnet.cpp` `XamUserGetSigninState`, `XamUserCheckPrivilege`, `XnpLogonGetStatus`, `XNetLogon*` |
| Fake XNADDR / peer address resolution | `online/client/network/xnet.cpp` `FillXnAddr`, `__imp__NetDll_XNetGetTitleXnAddr`, `__imp__NetDll_XNetXnAddrToInAddr` |
| UDP peer traffic (replaces the SDK's broken UDP path) | `online/client/network/datagrams.cpp` "Datagram sockets" section: `SendDatagram`, `ReceiveDatagram`, `WatchPendingRecvs`, hooks `NetDll_sendto/recvfrom/WSASendTo/WSARecvFrom/WSAGetOverlappedResult` |
| Game tunnel (UDP relay through matchserver, 10.66/16) | `online.cpp` `JoinTunnel`, `TunnelSend`, `online/client/network/datagrams.cpp` `TunnelReceive`; server side `online/matchserver/matchserver.py` (`TUNNEL_MAGIC`) |
| Ping to the server; the F1 counter's ping (the other player's in a peer-to-peer match) | `online.h` `ServerPingMs`, `CounterPingMs`; `online.cpp` `OnTunnelWelcome`; `direct_path.cpp` `PeerPingMs` |
| Friends list in the game, invites, invite picker | `online/client/social/friends_invites.cpp` "Friends and invites": `FriendList`, `OnTunnelLive`, `SendInvite`, `__imp__XMsgInProcessCall`, `sub_830D75F0`, `sub_830D74C0`, `__imp__XamShowFriendsUI`; public API in `online.h` |
| Spectate-by-invite entry (used by spectating) | `online.h` / `online/client/social/friends_invites.cpp` `AcceptGameInvite` |
| GM Connected HTTP headers and port-80 redirect | `online/client/gm-connected/league_transport.cpp` `LeagueHeaders`, `LeagueTarget`, hooks `NetDll_send`, `NetDll_connect` (see [gm-connected.md](gm-connected.md)) |
| Roster version / "latest roster" check | `online/client/match/roster_sync.cpp` "OSDK roster check": `sub_831E74F8`, `UseOnlineRoster`, `RestorePlayerRoster` |
| Tuner set check always succeeds | `online/client/match/tuner_check.cpp` `sub_82BCB3C0`, `sub_82BCB480` |
| 3-minute period length option | `online/client/match/period_length.cpp` `sub_831ECC80` |
| EASHL/HUT hub menu items removed | `online/client/ui/seasons_menu.cpp` `sub_831855A8`, `sub_83185758`, `sub_82C43360` |
| HUT jersey/logo cards, club jerseys, shared club values | `online/client/hut/uniforms.cpp` and `online/client/hut/online_lineup.cpp` (`sub_82F999C8`, `sub_82F999D0`, `sub_82FE5670`, `sub_826F2770`, `sub_826F0128`, `sub_82F7A7E8`, `sub_82F82470`) |
| HUT store coins only | `online/client/hut/hut_store.cpp` `sub_82F74128` |
| HUT starting goalie | `online/client/hut/hut_goalie.cpp` `sub_82FCF050` |
| Sign-in country step wait | `online/client/profile/sign_in.cpp` `sub_82E6DF78`, `SignInStarted` |
| Which Blaze game / mode are we in (EASHL?, relay?, 3v3?) | `online/client/match/match_rules.cpp` `UpdateMatchRules`, `EashlRules`, `EashlFights`, `TeamPlayGame`, `LobbySession` |
| No game misconduct for majors (EASHL) | `match_rules.cpp` `sub_83481650` |
| EASHL practice with one player: the match's link to the relay | `solo_practice.cpp` `sub_83140A60`, `sub_82E63798`; `match_rules.cpp` `ClubPractice` |
| OTP Club Rules byte forcing per lobby session | `match_rules.cpp` `SetOwnClubRules`, `sub_8313A340`, `sub_8313A320`, `sub_831408C0` |
| Create Game Session rows: Ejections, Skaters, Club Rules default (its row reads "Use EASHL Player": `tools/content/roster_default.py` `RENAMED_TEXTS`) | `online/client/lobby/session_settings.cpp` |
| Each human starts at the position they picked (lobby sessions) | `online/client/lobby/lobby_positions.cpp` `OnAptTrace`, `Place`, `sub_8313D6F0` |
| EASHL 3 on 3 mode, outdoor rink | `online/client/match/three_on_three.cpp` |
| A club match's 5 on 5 / 3 on 3 choice, sent with the club's search | `online/client/lobby/club_format.cpp` (`sub_832F4808`, `sub_832F4870`, `sub_82EFCA60`, `sub_82E7CA00`; [eashl-3v3.md](eashl-3v3.md) "Club matches") |
| Local guests (a second controller on the same PC, online Versus) | `online/client/social/local_guests.cpp`; `shared/profile/profile.cpp` `SignInGuest` (section 5.2) |
| Co-op Play a Friend (both friends on one side vs the CPU) | `match_rules.cpp` `CoopVersus`; `three_on_three.cpp` `sub_832F0240`; menus `online/client/lobby/coop_versus_assets.inc` (section 5.1) |
| EASHL fights need both players' Y | `online/client/match/fight_rules.cpp` `sub_833C7BA0` |
| 2-player input guards and Versus/HUT late input repeats | `online/client/netplay/versus_repeat.cpp` `sub_825831F0`, `sub_831454F8`, `sub_82598B60` |
| 3+ player sync check without lobby-wide rewind | `online/client/netplay/sync_vote.cpp` `sub_8320E8C0`, `sub_8320ECA0` |
| "Update your game" text on protocol mismatch | `online/client/network/version_refusal.cpp` |
| Dedicated game after a peer game fails (stale ProtoTunnel) | `online/client/network/tunnel_reuse.cpp` `sub_82503C18` |
| Faceoff checkpoint (C1) capture and agreement | `online/client/spectating/c1_capture.cpp`, `online/client/spectating/c1.h` |
| Probe (latency, sim CPU, stats upload) | `online/client/diagnostics/probe.cpp`, `online/client/diagnostics/probe.h` |
| Per-tick state digest CSV | `online/client/diagnostics/probe_digest.cpp` |
| Desync trace upload | `online/client/diagnostics/desync_trace.cpp` |
| Layout of a world object's trajectory body | `online/client/diagnostics/trajectory_body.h` |
| Guest import tracer | `shared/diagnostics/import_trace.h`, generated `shared/diagnostics/import_trace.gen.cpp` (from `tools/codegen/gen_import_trace.py`) |
| Where `UpdateMatchRules`/`SetInGame` get called | `online/client/social/chat_hooks.cpp` hook `sub_82E972E8` (network pump) |

Not covered here (other docs): `observer*.cpp`, `observer.h`, `observer_modes.h`, `spectate_remote.cpp`, `rink_feed.cpp`
([spectating.md](spectating.md)); `gmc32*.cpp/h`, `gmc_fixes.cpp`, `gmc_trace.cpp` ([gm-connected.md](gm-connected.md)).
`online/client/gm-connected/gmc32_patched.gen.cpp` is generated code (a patched copy of GM Connected league code) and is not described here.

## Concepts used throughout

- **Hook forms.** `REX_HOOK_RAW(__imp__X)` overrides a guest *import* (an SDK-implemented kernel/xam/NetDll call); `online/client/network/live_imports.cpp`'s
  `NHL_SDK(name)` looks up the SDK's own implementation in `rexruntime(rd).dll` (`SdkImport`) so a hook can chain to it
  (`CallSdk()`). `extern "C" REX_FUNC(sub_XXXXXXXX)` replaces a recompiled *guest function*; `__imp__sub_XXXXXXXX` (declared with
  `REX_EXTERN`) calls the original. `REX_LOAD_U32/U8/U16`, `REX_STORE_*`, `REX_RAW_ADDR` read and write guest memory (big-endian).
  A guest function can have only one hook in the whole project (see the comment on `probe::SimPass`).
- **Online mode (`OSDK_gameMode` Blaze game attribute).** 1 Online Versus (peer hosted; "2-player comm"), 3 Online Team Play
  (dedicated relay; also EASHL Drop-In when `ClubRules` is set), 5 EASHL Club (relay), 6 HUT online (peer hosted).
  Source: comments in `match_rules.cpp`, `versus_repeat.cpp`, `documentation/archive/netcode-research/facts.md`.
- **Lockstep sensitivity.** The match is simulated on every console from shared inputs. Anything in the table below marked
  "sim" must make the same decision on every copy, so those hooks key off Blaze game attributes (shared) not local state.
- **Guest addresses** (`0x83...`) are in the dumped game image; `sub_XXXXXXXX` names are guest functions. Names are as the code
  comments establish them; many are unnamed in the code (then "(unknown)" here).

## Environment variables and flags (all of online/client/ in scope)

| Variable | Read in | Meaning |
|---|---|---|
| `NHL_ONLINE` | `online.cpp` `Cfg()` | `1` enables the online stack. Unset, empty or `0`: every hook chains to the SDK. |
| `NHL_OTP_CARD` | `otp_card.cpp` `Enabled` | `0` leaves the online player card as the game had it (Rank / W-L-OTL / LVL from nothing: 0, 0-0-0, 1). |
| `NHL_COOP_VERSUS` | `match_rules.cpp` `CoopVersus` | `0` turns co-op Play a Friend off (Versus team select stays one friend a side). |
| `NHL_ONLINE_SERVER` | `Cfg()` | Blaze server host or IPv4; every `*.ea.com` lookup resolves here. Default 127.0.0.1. |
| `NHL_ONLINE_IP` | `Cfg()`, `c1_capture.cpp` | This console's address as peers see it; UDP sockets bound to INADDR_ANY bind to it (two copies on one PC use 127.0.0.2 / .3). Unset: primary LAN address (`PrimaryLanIp`). |
| `NHL_ONLINE_TUNNEL` | `Cfg()` -> `JoinTunnel` | `<host>[:port]` of the matchserver game tunnel (default port 47801). Gives a virtual address in 10.66/16. On no answer it logs a warning and plays direct. |
| `NHL_ONLINE_TICKET` | `JoinTunnel`, `LeagueHeaders` | Launcher game ticket; proves the account (HELLO, `X-RinkSide-Ticket` header). Never log it. |
| `NHL_ONLINE_TRACE` | `Cfg()` | `1` logs network/Live diagnostics and first caller of each import; `2` adds per-packet and per-call logs. |
| `NHL_ONLINE_FRIENDS` | `FriendList` | Dev: `Name1,Name2` fake friends, all online. |
| `NHL_PROFILE_ID`, `NHL_PROFILE_NAME` | `ProfileIdName`, `Identity` | Name the XUID is derived from (ID wins; fallback "Player"). |
| `NHL_TUNNEL_DUMP` | `sub_82595D48` | `1` logs the first 4000 tunnel-layer transmit packets (`[tunnel-tx]`). |
| `NHL_FIND_STRING` | `FindStringOnce` | Dev: logs where the game image holds that text. |
| `NHL_SESSION_SETTINGS` | `session_settings.cpp` | `0` turns off Ejections/Skaters/Club Rules default changes. |
| `NHL_SESSION_TRACE` | `session_settings.cpp` | `1` logs view rows and settings flags. |
| `NHL_TEST_SKATERS` | `ShowSkaters` | `3` (rigs): the first session this copy creates is 3 on 3. |
| `NHL_3V3` | `three_on_three.cpp` | `1` forces 3 on 3 in any mode (dev). |
| `NHL_3V3_OUTDOOR_ICE` | `three_on_three.cpp` | `0` turns the ice decal fix off. |
| `NHL_LOBBY_POSITIONS` | `lobby_positions.cpp` | `0` turns position placement and the Club Rules on goalie correction off (lineups still logged). |
| `NHL_CPU_FILL_SEED` | `lobby_positions.cpp` | `0` turns off the per-place seeding of the EASHL CPU fill. |
| `NHL_TEST_CPU_FILL_SKEW` | `lobby_positions.cpp` | Rig only: the copy in this player slot draws the gameplay generator once more before the CPU fill. |
| `NHL_TEST_GOALIE_LOOKUP` | `lobby_positions.cpp` | Rig only: every EASHL CreatedPlayer G lookup answers this roster index first (`0` reproduces "picked G, played a skater"). |
| `NHL_FIGHT_TRACE` | `fight_rules.cpp` | `1` logs fight offers and Y presses. |
| `NHL_VERSUS_REPEAT` | `versus_repeat.cpp` | Repeat-on-Empty for the 2-player comm on the relay: on by default, `0` turns it off. |
| `NHL_VERSUS_PACE` | `versus_pace.cpp` | Input send clock kept to wall time for the 2-player comm on the relay (no stale burst, no 2x catch-up): on by default, `0` turns it off (and `NHL_VERSUS_PHASE` with it). |
| `NHL_VERSUS_PHASE` | `versus_phase.cpp` | Versus/HUT inputs sent in step with the relay's tick (lowest input delay): on by default, `0` goes back to one every 34 ms. |
| `NHL_TEAM_FULL_RATE` | `team_rate.cpp` | Matches of 9-12 players send inputs 30 times a second: on by default, `0` goes back to one every 66 ms. |
| `NHL_TEAM_PHASE` | `team_rate.cpp` | Team matches: inputs sent in step with the relay's tick, as in Versus: on by default, `0` goes back to the 32 ms clock. |
| `NHL_DIRECT_LAG` | `direct_path.cpp` | Rigs: `<ms>[,<jitter ms>]` added to every packet the direct socket receives. |
| `NHL_DIRECT`, `NHL_DIRECT_CUT_AFTER` | `direct_path.cpp` | `0`: no direct path; `force`: direct whenever it answers; cut after N s (rigs). |
| `NHL_INPUT_QUEUE_ROOM` | `input_queue_room.cpp` | `0` keeps the stock 200-record received-input queue per player (default 3000, so a copy that falls behind does not drop inputs). |
| `NHL_C1_AGREE` | `c1_capture.cpp` | `0` turns faceoff agreement off (default on). |
| `NHL_C1_DIR` | `c1_capture.cpp` | Also write each checkpoint to `<dir>\c1_<X>_s<slot>.bin`. |
| `NHL_C1_TEST_SKEW` | `c1_capture.cpp` | Rig only: `<hexoffset>[:<hexmask>]`, flips one archive byte at the first faceoff and sends 400 ms late. |
| `NHL_PROBE` | `probe.cpp` `g_on` | `1` enables the Phase 0B probe (latency stages, sim CPU, digest, netstats upload). |
| `NHL_PROBE_PKT_TRACE` | `probe.cpp` | `1` (rig only) logs every relay input packet's entries per slot (`[probe-pkt]`). |
| `NHL_IMPORT_TRACE`, `NHL_IMPORT_TRACE_FIRST` | `import_trace.h` `FirstN` | `NHL_IMPORT_TRACE` set to any value: log the first `NHL_IMPORT_TRACE_FIRST` (default 4) calls of every traced import. Only in builds with `-DNHLLEGACY_IMPORT_TRACE=ON`. |

Env vars used by sibling files (`NHL_DEV_BENCHSEED`, `NHL_DEV_PAD`, etc.) are documented in [../game/probes-and-diagnostics.md](../game/probes-and-diagnostics.md).

---

# 1. Xbox Live emulation and the game tunnel

`online/client/network/online.h` is the public entry point. The [client source map](../../online/client/README.md) lists the implementations by feature.

## 1.1 Config, identity, tunnel (top of file)

- `Config` / `Cfg()`: a function-local static built on first use from env vars (table above). Resolves the server with
  `ResolveHost`, picks `local` (`NHL_ONLINE_IP`, else `PrimaryLanIp()` which connects a UDP socket to a public address only to
  learn the outbound route; no packet is sent), and calls `JoinTunnel` if `NHL_ONLINE_TUNNEL` is set. `LocalAddr()` (what the
  XNADDR advertises) is the tunnel's virtual address (`g_tunnel_address`) once a WELCOME gave one, else `c.local`.
- `TunnelXuid()` / `XuidForName()`: XUID = `0x0009000000000000 | FNV-1a32(lowercase(name[0..15]))`. Same derivation as
  `shared/profile/profile.cpp` and the server's `xuid_for`; keeps a player's tunnel address stable. `OnlineXuid(offline)` is the
  `0x0009...` form of an offline profile XUID. `ProfileIdName()` prefers `NHL_PROFILE_ID` (the signup name; stays when the
  username changes) over `NHL_PROFILE_NAME`.
- `Identity()` / `IdentityMac()`: FNV-1a 64 over local address + profile name; a locally-administered MAC and machine id so two
  copies on a PC are distinct consoles.
- `JoinTunnel(c, spec)`: sends HELLO (`"NHLT"`, kind 1, nonce, XUID, optional ticket) up to 2 times with a 1.5 s receive
  timeout. The socket is kept whether or not a WELCOME (kind 2) came (only a failed DNS lookup or connect plays direct for the
  session). Then starts a detached thread that re-sends HELLO every `kPingEvery` (2 s) with an incrementing nonce and starts
  the receive thread: it keeps the server registration and each answer is a ping reading.
- `OnTunnelWelcome`: a WELCOME whose nonce matches the last HELLO is a ping reading and sets `g_tunnel_address` from bytes
  12..15 (logged when it changes). So a server that answers late, or hands out another address (endpoint changed, tunnel
  restarted), is followed; XNADDRs already handed out keep the old address.
- Ping: `NotePingSent`, `OnTunnelWelcome` (smoothed 3:1), `ServerPingMs()` returns -1 (not tunneled), -2 (no answer for 7 s), else ms.

### Tunnel packet kinds seen by the client (header `"NHLT"`, u8 kind, 3 zero bytes; little-endian bodies)
Authoritative table is the comment above `TUNNEL_MAGIC` in `online/matchserver/matchserver.py`.

| Kind | Direction | Meaning | Client handler |
|---|---|---|---|
| 1 HELLO | out | nonce, XUID, ticket | `JoinTunnel`, keepalive thread |
| 2 WELCOME | in | nonce, virtual address | `OnTunnelWelcome` (in `TunnelReceive`) |
| 4 DATA | both | out: dest addr, dest port, source port, payload; in: source addr, source port, dest port, payload | `SendDatagram` / `TunnelReceive` -> `g_tunnel_in[dport]` |
| 5 / 6 | out / in | friends request / friends list (`u8 count`, 25-byte entries: xuid, flags, name[16]) | `FriendList` / `OnTunnelLive` |
| 7 | out | invite (`id`, to XUID, session info) | `SendInvite` |
| 8 | in | invite received (+ optional "what" text) | `OnTunnelLive` -> `g_invites` |
| 9 | in | invite/message ack (status 0 delivered, 1 not in game, 2 not a friend) | `OnTunnelLive` -> `g_invite_acks` |
| 10 / 11 | out / in | voice packet | `VoiceSend` / `nhl::voice::OnTunnelPacket` (`online/client/social/voice.h`) |
| 12 / 13 | out / in | voice join / roster | same |
| 14 | out | message to friend (GM Connected "Invite Friends") | `SendMessageTo` |
| 15 | in | message / league invite | `OnTunnelLive` (league invite, `Invite::league`) |
| 16 | out / in (direct socket) | DIRECT-HELLO every 2 s: where the server sees the direct socket | `direct_path.cpp` `Tick` / `Receive` |
| 17 | in | PROBE-START: token, peer vip, peer direct ip:port | `TunnelReceive` -> `direct::OnProbeStart` |
| 18 | out | PROBE-REPORT: token, direct ms, server ms (1.5 s after 17) | `direct_path.cpp` `Report` (via the tunnel socket) |
| 19 / 20 / 21 | game to game (direct socket) | PING / PONG / DIRECT-DATA | `direct_path.cpp` |

### Direct path (`online/client/network/direct_path.h`, `.cpp`)

Every tunneled game opens a second UDP socket on the tunnel socket's own address (`JoinTunnel` calls `direct::Start`)
and says DIRECT-HELLO (kind 16) to the tunnel every 2 s, so the server knows where its router maps it. When Blaze
matches two players who are both outside North America (`PeerWhenFaster`, `PeerOnlyOutsideNorthAmerica`) the tunnel sends both PROBE-START (17) at once: each game pings the other's
direct socket (19 PING / 20 PONG, every 100 ms for 1.5 s, which also opens each router for the other: a hole
punch), then reports its best direct round trip and its own `ServerPingMs()` (18). A pong from another port than
the tunnel saw moves the peer's endpoint there (port-restricted routers).

In the game that follows (peer hosted when Blaze found direct faster), `SendDatagram` asks `direct::Send` first for a
tunnel address: it sends DIRECT-DATA (21: token, source vip, ports, payload) while pongs keep coming (pings every
250 ms with traffic, 1 s without; down after 1 s without a pong in play, 2.6 s while loading) and the smoothed
direct round trip beats the tunnel's (this game's plus the peer's server round trip, from the pings; 5 ms slack each
way). Otherwise it returns false and the datagram goes through the tunnel as before; received DIRECT-DATA enters
the same per-port queues as tunnel DATA (`DeliverTunnelDatagram`). The game's own link (CommUDP) resends what a
path change loses. A pair is forgotten 120 s after its probe once no game traffic has passed for 60 s (a relay
match). Logs `[direct] ...`: probe, report, `game traffic direct`, `game traffic back through the tunnel`, a
10-second traffic line. The token from the tunnel must match every direct packet. Env: `NHL_DIRECT=0` (off: no
socket, Blaze keeps the game server), `NHL_DIRECT=force` (direct whenever pongs come, rigs on one PC),
`NHL_DIRECT_CUT_AFTER=<s>` (rigs: the path dies <s> s into direct traffic), `NHL_DIRECT_LAG=<ms>[,<jitter>]` (rigs:
lag on every packet received, game data and pings alike).

The F1 counter's ping (`CounterPingMs()`) is `direct::PeerPingMs()` while a pair has game traffic (within 5 s):
the smoothed direct round trip while traffic goes direct, else the tunnel's (both server round trips added; the
slowest pair if several). Otherwise, and in every game-server match (no traffic to the probed pair), it is
`ServerPingMs()`.

`TunnelReceive` (one detached thread, started by `StartTunnelReceiver`, which several paths call lazily) demultiplexes by kind.
Unlisted kinds are dropped. DATA is queued only for a port a datagram socket stands for (`PortInUse`: its `PortOf`, the
bound or stand-in port, cached in `g_dgram_port` by the bind hook; an unbound socket stands for 0), else dropped; the queue per
port is capped at 512 datagrams and erased when the last socket standing for that port closes.
Invites (kind 8 and 15) go through `QueueInvite`: a repeat of a sender's last id is ignored (`g_last_invite_id`), a newer
one from the same sender replaces its pending one, and at most 8 wait in all. `g_invite_acks` is cleared at 256 entries.

## 1.2 Sockets and NetDll hooks

- Macros `NHL_TRACE_IMPORT(fn, level)` and `NHL_SOCKET_IMPORT(fn, level)`: pass-through hooks with tracing. The socket variant also
  forwards the host winsock error to the guest (`ForwardWsaError`), because the SDK returns SOCKET_ERROR without setting the
  guest's last error (a non-blocking connect/recv otherwise looks like a hard failure instead of WSAEWOULDBLOCK).
  Hooked this way: `WSAStartup/Cleanup`, `XNetStartup/Cleanup`, `shutdown`, `setsockopt`, `getsockopt`, `ioctlsocket`, `listen`,
  `accept`, `getpeername`, `select`, `XNetDnsRelease`, `XNetQosListen/Release`, `XamShowMessageBoxUI(Ex)`,
  `XamUserAreUsersFriends`, `XamUserGetMembershipTierFromXUID`, `XamUserGetOnlineCountryFromXUID`, `XexCheckExecutablePrivilege`.
- `NetDll_recv` / `NetDll_WSARecv`: also feed `nhl::lobby_pictures::SawNetworkData` (which online players' names the game received).
- `NetDll_socket`: remembers datagram sockets (`g_dgram_sockets`) and starts the tunnel receiver.
- `NetDll_bind`: with `NHL_ONLINE_IP` set, UDP INADDR_ANY binds to it (TCP, i.e. the Blaze connection, keeps the default route).
  If a bind of the game's fixed UDP port fails while tunneled (Linux Proton: port 1000 is privileged; or another program holds
  it), it re-binds to any port and remembers the asked port as the socket's *tunnel port* (`SetTunnelPort`); `getsockname`
  (`NetDll_getsockname`, an SDK stub otherwise) and the tunnel packets report the asked port.
- `NetDll_getsockname` and `NetDll_closesocket` expose the logical port and release pending receives.
- `NetDll_WSAWaitForMultipleEvents` maps Winsock's wait-all flag to the kernel wait type (0 for all, 1 for any).
  On Mac the pinned Metal SDK already converts relative timeouts, so the online hook translates only the flag.
  Without this translation a single relay reply can sit unread while DirtySock waits for every event, and
  Team Play disconnects after about ten seconds. The Windows hook also converts timeouts.
- `XMsgStartIORequest(Ex)`: calls `OnSessionRequest` for XGI (0xFB) requests; before the SDK answers XGI
  `XSessionArbitrationRegister` (0xB001A, which it completes without writing results), zeroes the results header (count,
  registrants pointer: request +24, size at +20 >= 3592) so the game reads 0 registrants, not heap garbage, and retries as on
  a short count; answers XLIVEBASE `XStringVerify` (msg 0x5000C)
  with "all strings pass" (a new Ultimate Team club name was refused before). `XMsgCancelIORequest`: completes a pending request
  with ERROR_CANCELLED instead of the SDK's block-forever wait (a Play a Friend host once froze at the puck drop).
- `XMsgInProcessCall`: only XLIVEBASE 0x58020 (friends enumerate) is handled; others chain to the SDK.

## 1.3 Address resolution and XNet (how connections are redirected)

| Hook | What it does |
|---|---|
| `XNetDnsLookup` | Name ending `ea.com` -> `Cfg().server`; others -> real DNS. Writes a guest `XNDNS`. |
| `XamCreateEnumeratorHandle` | For XTitleServerCreateEnumerator (msg 0x58039) returns one `XTITLE_SERVER_INFO` named `gos-core` at the server (how DirtySock finds EA's XLSP site). Others -> SDK. |
| `XNetServerToInAddr` | A site address (or none) maps to the server; a loopback site maps to the real server when the server is not on this PC. Always logs (rare). |
| `XNetGetTitleXnAddr` / `FillXnAddr` | Reports a static+gateway+DNS+online XNADDR: ina=inaOnline=`Cfg().local`, port 3074, per-instance MAC. |
| `XNetXnAddrToInAddr` | Our own XNADDR -> local; a peer -> its LAN `ina` if same /24, tunnel (10.66/16) or no online address, else its `inaOnline` (public address the Blaze server saw). Sets `g_last_peer` and `g_resolved_peer`. |
| `XNetConnect`, `XNetGetConnectStatus`, `XNetUnregisterInAddr`, `XNetGetEthernetLinkStatus` | Always succeed / connected / active 100 Mbps full duplex. |
| `XNetRandom`, `XNetCreateKey`, `XNetRegisterKey`, `XNetUnregisterKey` | Real random bytes (the SDK fills a constant 0xBB, making both peers' nonces equal); fake keys; register/unregister no-ops. |
| `XNetQosServiceLookup`, `XNetQosLookup` | Return a fake successful `XNQOS` (`FakeQos`: 10 ms rtt, 5 MB/s). |
| `XnpLogonGetStatus`, `XNetLogonGetMachineID`, `XNetLogonGetTitleID` | Logged on (0) when online, else `XONLINE_E_LOGON_NOT_LOGGED_ON`; machine id `0xFA...` from `Identity()`; title id from the kernel state. |
| `XamUserGetSigninState` | Returns 2 (signed in to Live) for user 0 or 0xFF when online and the SDK reports any sign-in (nonzero), and for a local guest (section 5.2). |
| `XamUserCheckPrivilege` | Everything allowed online. |

### Datagram path (peer game traffic)
- DirtySock CommUDP/VDP sockets use native handles directly. `SendDatagram` rewrites the destination: DirtySock reaches peers
  through the XLSP mapping, so the wire address is the Blaze server's (or 127.0.0.1) and is redirected to the real peer
  (`g_last_peer`, or `PeerFor(t_tunnel_client)` for a host with 2+ clients). Ports 17500-27699 are the server's own (QoS and
  dedicated game servers, `IsServerPort` in `peer_address.h`) and are not redirected. Clients up to 0.37.0 know only 17500-17999: with match
  ports above that, a player's next match after a peer-hosted one never reached its server until a restart (production, 2026-12-26). Tunnel addresses (10.66/16) are sent wrapped as kind 4 DATA.
- Arriving datagrams set `g_last_peer` (`LearnLastPeer`) only while `g_resolved_peer` is 0: a joiner that resolved its host
  keeps sending there whoever else sends to it; a host (it never resolves its joiner) learns the joiner from its packets.
  `g_resolved_peer` is cleared when the Blaze game is left (`SetInGame(false)`) and on an `XSessionCreate` with the host flag.
- `LearnPeer` keeps each address's first 24 packets (48 bytes each); `PeerFor(client_id)` searches them for a ProtoTunnel client id
  (the connect header carries it in the clear) so a host with several clients answers each by address. The kept packets are
  cleared when the Blaze game is left; client ids already found stay in `g_peer_of_client`.
  Receive-side learning excludes the configured server, this client (its tunnel address when tunneled), zero and the XLSP
  loopback alias (`peer_address.h`). Only accepted player packets enter the client-id cache and update `g_last_peer`, on
  both native and tunneled receives; `g_last_peer` only on a console that resolved no peer (`g_resolved_peer`).
  Previously a QoS/relay reply from the server overwrote the remembered player; a later friend packet using the XLSP
  fallback could then be sent back to the server. `tools/tests/test_peer_routes.ps1` reproduces the sequence with real local UDP.
  This corrects address routing without bypassing the original loading handshake or changing simulation inputs.
- `sub_82595A78` (ProtoTunnel send): sets `t_tunnel_client` (the tunnel's remote client id) for the duration of the call so
  `SendDatagram` can pick the right peer. Runs in the network layer, not simulation. `sub_82595D48` (ProtoTunnel's pre-encryption
  buffering of one packet) only logs when `NHL_TUNNEL_DUMP=1`.
- Receives: `WSARecvFrom` completes immediately if a packet is queued; otherwise a `PendingRecv` is stored and the watcher thread
  (`WatchPendingRecvs`, select with 5 ms timeout, or the tunnel receiver waking it) signals the guest event. `PendingRecv` holds
  a reference to the event object, not its handle: DirtySock closes the event before the socket, and a handle looked up again
  could by then name someone else's new event.
- Adapted from 3on3ArcadeRecomp's `nhl3on3_net.cpp` (MIT) per the file comment.

## 1.4 Friends, invites, sessions

On Apple Silicon, `shared/app/macos/invites.mm` presents the picker and
incoming invitations on the AppKit main thread. The Metal SDK uses
`StaticItemList` for friends and the title runtime notification broadcaster
for accepted invites. The tunnel packet formats and session data are
shared with Windows. See [Mac testing](../macos.md#friends-and-invitations).

- `XFriendsCreateEnumerator` = `XMsgInProcessCall(0xFC, 0x58020)`: the first call waits in `FriendList()` (sends kind 5, waits
  1.5 s for kind 6); once a list has arrived, later calls return it at once and send kind 5 for the next one; entries
  written as `XONLINE_FRIEND` (0xC4 bytes, `WriteFriend`), presence text "Playing RinkSide". Title id constant `kTitleId = 0x454109EC`.
- `OnSessionRequest` (XGI 0xB0010 create / 0xB0011 delete): fills a host session's `XSESSION_INFO` (random XNKID with
  XNET_XNKID_ONLINE_PEER bit, our XNADDR, key) and tracks it in `g_sessions` / `g_presence_session` (what an invite carries).
- `sub_830D75F0` (XInviteSend wrapper): sends each invitee through the server (`SendInvite`, repeats up to 5 times until acked)
  and `MarkFriendGame`. `sub_830D74C0` (XInviteGetAcceptedInfo): returns the accepted invite (`g_accepted`).
- `XamShowFriendsUI`: SDK stub; the hook opens the overlay picker (`OpenInvitePicker`) only if the right stick reached the game
  within `kInviteButtonWindowMs` (1 s) (`NoteInviteButton`), because the game also calls it unprompted ~1 s after any lobby.
- `XamShowMessageComposeUI`: sends the text as kind 14 messages (GM Connected Invite Friends).
- Public API (`online.h`): `PendingInvite` / `AnswerInvite` (F1 overlay Friends tab; accepting broadcasts
  `XN_LIVE_INVITE_ACCEPTED` 0x02000002 so the game joins), `AcceptGameInvite(game_id)` (spectating: fake inviter tag `"RSWP"<<32 | game_id`
  that Blaze reads as the game id, `GameManager.cs FindByInviter`), `InvitePickerOpen/Friends/InviteToGame/CloseInvitePicker`,
  `OpenInvites` (opens the picker), `LeftStickInvites` (left stick on an online game-setup screen opens the picker; `OnAssetOpen` tracks the screen through
  `\screens\online\gamesetup\`), `HasInviteSession`, `InFriendGame` (an invite sent/accepted marks the game for 3 minutes;
  the overlay only offers engine tunables there), `SetInGame` (called by the network pump), `VoiceTunnel` / `VoiceSend` (voice over the tunnel, kinds 10-13), `PinnedLocalAddr` (`NHL_ONLINE_IP` was given).
- Used by: the overlay (`src/overlay*`, F1), `shared/input/input_block.cpp`, `online/client/social/chat_hooks.cpp`, spectating.

## 1.5 GM Connected plumbing that lives here
`g_league_sockets` marks sockets connected to the league service (port 80 at the server); `NetDll_send` prepends
`X-RinkSide-Xuid`, `X-RinkSide-Gmc: 32` and `X-RinkSide-Ticket` headers to each request start (`IsRequestStart`) on those sockets.
`NetDll_connect` redirects a port-80 connect to loopback/any to the server (`LeagueTarget`) when the server is not local,
and calls `nhl_gmc32_enter()` (online/client/gm-connected/gmc32.h). Details: [gm-connected.md](gm-connected.md).

## 1.6 Roster check (Online Versus needs "the latest roster")
- Hook `sub_831E74F8(checker, url, ver, csum)`: before the original, `UseOnlineRoster` swaps the in-memory roster for the built-in
  online roster (exported at boot by `sub_82A14F40` when called from 0x829CD73C: `SaveBuiltinRoster`) so every player searches with
  the same roster version; afterwards a server version string that is empty returns 1 (waved through). The comparison with a joined
  game's `OSDK_rosterVersion` stands, so players with different rosters never share a match.
- Roster version = `sub_82A08100` (checksum of roster tables). Load: `sub_82A150B8` then `sub_827AE8F8` again.
- The player's own roster is kept (`g_player_roster`, or the roster save that was loaded: hooks `sub_82BB6F98` / `sub_827AE8F8`
  from 0x82BB702C) and loaded back at the main menu: `OnAssetOpen` sees `nhlmainmenubackground.big`, then the hook on
  `sub_8314E1A0` (front-end task update, game thread) calls `RestorePlayerRoster` once out of every Blaze game (`g_in_game`).
- Ranked and public play always use the live roster. See `tools/content/roster_default.py` and `tools/content/roster_xbox.py`.

### Private roster saves

In **Online Versus > Play vs Friend** or **Private Online Team Play** with **Use EASHL Player** off,
the creator selects **Custom Roster** in the game's settings before creating the session.
Use left and right to choose a saved roster by display name. Each new session starts at **Off**
for the live roster. Then invite friends from team or side selection as usual (click the left
stick). This requires a compatible Rust Blaze server and the game tunnel.

When a guest accepts from the main menu, a matching local roster skips the download and save screen.
Otherwise the download opens the regular **Save > Roster** list automatically. Choose **Create new
Roster** or an existing slot, edit the suggested host name if desired and follow the normal confirmation
prompts. Back out of the list to join. Backing out without saving uses the roster for this game only.
The host waits while anyone is downloading, at the save screen or still loading.

Only accept invites from trusted hosts. `match/private_roster.cpp` appends an RSR1 manifest
to the normal session info. The tunnel carries the invite and 9-byte acceptance, reservation, save-screen and cancellation
signals on virtual port 49315. An unanswered invite leaves the game open. The host blocks advance on acceptance
and waits for Blaze to confirm a reservation before the guest can transfer or join.

`network/roster_transfer.h` looks for an exact SHA-256 match in the guest's roster saves. Otherwise the guest
pulls missing 1100-byte pieces over the probed peer socket (kind 22, 32 pieces per request). There is no file
relay. A failed direct path times out if the guest needs the file. The host sends only the selected native
`RosterFile` save, up to 16 MiB, plus its display name in the first piece. No database or profile folder
is shared. Both players need compatible game content. For an optional save, `sub_82BB7F58` preserves
the verified compressed section while the game's slot writer handles the name, overwrite and checksums.
This keeps a renamed save reusable across restarts.

The guest performs the initial live check as usual. Once the game id and roster version agree, the game
thread checks the save CRCs, inflates it with `sub_82BB6EE0`, validates the table layout and loads the save
on the live base. The normal joined-game checksum must pass before the guest can report ready. Leaving
the session restores the live base, then the usual main-menu path restores the player's offline roster.

To reproduce with two clients, enable `NHL_ONLINE_TRACE=1` and put a roster save only in the host profile.
Select it, invite the guest, and try advancing during transfer. Save under another name, then back out.
Restart both clients, repeat the invitation and check that the guest skips the save list. Look for `verified ... bytes direct from host`,
equal `[private-roster] loaded RosterFile` versions, a successful joined roster check and `Custom roster loaded`.
Advance both controllers and check `[match-load] stage 27 passed` on both. Repeat with identical saves and
look for `matching local RosterFile, no download`. Check that a fresh lobby defaults to Off and that ranked
and public lobbies have no selector. Check for paired inputs on both Versus clients.
In Team Play let the match run until both logs contain the two `[match-roster]` lines.
Save one log per client per run, then check the transfer and match startup and
record the result with `python3 tools/tests/private_roster_match.py direct host.log guest.log > match.json`
(use `local` for the second run).

For the three-player Private Team Play check, use separate profiles and a common clock.
Give the second player a renamed copy of the host's save and leave the third player's roster
list empty. Enable `NHL_APT_TRACE=1` and `NHL_ONLINE_TRACE=1` on each client and set Blaze
to `LogLevel: Debug`. Invite both guests. Accept on the empty profile first and on the other
profile a second later, so both reservations overlap. Try Start after the second player has
joined but while the third is downloading, again on the save list, and again just after the
third player backs out while still joining. Record controller events in `inputs.log` with
one local timestamp and input per line, e.g. `2026-12-26 09:12:32.757 host start`.
Once the host can ready up, advance all three players through position lock to the opening draw.

Collect one match in a directory with `host.log`, `cache.log`, `guest.log` (the downloader),
`blaze.log` and `inputs.log`. Optionally include `expected.json`, an array of uppercase player
names in team 0 then team 1 lineup order. Run `python3 tools/tests/private_roster_otp.py DIR`
to check the pending count, blocked inputs, roster sources, match start and all three lineups.

Use a running game server provider for this Team Play check. If Blaze logs
`Dedicated asked, no game server instance: peer hosted`, check the intro's `[waiting]` slot mask.
In three-client Mac runs the fallback showed `001 of 001` and disconnected before play with
both the live and a custom roster. With a dedicated game server the same clients showed
`007 of 007` and reached puck drop. The roster file still travels directly between players.

## 1.7 Other front-end hooks (UI only unless noted)
| Hook | Purpose |
|---|---|
| `sub_831ECC80` (setting registration) | Adds a 3 minute option before 5/10/15/20 for setting 1 (period length; label key `3MIN` added by `tools/content/roster_default.py`). Also calls `BeforeSettingRegistered` (section 2). |
| `sub_82BCB3C0` / `sub_82BCB480` | Tuner-set "not current" and "download failed" (r5 != 1) are turned into the "success" event `sub_82BCB360`; online only. Spectators' loading otherwise stopped at "Dynamic Ratings could not be downloaded". |
| `sub_83185758`, `sub_82C43360` | EASHL's hub (`sub_831855A8`) keeps every item, Leaderboards (id 2) too since 2026-12-23; HUT hub keeps Play Game (0), My Team (2) and Leaderboards (3: the World Table of division sizes, then the `HUTSeasonalPlay` board, see servers/blaze.md), and omits Playoffs (1) and Trophies (4). |
| `sub_82E6DF78` | OSDK sign-in task: sets `g_sign_in_started` (`SignInStarted()`), and ends the 20 s wait for the country once the Live user-info request (NetConnStatus `'xnfo'`) is not `'~inp'`. |
| `sub_8326ED88` / `sub_8326EDE8` (`otp_card.cpp`) | The online player card (`game.custom.playerModule.PlayerModuleComponent`: Team Play lobby header, its selected player, View Sessions) asks `GetUser().LoadUserAttributesSlot(gamertag)` for a slot, then `GetAttributeSlot(slot, attribute)` for attributes 21..25 (wins, losses, OTL, versus rank, skill level), which nothing filled (0, 0-0-0, 1). The first hook notes each slot's gamertag and fetches its Team Play line (every finished team game, Club Rules on or off: `name_tags::FetchOtpLine`, match server `/api/players/<name>/otp`, again after 60 s); the second answers 21..25 from it (W, L, OTL, points in the rank attribute, the player level 1..100 in the skill level one: Blaze `EashlStats.Level`), waiting up to 1.5 s for a line still on its way; an unknown player or no answer reads 0, and LVL 1. `WithOtpPlayerCard` (shared/frontend/branding_assets.cpp) labels the two `PTS` and `LVL`. Logs `[otp-card]`. |

## 1.8 HUT hooks (gameplay-adjacent; HUT is peer hosted, mode 6)
These run in the front end and the pre-game setup; the ones marked sim-relevant must give the same result on both consoles.

| Function | What it is | What the hook changes | Sim relevance |
|---|---|---|---|
| `sub_82F999C8` | card record: custom subtype (+672) | when the game's value is 0, derives the kind from DBID (+616): logo 6000000-6099999 -> 1, arena 6200000-6299999 -> 4, home jersey 6300000-6399999 -> 2, away 6400000-6499999 -> 3, a team's other jersey 6500000 + number * 1000 + team -> 2, + 50000 -> 3 (without kind 4 an arena card was a blank jersey card and could stop the pack reveal) | UI |
| `sub_82F999D0` | card record: asset (+680) | logo -> team (+676); arena -> DBID - 6200000 (its `cards_stadium_<n>` picture); jersey -> byte at card+88 | UI |
| `sub_82FE5670` | describes a card for My Collection | sets ASSET_ID string (logo team id, or jersey picture name via `sub_82F720E0`; an other jersey's team is DBID % 1000) | UI |
| `sub_826F2770` | ION_Uniform.GetIDs(team, filter, column, order) | a HUT club (team >= 100000) lists its kits' NHL jerseys (`ClubJerseys`) | UI, but decides the uniforms played in (both consoles read kits from the server) |
| `sub_826F0128` | ION_GameSetup.GetUniform(side) | maps a club kit to its NHL jersey (`KitJersey`) | same |
| `sub_82F7A7E8` | hands out a club's stadium + share for a game | online: local club's share is rounded the way the sender (`sub_82F7B0E0`) truncates it (`int(share*100)*0.01`) so both consoles agree | sim (pre-game inputs) |
| `sub_82F82470` | recomputes a club game record's chemistry | for HUT clubs 130000 vs 130001 copies the lineup's chemistry (+38036+72, 160 bytes) over the game's (+38268+72) | sim (opening-faceoff desync fix) |
| `sub_82FCF050` (`hut_goalie.cpp`) | rolls "backup goalie starts" (manager +6816) | forces the byte to 0 so the club's starter starts | pre-game; both copies run it |
| `sub_82F82668` (`hut_boosts.cpp`) | HUT team builder: 20 squad entries of 120 bytes (+0 player id, +16 position, +52 five u32 category boosts = the card's boosted category minus its base, i.e. its training TRNG at card record +768+c; +72 one signed boost byte per rating, from card +97, added to the roster rating capped at 99) | adds each category boost to that category's ratings (skater slots alphabetical: 1 acceleration .. 25 wrist power; goalie 1 aggression .. 19 vision; groups as tools/content/hut_cards.py) before the game adds +72; the game itself never did, so training and the coach changed only the card | sim (both copies build both clubs from the same card data) |
| `sub_82F82DE0`, `sub_82F7B0E0`, `sub_82F98DC8`, `sub_82F7EA00`, `sub_82B387A8` (`hut_legacy.cpp`) | the local club's cards into the team builder's entries / into the pre-game packet for the opponent (entries at +364); a card's player id (low 24 bits of its DBID; the whole DBID is at +616); the builder's player lookup and roster record load (ratings at +130 + slot, less 36) | a Legacy card (DBID bits 24 up: 24, 33-35 or 40) plays with the shipped game's ratings, from `hut_legacy_ratings.inc`; the sender marks it in the packet entry's last boost byte (+72+35, otherwise 0) and `sub_82F82668`'s hook takes the mark off | sim (both copies build both clubs; both must have this code) |
| `sub_82FA53A8` (`hut_favorite.cpp`) | HUT createPack RPC stub (CardHouse 401), request in r5: +0x10 PTYP, +0x14 DCID | DCID 0 becomes `0x7F000000 \| favourite team` (profile byte setting 28 at `*0x83BD3074 + 0x7D0`, or Seattle/Vegas from `schedule::ExtraFavorite`), so the server gives a new club that team's logo and jerseys | UI thread, no sim effect |
| `sub_82FEB640` (`hut_coins.cpp`) | getConfig's award table (CFGL 27-50 through `sub_82FEAA28`; config object `vcall(vcall(u32[0x83BFDB70], 4), 488)`, slot i at +8i) | also reads CFGL slot 1, the online percent (servers send `Values[1]`, 200; 0 or none: 100), and slot 2, the coins offline games can still pay today plus 1 (0: no limit) | UI |
| `sub_82FA7F80` (`hut_coins.cpp`) | HUT matchRegisterStart RPC stub (CardHouse 1000), at each HUT game's start | latches online = the Blaze game's `OSDK_gameMode` is 6 (`OnlineGameMode`); logs `[hut-coins] HUT game start: online` | UI |
| `sub_82FDFC50` (`hut_coins.cpp`) | an award's rate (r5 0) or cap (r5 1), award r4 0..11, from the table at manager +0x20000-3060 | an online game's rates x the percent: every Game Awards line, the total and the playGame CRED are the online amount (servers pay it as sent) | UI; the coins paid |
| `sub_82FEB190` (`hut_coins.cpp`) | works out a game's Game Awards total (r3 manager; +16 the user is home, +52 the total) once at its end, for the user's team | an offline game nobody played (under 5 passes tried + shots by the team, or under 30 controller actions, or a looped macro: `pad_activity` `Repeated` over 0.5) is worked out with every rate and the Fan Appreciation base (CFGL 138) 0: 0 coins on screen and in CRED, and a corner notice says why. A game over the day's offline limit keeps its total; a notice says what was paid. Team stats: `u32[0x83C1D120]` + side * 1876 (home, away), int16 by stat number (0 goals, 15 shots, 27/28 passes completed/tried, 29 faceoffs won, 35 time on attack in s, 36 hits) | UI; the coins paid |
| `sub_82F74128` (`hut_store.cpp`) | does the Marketplace offer for pack type exist | returns 0 so packs are coin-only | UI |

Club ids: 130000 local user's club, 140000 single-player opponent, 130001 the online opponent (`online/client/hut/online_lineup.cpp` comments).

## 1.9 Integration notes
- `Cfg()` is evaluated once; changing env after the first call has no effect. It blocks up to ~3 s (plus DNS) at startup if
  `NHL_ONLINE_TUNNEL` is set and the server does not answer (2 attempts x 1.5 s); the address can come later (section 1.1).
- The tunnel receive thread starts lazily (first datagram socket, friends request, voice, ping query). `ServerPingMs()` starts it.
- `thread_local` state: `t_tunnel_client` (set by the `sub_82595A78` hook, read by `SendDatagram`) and `g_seasons_menu` (set by the
  `sub_831855A8`/`sub_83185758` hooks, read by the `sub_82C43360` hook). Outside those hooks the values are 0/None.
- The roster swap runs on the game thread inside `sub_831E74F8`; the restore runs inside `sub_8314E1A0` between task updates.
- Two hooks on one function are impossible; the probe's pass timing for `sub_828ADFD8` goes through `online/client/netplay/sim_sync_jobs.cpp` for that reason.

---

# 2. `session_settings.cpp` - Create Game Session rows (Ejections, Skaters, Club Rules)

Purpose: the Team Play lobby's Create Game Session screen gets (a) OTP Club Rules on by default, (b) an **Ejections** row (off by
default) under Penalties, (c) a **Skaters** row (5 or 3, "Format" in the UI) under Club Rules. UI/setup only, but the resulting
Blaze game attributes feed the simulation rules (section 3).

Mechanism (read the file's header comment for the table addresses): the game registers online settings 0..26 through
`sub_831ECC80(settings, id, count, values[], labels[], any, any label)`. A setting registered later than a view is built is in no
view, so RinkSide reuses unused Arena settings: **18** (`godStarLevel`) becomes Allow Mid-Game Joining (attribute `"MidJoins"`, default 1; see
[mid-match-join.md](mid-match-join.md)), **21** (`godTournyRND`, attribute `GodMatchupTournyRound`) becomes Ejections
(attribute `"Ejections"`, 0/1 labelled `TXT_OFF`/`TXT_ON`, default 0), and **20** (`godTournyID`) becomes Skaters (attribute `"Skaters"`,
values 5 / 3 labelled `TXT_SKATERS_5` / `TXT_SKATERS_3`, default 5). Texts `TXT_EJECTIONS(_HELP)`, `TXT_SKATERS(_HELP)(_5/_3)` come from
`tools/content/roster_default.py`.

| Symbol | Role |
|---|---|
| `nhl::online::BeforeSettingRegistered(ctx, base)` | Called first by the `sub_831ECC80` hook in `online/client/match/period_length.cpp`. Sets Club Rules default (setting 8) to 1 once; remembers the TXT_OFF/ON keys from Created Plays (setting 6); rewrites registration args for settings 20 and 21. |
| `Define`, `OffOn` (Ejections, Skaters, Allow Mid-Game Joining) | Patch the game's read-only tables (`kKeys 0x83A968C8`, `kLabels 0x82179FC0`, `kHelp 0x8217A030`, `kDefaults 0x82179F50`, and every copy of the attribute table in `kAttributeTables[]`) with `VirtualProtect` through `StoreImage`; refuse (warn) if the slot is not the expected Arena setting. |
| `sub_831E99E8` (OTP views builder) | Sets `g_otp_views` while it runs. |
| `sub_831E76E0(view, key, visible, enabled, ?, allowed, default)` | While `g_otp_views`: Club Rules (`CLBRULE`) default 0 -> 1 in session views (a default of -1 means a search "any" view and is left); after it, adds the Skaters row after `CLBRULE` and the Ejections row after `GPEN`. Also calls `RoomView` (trace) for `O_V_ROOM`. |
| `sub_8327BD60` (settings adaptor SetContext) -> `StartClubRulesOn` | In `O_V_ROOM` / `OCS` views starts Club Rules at its default (on) each time the screen opens. |
| `sub_8327BE20` (GetSettingsArray) -> `ShowEjections`, `ShowSkaters`, `ShowMidJoins` | Copy flags bytes +12 (changeable), +13 (shown), +56/+57 (sent as attribute) from Penalties / Club Rules to the new settings; Skaters moves right after Club Rules, is hidden and reset to default when Club Rules is off, makes Period Length follow Skaters (3 on 3: 3 min; 5 on 5: 5), and caps Max Number of Players (`O_MAX`) at 8 for 3 on 3. `NHL_TEST_SKATERS=3` forces 3 once. |
| `sub_8326AAB0` (matchmaking CreateSession) | Re-applies `ShowEjections`/`ShowSkaters` right before the session is made; trace only otherwise. |
| `sub_8326E018`, `sub_8326E078`, `sub_832C19B0` | Trace-only (`NHL_SESSION_TRACE=1`) wrappers. |

Struct offsets (settings adaptor `+24` group, `+28` view; view `+52` name; group `+32` data array, `+36` count; setting `+12/+13/+56/+57` flags,
`+20` key, `+52` value object whose `+48` is the value count, `+52` the current value, `+56` the default) are in the comments.
Related: [../servers/blaze.md](../servers/blaze.md) (the server persists these as game attributes `Ejections`, `ClubRules`, `Skaters`).

---

# 3. `match_rules.cpp` - what mode is this match, and EASHL rules

`nhl::online::UpdateMatchRules(ctx, base, game)` is called every network pump from `online/client/social/chat_hooks.cpp` (hook `sub_82E972E8`, when
the caller is the pump) with the joined Blaze game object (0 for none). It reads the game's attribute list (`Attribute()`: sorted
24-byte entries from `u32[game+0xD8]` to `u32[game+0xDC]`) and derives, identically on every console:

| Attribute read | Meaning |
|---|---|
| `OSDK_gameMode` | 5 Club (`kModeClub`), 3 Team Play (`kModeTeamPlay`) |
| `ClubRules` | `"abstain"` (plain Team Play), `"0"`, `"1"`, or other (EASHL Drop-In search values) |
| `Ejections` | `"0"` (EASHL rules: majors keep playing) or `"1"` (standard: misconducts eject) |
| `Skaters` | `"3"` for 3 on 3 |
| `RSOBS/RSREL/RSDLY/RSMODE/RSWCH` | spectating (passed to `nhl::observer::OnGame`, see [spectating.md](spectating.md)) |

Derived state, accessors in `online.h`:
- `EashlRules()`: `mode == 5`, or Team Play with ClubRules set (not abstain); in Team Play (mode 3) an `Ejections` of "0"/"1" overrides that: `eashl = (Ejections == "0")`.
  Server counterpart: `online/blazeserver/ResultForwarder.cs IsEashl`.
- `TeamPlayGame()`: mode 3 or 5 (the dedicated relay's games; used by the desync trace and 3v3).
- `EashlFights()`: mode 5, or mode 3 with ClubRules neither empty, "abstain" nor "0".
- `SetThreeOnThreeSession(Skaters=="3" && (mode==5 || (mode==3 && ClubRules=="1")))`.
- `LobbySession()` / `LobbySessionClubRules()`: a lobby session is mode 3 with ClubRules "0" or "1" (returns 0/1; -1 otherwise).
- Logs one line per change: `[match-rules] game ...`.

Hooks:
| Function | What it is | Change | Sim? |
|---|---|---|---|
| `sub_83481650(rules, player, penalty type)` | returns 32 (game misconduct) for some penalty types when a major is called (caller `sub_83485BD0`) | In an EASHL game answers 0: the 5 minutes stay, then the player plays on (a human who sat out a major previously never came back) | **sim** (decided from shared Blaze attributes) |
| `sub_8313A340(_, on)`, `sub_8313A320` (vtable +44 setter) | set the game's own OTP Club Rules bytes (setup at `0x83C172E0`, +8 setting, +9 "has been on") as a copy makes/joins a session | After the originals, `SetOwnClubRules` forces +8 = 0 and +9 = 1 (Club Rules on) or 0 (off) for lobby sessions, so every copy agrees | sim-adjacent: affects the native lobby exchange and loading |
| `sub_831408C0` | reader behind `ION_GameSetup.IsClubRulesEnabled` | Returns the session's Club Rules in lobby sessions | UI and setup |

Why it exists (long history in the file header): 0.24.1 overrode only the screens' reader so the native code disagreed and the host
sat on "Please Wait"; 0.25.0 gave every copy Club Rules on and matches of 3+ players crashed while loading (call to 0 in `sub_82E78C30`);
0.25.1 kept both off and lost the native EASHL lobby exchange (pros, locked positions). Current rule: Club Rules on = +8 0 / +9 1, off = 0/0
after both setters and whenever the session is known. Do not change without reading that comment.

---

# 4. `lobby_positions.cpp` - every human starts at the position they picked

Problem: the native lineup gives a joining human the first free entry of their team (`sub_829D8E90`), ignoring the side select pick.
With the native Club Rules exchange disabled in lobby sessions (section 3), nothing placed them. Fix (only when
`LobbySessionClubRules() == 0`, i.e. a lobby session with Club Rules **off**, and `NHL_LOBBY_POSITIONS` not `0`):

1. `nhl::online::OnAptTrace(text)` (called from `shared/frontend/apt_trace.cpp`, the Apt trace callback) parses three trace lines of the side
   select's start loop: `GetUserByAdaptorData: user = <name>`, `NHLOTPUser::GetPosition: position: <n>`, `nPlayerLib::setPositionLock`
   -> `g_picks[gamertag] = position` (log `[lineup] pick: <name> <pos> (row <n>, Any first)`). `::OnStartGameSuccess` clears picks.
   With Club Rules off, Position Lock lists "Any" first and the reported number is the row (Any 0, C 1 ... G 6), so it is read one
   lower and Any is no pick. Read as the position itself, every pick was played one row down (C at RW, LW at RD, LD in goal, Any at C):
   the "wrong position, benched" reports from player rooms (rig: `three_humans.ps1 -PlayerRoom -RoomPassword -ClubRulesOff`).
2. Hook `sub_8313D6F0` (controller pass, setup state 3, once a match): swaps picks out, logs both lineups (`LogLineups`), and for each
   team's lineup calls `Place`, which moves each human into the entry of their picked position (entry index = position: C 0, RW 1, LW 2,
   RD 3, LD 4, G 5), holds them to its roster player (`+0x28`), and lets other humans/CPUs fill free entries.
   - The player is the team's first-line player at that position, read from a team data built the way the EASHL CreatedPlayer apply builds one (`sub_82E53E80(38520, 15, 0x8216B378, 0, 16, 0)`, `sub_82C38988`, `sub_82C35328(gd, team, 6, data, 38520)`, then `sub_833FBEA0` and `sub_828A3478`): LW `+38036`, C `+38037`, RW `+38038`, LD `+38048`, RD `+38049`, G `+38086`. Logs `[lineup] team N first line from its team data: ...` and, at the first faceoff, `... first line in the match's team data: ...` (the same bytes in the match's own teams, `*0x83C1D610 + 38520 x team`).
   - Also logs every lineup entry's raw 48 bytes (`[lineup] controller pass bytes team N <pos>: <hex>` before the controller pass, `[lineup] first faceoff bytes ...` at the first faceoff) so copies can be compared field by field; entry +0x1D differs per copy by nature (team-relative numbering) and +0x18 is cleared to FFFFFFFF by the first faceoff.
   - The fixed numbers used before (C 1, RW 2, LW 0, RD 13, LD 12, G 18) are an EASHL club team's. An NHL team lists its players in another order (rig, Club Rules off: team 0 C 0, RW 1, LW 6, RD 11, LD 9), so Team Play humans were held to depth players and watched from the bench (2026-11-19 report: LW pick played the 2nd-line RW, C pick the 3rd-line RW). A byte that is not a roster player falls back to the fixed number.
   - Every line, not just the first (`online/client/match/team_play_lines.cpp` `FollowLines`, after every A tick from `OvertimeAfterATick`; Club Rules off lobby sessions only, `LobbySessionClubRules() == 0`, not EASHL 3 on 3). The game's lines are the NHL team's own four, held players included. Held to his first-line player, a human watched from the bench while that line was off (2026-12-02 report). Kept on every line instead (`KeepHumans`, 0.32.x to 0.33.3), he never went for a change, played the whole game tired and sat in the box for his own penalties (2026-12-14 report: "If I pick center, I will be Robert Thomas all game"). Now, when a human's held player is off the ice or in the box (the team object's on-ice slots `*0x83C1D26C[team] + 424`, less boxed players), the hold moves to the skater on the ice whom some line has at his slot (line slot LD 1, RD 2, LW 3, C 4, RW 5 by `sub_833CCE18`), else (a penalty kill unit without his position) a skater on the ice at his end of the rink, else any, never one another human holds. It writes lineup `+0x28` and hands the human's controller to the new player. These humans have no held controller user (the 12 users at `0x83C172EC + 4` hold -1, `sub_8313DC90` never runs), so the line change decider `sub_83409958` (human = player `+368` set) changes their player like a CPU's. The game gives a controller a player at each faceoff from the hold, but when a changing player reaches the bench on the fly (`sub_833BFAB8` at `0x833C008C`) only a controller of the free kind (`+3` 255) is given another (`sub_835242F8`). A held human's is not, so he kept playing his player on the bench until the next whistle, then played the player the hold had moved to (2026-12-17 report: "I went for a line change as 1C and then was just sitting on the bench until the next whistle"). Now FollowLines keeps each human's controller id while his held player has it (player `+0x22C`, -1 none) and gives it to the new player with the game's own attach, `sub_83521318(controller, player)` (controllers at `0x83C86230`, 160 bytes by id: `+1` id, `+2` player index `team * 20 + roster`, `+3` kind), which takes it off the old player; the kind is kept (`sub_8351BAA8`, which the game's handover `sub_8340CF40` calls first, would make it free). At a whistle the game drops every controller and gives them back at the faceoff from the hold, as before. Every copy runs it after the same A tick on the same state. Logs `[lines] follow: team T entry E (owner X) held a -> b (line L | on the ice), controller C (kind K, had player P)`, and a warning `... not handed over` if the controller did not move; with `NHL_3V3_TRACE=1` also `[lines] controlled: tTrR=cC ...` when the controlled players change. `NHL_TEST_LINE_CHANGE=<A ticks>`: that often in live play each held human's player reaches the bench in a change on the fly (`TestLineChange`: the next line's player wanted through `sub_833FF5C0`, then the bench arrival's own steps, `sub_8341EFE8`), since the rig's idle pads make the game change no line on the fly. Rig: `three_humans.ps1 -ClubRulesOff -PlaySeconds 480`.
3. Lineup location: `u32[0x83BFE99C]` (game data `gd`), team lineup `u32[gd + 0x68 + 4*team]`, six 48-byte entries; entry +0 owner
   (0xFFFFFFFF CPU, 0 local, index<<8 remote), +4 gamertag.
`nhl::online::LogLineup(base, why)` is the public logger, called from `c1_capture.cpp` at each match's first faceoff.
`nhl::online::LogLineupChange(base, why)` logs both lineups when a human's entry, owner or held player changed; `observer_alias.cpp`
calls it around the type-2 receiver `sub_832122C8` ("before/after exchange") and CreatedPlayer apply `sub_832170E0`.
Sim relevance: **sim** (changes the lineup on every copy alike, from arbitrated picks); runs at setup, not per tick.

Club Rules **on** (EASHL lobby sessions): humans keep their join-order entry and the game's own EASHL setup holds them.
`sub_832170E0` (CreatedPlayer apply) sets each human's held player (lineup `+0x28` and player object `+108` via `sub_8313DC90`)
from `sub_83147D20(_, position, team data)`, a byte of the team's line setup per position: G 0 `+38086`, LD 1 `+38048`,
RD 2 `+38049`, LW 3 `+38036`, C 4 `+38037`, RW 5 `+38038` (rig: G 18, LD 12, RD 13, LW 0, C 1, RW 2; player logs: G 18 or 19).
Call sites `0x832173C8` (record loop) and `0x832175A0` (lineup loop). A 2026-11-16 player log had a G pick looked up to 0 (the LW's
player): six skaters and an empty net on every copy; why the byte (or his position) was wrong is not known. The hook on
`sub_83147D20` (those two call sites only) logs every lookup (`[lineup] position G -> roster 18 (team data ..., from ...)`) and turns a
G lookup that is not 18 or 19 into 18, the starting goalie (`[lineup] G looked up to roster N ...: held to 18`, a warning); every copy
makes the same lookup on the same data. Off with `NHL_LOBBY_POSITIONS=0`. `NHL_TEST_GOALIE_LOOKUP=<n>` (rig) makes every G lookup
there answer `n` first (0 reproduces the report). Rig: `three_humans.ps1 -P3Goalie` with `NHL_TEST_GOALIE_LOOKUP=0` set
(with `NHL_LOBBY_POSITIONS=0` too, Player3 plays a skater).

The byte itself: each team's starting goalie in the game data's own team block (`u32[gd + 4 x (31 + team)]`, byte +38086;
`sub_82C35328(gd, team, 6, ...)` copies that block into every team data, the match's included). EASHL club teams start 18 or 19.
In a 2026-11-21 lobby game (Club Rules on, no human in team 1's goal) it was 0 on three copies and 1 on the fourth: the match's team
data took it and the copies split from the opening faceoff (`[sync-vote] ... slot(s) 1 differ` from record 6). Before the controller
pass (`sub_8313D6F0`, every copy, Team Play games), a starting goalie that is not 18 or 19 is set to 18
(`[lineup] team N starting goalie in the game data is roster M: set to 18`). `NHL_HOLD_GOALIE=0` leaves it;
`NHL_TEST_TEAM_GOALIE=<n>` (rig) first sets team 1's to n + the last number of the copy's `NHL_ONLINE_IP` (a different wrong goalie
on each copy). Rig: `three_humans.ps1` with `NHL_TEST_TEAM_GOALIE=0` (and `NHL_HOLD_GOALIE=0` to see the desync).

---

### EASHL CPU fill: the same CPU players on every copy
After the CreatedPlayer apply, `sub_832170E0` makes a CPU player for every roster place no human holds (loop 0x832176CC-0x83217824, 20 places a team, flags in its frame at r1+112): `sub_83214060` draws the player's name, ratings and looks from the gameplay generator `sub_8330C2C0` (16 direct draws; state u32 `0x83C875B4` = AD+0xAC), then a free jersey number from the same generator (0x83217744, a 100-byte taken table a team). Just before the loop the generator is seeded from the Blaze game's shared seed: `'gsmp'` vfn 0x28 -> `sub_83403378` (call returns at 0x83217638; both servers set the seed to the game id). So every place's player depended on how many draws every earlier place made.

Prod 2026-12-16, games 8541 and 8542 (`out/triage-1216`, the players' sync traces): the copies that parted at the opening faceoff had different CPU players on both teams; where a copy had one human more or less (8541 dafzz04's copy without BROCK LEE, 8542 notfoxxzy's copy with his own NOT FOXXZY where the others had a CPU), and once with the same humans (8541 moody2214), every later place got the next player of the same stream, so heights and ratings differed. The faceoff agreement cannot repair it: the team data is not in the archive.

Fix: a hook on `sub_83214060`, only for the call from the fill (return 0x83217718), seeds the generator from the Blaze game id (`nhl::chat::GameId()`), the team (r27) and the place (r31) before each CPU player. A place's player no longer depends on the other places; copies that agree on who is human at a place agree on its player. Still open: why a copy's set of humans differs (the created players gathered earlier in `sub_832170E0`). `[cpu-fill] game seed <s> (Blaze game <id>, local slot <n>)` logs the native seed on every copy, so a copy with another seed shows in its log. `NHL_CPU_FILL_SEED=0` turns the fix off; `NHL_TEST_CPU_FILL_SKEW=<slot>` (rig) makes that copy draw once more before the fill. Rig 2026-12-16 (`otp_match.ps1 -Seconds 60 -Env NHL_TEST_CPU_FILL_SKEW=1`): fix off, Player2's rosters differed and its copy fell out of step and rewound every ~8 s (FAIL on both new checks); fix on, rosters identical, no copy out of step (PASS).

# 5. `three_on_three.cpp` - EASHL 3 on 3 mode

Full feature description (parts table, engine counters, dev flags): [../../documentation/online/eashl-3v3.md](../../documentation/online/eashl-3v3.md). In this file:
- `ThreeOnThree()` = `NHL_3V3=1` or the joined game says Skaters 3 (`SetThreeOnThreeSession`, from `UpdateMatchRules`).
  `ThreeOnThreeOutdoorIce()` = that unless `NHL_3V3_OUTDOOR_ICE=0`.
- `sub_832F0240` (`ION_GameSetup.IsSelectPlayNowOnBoot`): in a Team Play game answers only whether this is a 3 on 3 session (the game's
  own value is a profile setting, which blocked RD and a wing in 5 on 5), so Team Play's position check offers C, one D (LD or RD) and one wing
  (`tools/content/ui_patch.py three_on_three_positions`). Front end.
- `sub_836110E8` (arena stadium id): 3 on 3 plays in stadium 700 (Winter Classic outdoor) unless 254 (practice) or negative. Rendering/loading.
- `sub_8369D298(slot)` (loads an ice piece decal): sets look+124 (center ice) to 510, blanks ad slots 3..18 (so frost is drawn under them),
  restores after the call. `shared/filesystem/loose_tree_device.cpp` serves the blank ads / `centerlogo_510` opaque (`kOutdoorIceDecals`).
- The 3 on 3 strength itself is in `shared/gameplay/overtime.cpp` (`SetBoxStrength`, `KeepSlots`) and is **sim**; it is only gated by `ThreeOnThree()`.

## 5.1 Co-op Play a Friend (the same native, outside Team Play)

Two friends on one side of an Online Versus game against the CPU. Outside Team Play `sub_832F0240` answers `CoopVersus()`
(`match_rules.cpp`: OSDK_gameMode 1, not a relay game, `InFriendGame()` = an invite sent or accepted for this game, and not
`NHL_COOP_VERSUS=0`); else the game's own value (its only other reader is the boot flow, outside any game). Logs
`[coop-versus] Play a Friend: both friends may take one side` once. The menu side is generated at launch by
`online/client/lobby/coop_versus_assets.inc` (`PrepareCoopVersusAssets`, both files or neither; `[coop-versus] Play a Friend co-op ready` when made):
- `fe/ion/game/custom/customlibrary.big` (`WithCoopVersusRoom`): `NHLVersusSession.GetMaxUsersPerGroup` 2 and `GetMinUsersPerGroup` 0
  when the native says co-op (stock 1 and 1). The arbitrator that uses them is `NHLVersusArbitrator` (same file): a move into a group
  is refused while `GetUserCount() >= max` (`IsGroupFull`), and start needs `min` users in every group (`IsMinimumUsersInGroups`).
  `NHLHUTSession` (HUT) is untouched. Also `NHLVersusGroup.RequestReadyAllPlayers_Async` (Starting Lineups' Advance readies
  every user of the presser's group, made for local guests): in co-op only this console's users (`User.IsLocal()`), because the
  host's Advance otherwise started the match before the friend committed his lineup record and the friend got no player.
- `fe/ion/online/core/gamesetup/framework.big` (`WithCoopVersusSwitch`): `GameSetupBaseScreen.localEventHandlerBase` (every screen
  binds it through `cafe.utility.Delegate` when made) gets LEFT (37) / RIGHT (39) on Versus team select
  (`instanceof game.screens.online.gamesetup.versus.NHLTeamSelectScreen`, session not ranked: a friend invite also marks the
  next game joined within 3 minutes as a friend game): the local user, if not ready, asks
  `RequestGroup_Async(VersusSession.GROUP_LEFT | GROUP_RIGHT)` (Away is the left panel; the host's own join takes Home, group 1 on the
  rig). Every other key and screen goes to the stock handler. Team select had no key for sides: a joiner is placed by
  `_GetNextEmptyGroupIndex` (Home if empty, else Away), so a friend joins Away as before and RIGHT moves him to Home.
  The legend: `cafe.utility.Delegate.Create(screen, screen.getCurrentHelpItemsNormal)` (how team select hands the help manager its
  items at each state change) gets a wrapper that adds `LAS_LR` "Change Sides" in the team-select state, co-op, not ranked.
- The match needs nothing more: the native lineup puts both humans in one team (`[lineup] first faceoff team 0: C=Player1 ... RW=Player2`,
  team 1 `no humans`, alike on both copies) and the 2-player comm plays it. Casual Versus results only go to match history.
- Known gap: team select shows one name per side (the second friend's name is not drawn): the name display is the 1:8 rewrite
  `UserDisplayV8` (`shared/frontend/branding_assets.cpp`), which uses 75 of the 81 literal records its function had; a second name needs ~14.
- RE notes (1:8 team select read with `tools/re/apt_disasm.py`): `_NonLeagueLocalEventHandlerNormalPlayer` handles UP/DOWN (team),
  OPTION_LEFT (random team), L1/R1 (league), SELECT (help); `_GetMaxControllersPerSide` is local guests per side (1, or 4 with guests).
- Rig: `tools/e2e/coop_friend_versus.ps1` (co-op, and `-OneVsOne` for Play a Friend as before).

## 5.2 Local guests (a second controller on the same PC)

Two players on one PC, on one side, with one account. The game has it: at Versus team select LEFT / RIGHT (towards the
player's own panel) on a free controller calls `Session.AddLocalGuest_Async`, which shows `OSDK_INSUFFICIENT_GUESTS` and then (its OK, `_LoginGuestController`)
`CPreGame::LoginController` (`sub_83279D30`): Xbox's sign-in screen. A guest is not another Blaze player: he is `iNumGuests` /
`guest<n>` in the attributes of the one signed-in player, so the server and the opponent's account list do not change.
`online/client/social/local_guests.cpp` does what the sign-in screen did:
- `sub_83279D30` notes the asking controller; `XamShowSigninUI`, called inside it, sends UI opened (0x9, 1), signs that controller in
  as a guest (`nhl::profile::SignInGuest`), then sends sign-in changed (0xA, a mask of the users signed in: `sub_82ED9B78`) and UI closed (0x9, 0). `CPreGame` notes who is signed in at
  the opening (`sub_832C5908`) and looks for the guest at the closing (`sub_832D0600`); the SDK's stub sends no opening and signs
  nobody in, so the game kept asking. Any other caller still gets the stub.
- What makes a user a guest (`shared/profile/profile.cpp`, `xnet.cpp`): `XamUserGetSigninInfo` flags bit 2 (`sub_8324A8F0`), a name that
  ends in `)` (`sub_83279FD8`), a Live XUID with the guest number in bits 54-55 (`sub_82EC5E20`). So `<name, 12 letters>(<n>)`.
- Guests are signed out when the online game is left (`SignOutLocalGuests`, from the chat pump): offline modes see controllers 2-4 as before.
- No message first: `WithCoopVersusSwitch` (section 5.1, `framework.big`) wraps `AddLocalGuest_Async` to call `_LoginGuestController`
  itself when the controller is not signed in. LEFT / RIGHT the other way takes the guest out again (`RemoveLocalGuest_Async`).
- "Ignore extra controllers" (launcher, advanced controller settings; off by default) still hides controllers 2-4, so no guest can join with it on.
- Rig: `tools/e2e/coop_friend_versus.ps1 -LocalGuest` (Player1 and his guest against Player2).

---

# 6. `fight_rules.cpp` - EASHL fights need both players' Y

Active when `EashlFights()` (club game, or Team Play with OTP Club Rules on). **Sim** (fights are lockstep; Y presses are shared input).
- `sub_833C7BA0(player, ?, ?, opponent, reason, ..., hit)`: the single entry that offers a fight (the "Fight? Y" prompt). If the call's
  return address is one of the automatic offer sites in `kAutomatic[]` (`0x83596B30` in `sub_83596948` hit; `0x833D8F8C` in `sub_833D8DF0` fighter search;
  `0x83477DFC` in `sub_83477BA8` hit event; `0x83478460` / `0x8347863C` in `sub_83478358` / `sub_834784D8` goalie contact), the offer is suppressed (returns 0)
  unless one of the players involved (player, opponent or hit player) pressed Y within `kYWindow` (60 input records, ~2 s, counted with `nhl::probe::StreamIndex()`). Other reasons (faceoff fights 0, 5, 12, 20, scrums) are untouched.
- `sub_8330EAB0`: when action 30 returns true from `0x83522FEC`, records the Y press with the record index (player in r28).
- `FightRulesStartMatch()` (called from the `sub_8313E798` StartMatch hook in `observer.cpp`, every copy) empties `g_y`: kept from the last match,
  a Y pressed in its final seconds could still count on copies that played it and not on one that joined fresh.
- `NHL_FIGHT_TRACE=1` logs offers and presses.

---

# 7. `versus_repeat.cpp` - late input repeats in Versus/HUT

Online match loads (Team Play/EASHL and friend Versus) also log `[match-load]`
from the native `sub_828AD300` gate, whose loader+0x54 selects stages 0..27.
It logs stage changes, pass/wait transitions and a waiting-stage update every
ten seconds with elapsed host time, poll count and stream index. The native
gate always runs and retains its return value; this neither releases a gate
nor introduces a simulation timeout. It identifies a stall before input-query
or first-A-tick diagnostics can run. No extra threads or files are created.

StartMatch logs its completed reset, and the first two-player query logs the elapsed
wait, roster count, relay flag and result. The two-player query also emits
`[versus-load]` diagnostics whether repeat mode is on or off
(including peer-hosted friend games). After its StartMatch reset, it reports the
first paired nonempty inputs, or while the query is being polled, every ten seconds reports elapsed host time,
player count, relay flag, query result, received packet count, current lengths and poll count.
These messages do not alter input, clocks, timeouts or match state. A paired-input
message establishes input delivery, not completion of loading or gameplay.

The repeat rules are on by default, `NHL_VERSUS_REPEAT=0` turns them off (`RepeatWanted()`; the comment says it should later come from a Blaze attribute so both copies always agree).
Research: `documentation/archive/netcode-research/l5-versus-empty.md`. **Sim** (the repeat changes what input is consumed, so both copies must have it on).
- Input guards (every 2-player game, no env needed): the `sub_825831F0` hook runs on its own frame with both lengths zeroed and does the empty-ring receive (`sub_825844A0`) itself first.
  An input that would overflow the 256-byte buffers (or come out negative) is posted as empty, with a `[versus-input]` log line.
  Decoder tail guard (`sub_831454F8`): an input shorter than its own records, or whose tail would pass 256 bytes, is decoded without the tail.
  CommUDP slot guard (`sub_82598B60`): a packet longer than the slot width minus 20 is dropped.
- Problem: the 2-player comm drops Empty entries, so on the relay one late input stalls both games. The multi comm repeats the last wire bytes.
- Hooks: `sub_8320F170(comm)` (the StartMatch reset) clears state and sets `g_on`; `sub_825831F0(dist, ours, &ours_len, theirs, &theirs_len)` re-implements
  the 2-player query by calling `sub_82583288` itself, keeping kinds, opening a start gate once both slots sent a non-Empty (`[versus-repeat] start gate open`),
  saving each slot's last bytes for kinds 2/3, and re-posting them on kind 1 (Empty). `dist` fields: `+0x5D8` local index, `+0x5DC` players, `+0x5E0` set by the first
  CombinedInputs packet (0 = peer hosted: untouched). Logs a repeat count every 1800 packets.

## 7.1 `versus_pace.cpp` - the input send clock on the relay

Players reported (2026-12-15) speed-ups at faceoffs and mid-play, gone after a stoppage, and a "muddy" feel since Versus moved to the relay (v0.32.13). Production relay logs: every 2-player relay game ran 200-800 catch-up rounds, team games 0; a 3.4 s outage gave 644 rounds (about 20 s of both games at 2x).
- Cause (`documentation/archive/netcode-research/l5-post-hold-silence.md`): NetGameDist's send clock `uInpNext` (`dist+0x5B8`) moves one rate (`dist+0x5A4`, 34 ms) per accepted input. Peer hosted, the send (`sub_825829F0`) clamps it to [now + rate/2, now + 2 rate] and InputCheck (`sub_82583C78`) holds sends back past a window; in server mode (`dist+0x5E0`) both are skipped. After any stall (a PC hitch, an outage) the clock is behind, so the game builds an input on every pass until it has caught up: a burst the relay queues and plays out with catch-up rounds (both games at 2x). While the 64-entry send ring is full the send refuses (-2) before the clock moves, so the builder spins and queues inputs on the game side; once they drain the clock is seconds ahead and the player sends nothing (the relay repeats their last input) until wall time catches up.
- Hook `sub_82583C78(dist, &send_delay, &recv_count)`, after the original, only for the 2-player comm (`dist+0x5E4` clear) in server mode: a clock more than 3 rates behind now is set to now (one input, then the normal pace), more than 3 rates ahead to now + rate (`[versus-pace] send clock ... behind/ahead`); a due send that the send would refuse (ring full, or the next entry not yet handed to the link) reads delay 10, "not ready" (`[versus-pace] send ring full`). "now" comes from the dist's own clock (the function pointer at `0x83D93AEC`).
- Only what this copy sends changes, not the wire format or what the relay hands out, so it is **not Sim**: patched and unpatched copies can share a match. Peer-hosted games are untouched; Team Play is not (`dist+0x5E4` reads clear there too, see 7.2). `NHL_VERSUS_PACE=0` turns it off.
- Test: `tools/e2e/versus_pace_ab.ps1` (otp_match -Versus, stock vs fix, Player2 suspended 0.5 s every 20 s, and a LagSim outage; counts catch-up rounds and Player2's longest Empty run in the relay tick log).
- Result 2026-12-15 (local relay, two copies, 150 s of play each): Player2 stalls 0.5 s every 20 s: 105 catch-up rounds stock, 0 with the fix (each stall logs about 15 inputs skipped). 3 s loss outages every 30 s: 422 stock, 143 with the fix (the inputs built before the outage are still delivered late, about 1 s at 2x per outage). Sync check 0 differed in every run. Not changed: a backlog up to the 62-entry ring after a long outage still plays out with catch-up (G3 in the research note would cap it).

## 7.2 `versus_phase.cpp` - inputs in step with the relay's tick

Players reported (2026-12) that 1v1 modes feel delayed with a good ping. Production relay logs ruled out queues; what was left was the wait at the relay itself.
- Cause: the relay uses one input per player on each 33.33 ms tick, and the 2-player comm sends one every 34 ms. So an input waited 0-33 ms for its tick (17 ms on average), sliding 0.67 ms each time until one missed, and every 1.7 s the relay repeated the previous input (2% of all rounds). F1's ping shows neither.
- Now the send times follow the tick: search for the latest send that still makes it, hold a few ms ahead of that, move earlier on a miss and slowly back later without one, and leave a send out when a late one has left the relay's queue a tick behind. The relay restarts its tick at another phase after a faceoff pause, so a wait that stays 6 ms over the match's best also starts a new search. The rules are in the header of the file.
- `DueInMs()` replaces the 34 ms clock in the `sub_82583C78` hook (`versus_pace.cpp`); `OnSend` runs from the hook on `sub_82583778` (the 2-player send); `OnRound` from the `sub_825831F0` hook (`versus_repeat.cpp`), which knows how many own inputs each round used and which.
- Like the pace fix, it is **not Sim**: only this copy's send times change, so copies with and without it share a match, and each player gets their own gain. Peer-hosted games are untouched, and so are team modes: `dist+0x5E4` reads clear in Team Play too, so the schedule runs only once an input has gone through `sub_82583778` (`Active()`). Without that test it took over Team Play and sent about nine inputs a tick (rig 2026-12-21, fixed before release).
- Log, every 900 rounds: `[versus-phase] N rounds: input used X ms after its send (best Y), missed ticks, sends left out, lead`. With `NHL_VERSUS_PHASE=0` the same line reads `off:`, for comparison.
- Result 2026-12-21 (local relay, two copies, simulated 28/44 ms round trips, 90 s of play each; press to simulated, mean of 22 presses): Player1 73 ms before (two runs: 77, 73), 62 with it; Player2 85 before, 72 with it; repeated inputs 2.2% before, 0.6% with it (0.6% too with 20 ms of jitter each way). Player2 frozen 0.5 s every 10 s: 0 catch-up rounds, Player2 83 ms with the freezes included. The two copies' digests were identical in those 90 s runs. One full match each way, final build, press to simulated, median of about 30 presses: Player1 81 ms off, 60 on; Player2 84 off, 73 on; repeated inputs 2.7% off, 1.5% on (faceoff pauses included). Full matches split for 36-38 s inside a stoppage (puck and presentation state; sync-check 0 differed) and match again at the faceoff, with the schedule on and with `NHL_VERSUS_PHASE=0` alike, so it is older than this change; cause open.
- Not the cause, checked at the same time: the display lag the game adds online from uneven arrivals (`display_lag.cpp`, `[probe] display lag`) stayed at its 8 ms minimum in play, and the client's received-input queue at one record. Nor is peer hosting a way out: with a 38 ms direct round trip one player waited 70 ms and the other 26, since lockstep leaves the whole round trip with whichever copy samples first, so peer hosting is only for players far from the server (`PeerFarMs`).

---

## 7.3 `team_rate.cpp` - full input rate with more than 8 players

- Cause: `sub_83211348` (is an input due?) compares the player count with 8 once per match. Up to 8 it asks the send clock (InputCheck, every 32 ms); above, a 66 ms timer. The relay runs 30 rounds a second either way and repeats the last input of a player who sent none, so every second round was a repeat. An input waited 33 ms on average to be sampled instead of 16.
- Production relay stats 2026-12-22 to 24: 41 matches with 9 or more players had 75 of 150 rounds repeated per 5 s, for everyone and to the end of the match, also once players had left. That was 56% of all team play time.
- The hook clears the choice (byte `+0x21`) right after the original makes it, so the send clock stays in charge, with the pace fix of 7.1. **Not Sim**: only this copy's sends change, so copies with and without it share a match.
- The full rate with 9-11 players is not new: matches that started with 8 or fewer and grew ran that way (5 in the same days), with no more resends than the others.
- Check: the log line `[team-rate]`, and the relay's NETSTATS `inputs received` (about 156 per 5 s, 75 before). Not yet run in a real match started with 9 or more.

---

## 7.4 Team matches: inputs in step with the relay's tick (`team_rate.cpp`)

- Section 7.2's schedule (`versus_phase.cpp`) also times team matches. Their multi comm sends through `sub_825837D0` and reads rounds through `sub_82583288` (hooked in `probe.cpp`), on the same rings of the same dist as the 2-player comm. `OnTeamSend` marks the match as a team one, so the 2-player hooks and these never both feed the schedule. The consumed count comes from how far the parser moved the send offset (`dist+0x428`).
- Off for a copy that joined a match in progress (`observer::On()`), with `NHL_VERSUS_PACE=0` or with `NHL_TEAM_FULL_RATE=0`. **Not Sim**, like 7.1 to 7.3.
- Check without the game: `tools/tests/team_phase/team_phase.py <rinkside-relay.exe> <out dir>` (under a minute): 9 players with the real schedule code against the real relay, pings 20-100 ms, 5 ms jitter each way. Send to use, 2026-12-24: 80.0 ms on the 32 ms clock, 73.7 timed (95th percentile about 16 ms less for clean players); rounds without an input 4.5% before, 1.6% timed (0.2% for clean players).
- In the game's log: `[versus-phase] team, ... rounds: input used X ms after its send`. `NHL_VERSUS_PHASE=0` leaves the 32 ms clock on and logs the same line (`off: team, ...`) to compare with.

---

# 8. `sync_vote.cpp` - sync check with 3 or more players

Background: records of 12 bytes (tag, 3 bytes, state, game time) per player in a 1280-entry ring; only the checker copy (player slot in the byte at `0x83D18BF1`, the host) compares
them and on a difference counts a desync and everyone rewinds; the 5th disconnects everyone. A lagging copy therefore rewound the lobby.
- `sub_831417E0(manager)` (per-frame sync check): returns immediately for an observer (`nhl::observer::On()`), else stores `g_manager` and calls the original.
- `sub_8320E8C0(ring, count, list)` (compare): result 0 not all in, 1 equal, 2..4 differ. With >= 3 players the hook logs `[sync-vote]` (who differs) and forces result 1
  (no rewind; unchanged: with 3 or more players the checker still never rewinds the lobby); with 2 players the game's check stands (logs `[sync-check]`). Counts compared/differed every 100. Every one of these lines ends with the Blaze game id, the input record index and the PC's unix ms, and the out-of-step lines list each player's tag/state/time, so the logs of one match's copies line up even with PC clocks apart (35 s in prod game 7281). `[chat] in a game` logs the game id too.
- `sub_8320ECA0(queue, buffer, size)`: after the original, the checker copy also copies its records into its own input (frame +464, size r29) when >= 3 players,
  so the relay (`online/zamboni/ZamboniDedicated/SyncVote.cs`) has everyone's and can drop whoever disagrees with the others.
- **Sim-adjacent:** it changes whether a rewind happens (state restore), and must be consistent across copies, which it is since all copies decide by player count.

## 8.1 `story_barrier.cpp` - every copy leaves STORYTELLER and PRE_FACEOFF on the same record

Presentation outside the online input queue runs on the game's original clock. The barrier synchronizes readiness and the return to physics;
it does not need to stop the presentation clock. The former default stream-index script clock could stop indefinitely when
no input records were consumed, including in offline modes launched with `NHL_ONLINE=1`. Automatic stream timing is now restricted to the active online queue; unconditional timing is diagnostic opt-in only
(`NHL_DET_SCRIPTCLOCK=1`; see [simulation clocks](../game/simulation-and-netplay.md#32-srcdet_clockcpp-ns-stopwatch-follows-the-sim-tick)).

Problem (3-copy rig, 2026-11-19): STORYTELLER (SITCOM 0xA) and PRE_FACEOFF (1) move on only when `sub_834D52F8` (presentation scripts done) says so,
and that answer is per copy (script completion, animation streaming). The game's own barrier (SYNCHING, 0x10) is only at the faceoff, so copies left
these states up to 40 records apart (STORYTELLER 219/220/222 for a faceoff at 225; PRE_FACEOFF 5792/5833 for 5836) and the sim state (positions,
AD+0xA8, the gameplay seed AD+0xAC) differed in between. A player's input in those records reached different states on different copies.
The barrier runs in Club and Team Play games (`TeamPlayGame()`); Versus and HUT leave these states on each copy's own readiness (from the code, not tested).
- Gates: STORYTELLER (update `sub_83328930`, readiness call returning to `0x833289DC`, bits `0x10000000` In / `0x20000000` Busy) and PRE_FACEOFF
  (update `sub_8330D278`, call returning to `0x8330D298`, bits `0x40000000` / `0x80000000`).
- `sub_834D52F8` hook: calls the original (skip votes, force-advance still run). At a gate's call site: writes this copy's In bit and, while its own
  answer is false, its Busy bit into its own flag word (`*0x83D18BEC + 0x1C0 + 8 * slot`, slot `0x83D18BF1`, only when that entry is valid, as
  `sub_8360D630` does); then checks every valid staged entry (`*0x83D18BE8 + 0x14`, 12 x {u32 flags, u8 valid}):
  In alone is done, In with Busy is watching, Busy alone is a skip (done, no straggler cut), and neither means the slot has not entered.
  Every copy reads the same record, its own entry included, so all decide on the same record.
- A skip is the copy's own. When `sub_834D52F8` says done while the scripts still run (the local skip flag, a pad vote, the ready latch or a
  pause), that copy publishes Busy without In: done, but it does not start the straggler cut, so the others watch theirs to the end. Log
  `[story-barrier] <gate>: skipped here at index A`.
  - 0.31.5 required every player's vote: a `sub_8330C9B0` hook held the native skip predicate false until every slot showed Busy without In,
    deferred its ready-latch (SitcomData+0x24 `0x01000000`) clear, and counted a vote as still watching. The game requests the skip on every
    copy by itself at most stoppages, so the story ended at once ("unanimous skip"), but the PRE_FACEOFF after it then waited out the 30 s
    fallback ("fallback, busy slots 000") at almost every stoppage. Player logs 2026-11-27 (OTP, 9 players): "we are freezing every replay
    for 30-60 seconds"; vxsmoke's 0.31.4 log had 42 gates and no fallback. Reverted to the 0.31.4 rule; the SYNCHING guard below stays.
- Stragglers: once every slot has entered or skipped and at least one shows In without Busy (its presentation ended naturally), the others get 90 records (3 s,
  `NHL_STORY_STRAGGLER=<records>`, `0` = wait for all) and then the gate opens on every copy (log `(first ready at A, busy slots M cut)`). Waiting
  for the slowest copy froze the faster copies on the presentation's last frame and then jumped to the faceoff (player report 2026-11-20: "replays
  / cutscenes before a faceoff freeze and end abruptly"; prod logs 2026-11-10..20: STORYTELLER waits over 5 s in 15 of 97 visits, up to 23.5 s;
  PRE_FACEOFF up to 7.5 s). The record is taken from the staged flags, so it is the same on every copy.
- Fallbacks: 900 records (30 s) after the first record where every slot showed In; 1800 A ticks of SITCOM age if a slot never shows In.
- Bits are cleared at the states' exits (`sub_83315EB8`, `sub_8330D460`, table `0x83AA5B20` +8) and whenever `sub_834D52F8` runs in another state.
- Match start: `StoryBarrierMatchStart` (called from the netcode StartMatch hook `sub_8313E798` in `observer.cpp`, every copy) clears both gates' records and the sub-state hold. A match ends inside a gated state (the end-of-game story is STORYTELLER; quits and aborts too) without the exit running, and the next pre-game story is STORYTELLER again, so before this the last visit's `all_in_at` / `first_ready_at` carried over (prod log 2026-11-23: 6v6 pre-game STORYTELLER `all in at 21754`, the 3v3 game's end story). Only copies that had played an earlier match carried them, so their straggler cut and fallbacks fired on other records than fresh copies': copies left the pre-game story apart (60 s waits, a match lost 14 s after the opening faceoff) until everyone restarted.
- Sub-state hold (`sub_82E268C0`, the latch that applies the requested sub-state game+0x30 to game+0x2C at each A tick's start): a script end writes
  the resume request (game+0x30 = game+0x38, `0x834D288C`) on its own copy's timing, so in PRE_FACEOFF one copy started physics a few records early
  (rig: ready on 5988/5997/6000, gate open at 6003). While SITCOM is in a gated state, a change away from sub-state 2 other than the pause (3) is held
  (the request stays in +0x30); the latch applies it on the first A tick after the gated states are left, the same tick on every copy. Logs
  `[story-barrier] sub-state 2 -> 1 held in <gate> at index A` and `held sub-state released at index B`.
- Spare bits: no constant passed to the flag functions `0x8360D068`-`0x8360EFA0` uses `0x10000000`-`0x80000000` (census of constant call sites; a few
  sites pass computed masks). The rig shows they arrive on every copy (`[story-barrier] <gate>: local ready at index A, all in at B, all ready at index C`).
- Switch: on in online team games (`nhl::online::TeamPlayGame()`); `NHL_STORY_BARRIER=0` off, `=1` forces on. A spectator publishes nothing.
- Waiting list (UI only): each gated readiness call reports the slots still watching or not entered to `nhl::waiting` (`online/client/match/waiting_players.h`, the "WAITING TO SKIP" gamertags at the bottom of the screen), and the `sub_8360DAD8` hook reports the slots without 0x4 at the pause flow's all-resumed test (return `0x829EF200`, "WAITING TO RESUME"). Neither changes an answer.
- **Sim:** every copy in a match must run it (a release).
- Rig: `tools\e2e\three_humans.ps1 -Format 3 -PlaySeconds 300` spans the period-end stoppage; all three `digest_p1_p*.txt` must be identical.
- Playable demo: `tools\e2e\prefaceoff_demo.ps1 [-Old] [-Minutes 30]` runs that rig into a 3 on 3 match, then gives Player1 the real controller (bigger window) while Players 2 and 3 stay idle. Player1's A press ends only Player1's presentation; Players 2 and 3 watch theirs to the end. `-Old` (`NHL_STORY_STRAGGLER=0`) disables the natural-completion straggler cutoff.

---

# 9. `version_refusal.cpp` - "client version out of sync" text

Blaze refuses a new game with `GAMEMANAGER_ERR_GAME_PROTOCOL_VERSION_MISMATCH` (`0x000A0004`) when a slot is draining (blue/green deploy,
`online/blazeserver/Slots.cs RefuseNewGame`), the game is outdated, or protocol versions differ. The game only shows generic failure text
(`OSDK_A_R30`, `OSDK_QM_NO_OPPS`, `OSDK_GAME_UNAVAILABLE`). Front end only.
- Callbacks noting the error (`NoteError`): `sub_82EB9208` (reset dedicated server, the only path observed in a run), `sub_82E651C8` / `sub_82E64230` (create game),
  `sub_82E63B88` (matchmaking), `sub_82E78330` (join, error in r6). Sets `g_refused_at` for 10 s.
- `sub_826F3830` (`ION_Localization.LocalizeString`): if a refusal is recent and the key is one of the generic ones, it swaps to key `RS_VERSION_OUT_OF_SYNC` (text added by
  `tools/content/spectate_texts.py`); `sub_826EF6F8` returns that key while swapping, and `sub_826EAF48` substitutes the English text if the localizer found nothing.

---

# 10. `tunnel_reuse.cpp` - dedicated game after a peer game

Production bug 2026-11-08: after any peer-hosted game (Play a Friend, Versus, HUT) in a session, every later Team Play / EASHL game failed ("connection lost" after 10 s)
until restart. Cause (from the code comment): `sub_82503C18(adapter)` keeps DirtySDK's ProtoTunnel at `u32[u32[adapter+10152]+184]`; once created it is reused for every later
game and the relay port becomes a virtual port inside it, which the relay does not speak. Hook: if a tunnel exists but `sub_82503810` says the new game wants none, hide it
(`net+184 = 0`, `conn+180 = 0`) during the setup; afterwards `net+184` is put back only if the setup left it 0 (`conn+180` is not restored). Network setup; not simulation.

---

# 11. `c1.h` / `c1_capture.cpp` - faceoff checkpoints (C1)

Concept: at every faceoff restore, a player's copy takes the checkpoint it is about to load (milestone archive plus the state around it). Used for spectators
joining at a faceoff ([spectating.md](spectating.md), `documentation/online/spectating-live-join.md`) and, since 0.25 (prod 2026-11-11), for **faceoff agreement**.
- Data: `nhl::c1::Checkpoint` (x, r, take_tick, ordinal, seq_x, skip_counter, staged inputs, archive, sitcom, line bytes, fight machine, sync counters, controllers).
  `Serialize`/`Parse`: magic `"RSC1"`, version 2, little-endian fields in struct order (archive and controllers count-prefixed; archive max `kArchiveCapacity = 0x55F0`, controllers max 64).
- Hooks: `sub_8331E8A8` (FACEOFF enter, X's A tick): logs lineups at a match's first faceoff, captures X (`probe::StreamIndex()`), staged inputs and sequence byte;
  `sub_8341C8C8(mgr, archive)` when called from `0x834264AC` (the restore in `sub_83426430`): builds the checkpoint, then (relay game: `observer::RelayPort()` nonzero) either
  sends it (`SendToRelay`, `"RSC1 1\n"`, own thread, never retried) or, with agreement on (default), `AgreeWithRelay` (`"RSC1 2\n"`, waits up to `kAgreeWaitMs = 1500` ms on the sim thread
  for `"C1 <len>\n"` + the relay's decided checkpoint for that faceoff, or `"SAME\n"` when that is ours already; used only when its ordinal and take tick match and its X is within `kAgreeMaxApart = 1800` records of ours, issue #368).
  `StartPreConnect` starts a nonblocking TCP connection at FACEOFF enter (issue #367).
  At restore, the simulation thread gives that handshake up to half the budget.
  A missing or stalled connection or an early disconnect allows one fresh attempt.
  Both attempts, writes, header and body reads share the same 1,500 ms deadline.
  A complete matching reply can replace the archive and take tick. Keep the local
  checkpoint on timeout, an incomplete reply or an older relay's `OK`.
  A long wait after the story barrier opens can be a checkpoint delay. Compare
  `[c1] captured` and `[c1] checkpoint` for the same X on both copies before
  changing skip rules. Socket send and receive timeouts alone leave the handshake
  unbounded and restart the timer on every partial read.
  `NHL_C1_DIR` also writes a file. `OnSkipCheck` (called from `online/client/netplay/det_clock.cpp` hooking `sub_828A0360`) records each frame's skip counter and staged inputs.
- Spectators never capture (`nhl::observer::On()`). Capture only runs when `NHL_C1_DIR` is set or a relay port exists.
- **Sim:** changing the archive at the restore is a state change; it is done identically for every copy because every rebuilt copy loads the first one received by the relay for the matching faceoff ordinal.
- Relay players (not observers) also emit `[faceoff-state]` diagnostics. Immediately after agreement, `kind=archive` records the hash and take tick of the archive actually left for the restore, with `source=own|first`. The `sub_833DEAE0` phase-1 wrapper reads AD at `0x83C87508` before the original and, after it returns, logs once per probe stream index: `kind=hash` is FNV-1a over the 64 trajectory bytes at body+0x30 for the puck and each valid object in `0x83C1D318`; `kind=team` lists the seven TS[t]+0x1A8 on-ice entries with object index (or guest address), x/z float and raw bits, and player+0x1F8/+0x1FC as raw slot fields. The current human controller for a slot is not inferred; compare those raw words. All lines use `[faceoff-state]` and include `R` (the stream index), while the archive line also includes `X`.
- Log formats (one hash, one line per team, and one archive line per faceoff):
  - `[faceoff-state] kind=archive X=<x> R=<r> hash=<16 hex> take_tick=<tick> source=<own|first>`
  - `[faceoff-state] kind=hash R=<r> fnv1a=<16 hex> trajectories=<count> skipped=<count>`
  - `[faceoff-state] kind=team R=<r> team=<0|1> entries=<position>:obj=<index>|addr=<address>,x=<float>/<raw32>,z=<float>/<raw32>,slot=<raw1f8>/<raw1fc>;...`
  - `[faceoff-state] kind=scale R=<r> set from height: <team>:<obj> <was>-><now> ...` (only when a scale changed)
- Height scale (prod game 5119, 2026-11-27): the placement (`sub_833CFFF8` -> `sub_833CFBE0` -> `sub_8358C840`, a snap, no
  interpolation) pushes a skater out from the dot by his height scale `float[u32[player+0xB0]+0x1C]` (`sub_8330BB80`:
  inches clamped 67-81, table at 0x83AA5FFC, x 1/73). The C1 archive does not hold it, and presentation events
  (`sub_83482830`, `sub_8351A7D0`) and the faceoff draw (`sub_833DF850`, the centers) rewrite it, so copies that left the
  opening STORYTELLER at different records placed three wingers x1.0411 / x1.0273 (76/73, 75/73) out on one copy and on
  the spot on the other, from byte-identical archives. Online (players and spectators), the phase-1 wrapper first sets every on-ice skater's (not
  goalie's) scale from his height (his vtable +92, then `sub_8330BB80`, then `sub_8332DCD0` on player+80 as the game's
  writers do) on every copy (`NHL_FACEOFF_SCALE=0` off). E2E: `tools/e2e/faceoff_scale_e2e.ps1` (`NHL_TEST_FACEOFF_SCALE`
  skews one copy).
- Height agreement (prod games 6245 and 6247, 2026-12-05): copies can disagree on a human's height (which copies did
  followed whether the process had played earlier matches; a restart moved a copy to the other side), so the team-0 RD
  stood one height step apart on 2 of 10 copies and they were out of step from the first sync record. Each checkpoint now
  also carries every skater's scale from his height (`Checkpoint::scales`, after the controllers behind the tag `HGT1`;
  an older relay or game ignores it) and logs them (`[faceoff-state] kind=height X=<x> scales from height: <object>:<scale> ...`).
  The relay's first checkpoint's scales replace the copy's own in the placement (`[c1] checkpoint X <x>: our height scales
  differed from the first copy's, using its: <object>:<own>-><first>`), so every copy places from the same scales. Which
  per-process state gives a copy another height is not known yet; the `kind=height` lines show it. E2E runs 5-6 of
  `tools/e2e/faceoff_scale_e2e.ps1` (`NHL_TEST_FACEOFF_HEIGHT` skews one copy's height).
- The faceoff hook only reads guest state for these lines; its once-per-stream-index guard is host diagnostic state. Invalid/unmapped pointers are skipped or marked `invalid`.
- Server side: `online/zamboni/ZamboniDedicated` ObserverStream (`SNAP`) and `CheckpointCompare` (not in this doc's scope; see [../servers/zamboni.md](../servers/zamboni.md)).

---

# 12. Probe, digest, desync trace (netcode diagnostics)

## 12.1 `probe.h` / `probe.cpp` (`NHL_PROBE=1`)
Phase 0B (documentation/archive/netcode-plan-detail.md section 8). Off: every hook is one load and a branch (except `sub_83438728` always calls `nhl::det::SimRngBeforeATick()` for the AiModule0 tick, and `sub_8313A8B8` always counts the stream index).
- L1b press-to-effect (scripted pad `shared/diagnostics/dev_pad.cpp`): stages sampled (`OnPadSampled`), consumed (`sub_8360E5B0` applies a pad with a new button), recorded (`sub_83371880` ReplayModule update), presented (`OnPresent`, VdSwap). Only presses in play count (`g_in_play`).
- R3 sim CPU: `sub_83438728` (`Module::Update`) timed per module vtable (`kAiModule0/1`, `kPhysicsModule` = A tick; `kPresentationModule`, `kReplayModule` = B tick); `SimPass` (called from `online/client/netplay/sim_sync_jobs.cpp`, wraps `sub_828ADFD8`); `OnSimFrame` (from `online/client/netplay/det_clock.cpp`).
- D2 digest: `EndATick` calls `Digest()` after each A tick.
- Stream index: `sub_8313A8B8` (OCUQ pop) increments `g_index` when the head record's frame count byte is 1; `sub_8360E098` (StartMatch installs the OCUQ) finishes any open match and zeroes it. `StreamIndex()` is counted with the probe off too (C1 uses it); `SetStreamIndex` is for a spectator joining at a faceoff.
- Match end: 15 s after the last A tick, `FinishMatch` logs a summary and POSTs JSON to `/api/netstats` via `nhl::account::PostNetstats` (keys `l1b_*`, `r3_*`, `digest_*`; the server keeps only keys in `online/matchserver/telemetry.py NETSTAT_FIELDS`).
- Also declares `nhl::dev::BenchSeedBeforeATick` / `BenchATicks` (`shared/diagnostics/dev_bench_seed.cpp`).

## 12.2 `probe_digest.cpp`
`nhl::probe::Digest(base, stream_index, frame, a_ms, live)` writes one CSV row per A tick to `probe_digest_<pid>.csv` (flush every 30). Columns: `index,sub,frame,all,puck,home,away,goalies,state,ad_a8,ad_ac,ad_1aa,ad_1ac,ad_1b0,ad_1b4,stats,a_us,live`. Hashes are FNV-1a 64 over pointer-free guest bytes:
puck (tPuck `*0x83C1D274` body position +0x30 and velocity +0x50, plus its blackboard block +0xB0 +0x10/+0x20), home skaters (objects 0-17 of `0x83C1D318`), away (20-37), goalies (18, 19, 38, 39), state (game state block `0x83C87508` fields +0xA8/+0xAC/+0x1AA/+0x1AC/+0x1B0/+0x1B4 plus the per-team stats `*0x83C1D120`, 2 x 0x754 bytes, excluding the heap pointer at +0x74C).
`a_us` and `live` are not state (the compare tool skips them). `TakeDigestSummary` returns tick count and chain hash and writes `# match end` . Compared across runs by `tools/analysis/bench_pair.py` / `digest_compare` (see [../tools/python-tools.md](../tools/python-tools.md)). The tPuck block and AD fields are argued from accessors, not proven over every writer (file comment).

## 12.3 `desync_trace.cpp`
Team Play only (`TeamPlayGame()`). Each copy keeps the bytes behind every sync record.
- `sub_835443F8` (computes the sync value, only for sync records): after the original, snapshots the puck and 40 objects' trajectory bodies (`trajectory::CopyBody`, 256 bytes each, zero padded) into `pending`.
- `sub_8320EDB0(queue, record)`: when `record` (tag, flag, state, game time) matches the pending snapshot's state, appends the record. Also calls `nhl::observer::NoteOwnSync` (observer self check).
- Recording stops when the trace is full (`kMaxRecords` 2700, ~15 min of play at ~1.3 KB a record, or `kMaxTrace` 3500 KiB; 1500 ran out in a long 6v6 third period). Upload (on a detached thread) when the game time goes back or 15 s (`kIdleUploadMs`) pass with no record, checked on each record and every 2 s by the `Watch` thread; `nhl::account::UploadDesyncTrace` POSTs to the match server `/api/desync`. Fewer than 20 records (`kMinRecords`) are dropped.
- Format (little-endian): `"NHLDSY1\0"`, u32 version (2; 1 before 0.33.4), u32 objects 41, u32 bytes per object 256, u64 unix ms of first record, u32 records, version 2: u32 identity size + the identity block, then per record: u32 game time, u32 state, u8 tag, u8 camera-gate counts (`CamGateTakeCounts()`, `online/client/netplay/sim_camera_gate.cpp`; 0 before 0.23.5), i16 short (`0x83C876B4`), version 2: u32 input record index (`nhl::probe::StreamIndex()`), u32 body address x 41, u32 encoded size, encoded bodies (XOR with the previous record, runs of `{u16 zeros, u16 literals, literals}`). Analysis: `tools/analysis/desync_compare.py`.
- Identity block (version 2), taken once a trace in the `sub_835443F8` hook (the first record, or the second after a new match was seen): u64 Blaze game id (`nhl::chat::GameId()`), u16 relay port, u8 slot (`u8[0x83D18BF1]`), u8 flags (bit 0 team data read), u32 trace record it precedes, u32 input record index, u8 length + the release (`NHL_RINKSIDE_VERSION`), u32 40 + each object's height scale from his own height getter (`nhl::c1::SkaterHeightScale`; 0 for a goalie or none), u32 38520 + both teams' match team data (`u32[0x83C1D610] + 38520 x team`), encoded like the bodies. About 10 KB. The same game id, slot, record index, clock and team data hashes go to the log as `[match-identity]`, and each team's 20 players by name as `[match-roster] game id <id> slot <n> team <t>: <i>:<FIRST> <LAST>` (a `*` on a created player: a human's own; player records from +532, 624 bytes each, first name +24, last name +49, +88 u16 1 and +96 u16 2017 on a created player). `otp_match.ps1` fails a Team Play run whose copies logged different rosters. Why: prod game 7754 had copies with different players behind the same objects and only one player's log came in; every copy uploads a trace, so the next such match shows who differed without anyone sending logs. Team data words that differ on copies of an in-step match (rig 2026-12-14): +1228 (0xEA60 on the local human's team), +38032 (0x87B8 on the session host), +38508 (a heap pointer); `desync_compare.py` shows but does not count them.
- Sync value: puck x+y+z float bits plus floor(x)+floor(z) of the 40 objects at `0x83C1D318` plus the short; recorded every 10 frames of play (`sub_83210970` -> `sub_83557E38` -> `sub_835443F8`).
- Runs in the sim thread; it copies ~10 KB per sync record. Not simulation-changing.

## 12.4 `trajectory_body.h`
Layout of the object body at `object+0x20`: `CSkelTrajectory` (vtable `0x822974A0`, 0xD0 bytes) for players and referee, `CPuckTrajectory` (vtable `0x8229746C`, 0xE0 bytes).
Offsets: +0x30 position, +0x40 previous position, +0x50 velocity, +0x80/+0x84 heading, +0x88 velocity heading, +0x90 horizontal speed, +0x94 object index; pointers only at +0x00, +0x10, +0xC0.
`BodySize(vtable)` returns 0 for other types; `CopyBody` copies a body and zero-pads (never heap bytes beyond it).

## 12.5 `import_trace.h` and `import_trace.gen.cpp`
`import_trace.gen.cpp` is generated by `tools/codegen/gen_import_trace.py` (237 imports, `NHL_IT(name, id)` lines, `kCount = 237`): each is a `REX_HOOK_RAW(__imp__name)` calling
`nhl::import_trace::Call`, which chains to the SDK and, with `NHL_IMPORT_TRACE=1`, logs the first `NHL_IMPORT_TRACE_FIRST` (default 4) calls per import as `[imports] #n name(r3..r8) -> r3 lr`.
Do not edit the generated file. The generator takes every non-`sub_` import from `generated/default/nhllegacy_init.cpp` and skips any import already overridden (`REX_*(__imp__X)` or `NHL_TRACE_IMPORT`/`NHL_SOCKET_IMPORT`) under `offline/`, `online/client/` and `shared/`, `shared/renderer/`, `shared/gpu/`, `tools/replay/`; rerun it after adding an import override. Compiled only with `-DNHLLEGACY_IMPORT_TRACE=ON`.

---

# 13. Flows, from lobby to match end

These are the flows as the code in this area handles them. Server sides are in [../servers/blaze.md](../servers/blaze.md) and [../servers/zamboni.md](../servers/zamboni.md).

## 13.1 Common sign-in and connection
1. Launcher sets `NHL_ONLINE*` env vars, `NHL_PROFILE_ID`, `NHL_ONLINE_TICKET` (`launcher/app/src/app.rs`).
2. `Cfg()` joins the tunnel (HELLO/WELCOME), gets a 10.66.x.y address, advertises it in XNADDR.
3. Game connects to "gos-core" (our server) via `XamCreateEnumeratorHandle` + `XNetDnsLookup`; sign-in task `sub_82E6DF78` (country wait fixed); roster check `sub_831E74F8` when a mode needs it.
4. Network pump `sub_82E972E8` (online/client/social/chat_hooks.cpp) reports in-game status (`SetInGame`) and feeds `UpdateMatchRules` each pump.

## 13.2 Online Versus (mode 1) and HUT online (mode 6): peer hosted
- Lobby: EASHL > Lobby or Versus lobby (documentation/online/community-lobby.md): Create Session -> Blaze `createGame` (peer to peer) with `OSDK_roomId`, `OSDK_categoryId`, `OSDK_gameMode`, `OSDK_rosterVersion`; join -> `joinGame`.
- Roster: `sub_831E74F8` checks the shared live roster or the selected Play vs Friend save (section 1.6).
- Traffic: DirtySock UDP between peers through the game tunnel (kind 4 DATA); `SendDatagram` redirects server-addressed packets to the peer; encrypted ProtoTunnel stream is opaque to the server.
- Lockstep: 2-player comm; a late input freezes both (unless the repeat is on, the default, and the game is relay hosted, `dist+0x5E0` != 0).
- Desync: the game's own check with a rewind at a forced faceoff (2 players: `sync_vote.cpp` leaves it alone). `tunnel_reuse.cpp` protects later dedicated games from the tunnel this leaves behind.
- HUT specifics: section 1.8. Match end: no special client hook beyond the probe and `SetInGame(false)`; the player's own roster returns at the main menu (1.6).

## 13.3 Online Team Play (mode 3) and EASHL Drop-In / Club (mode 3 + ClubRules / mode 5): dedicated relay
- Lobby: Create Game Session (`session_settings.cpp`: Club Rules on by default, Ejections, Skaters); Blaze `resetDedicatedServer` starts a dedicated game (`online/zamboni/ZamboniDedicated`). Game addresses on ports 17500-17999 are the server's and are not redirected.
- Attributes: `UpdateMatchRules` derives `EashlRules`, `EashlFights`, `ThreeOnThree`, lobby Club Rules, and forces the game's Club Rules bytes (`SetOwnClubRules`).
- Loading (lobby sessions): `lobby_positions.cpp` places each human by their pick when Club Rules is off; the native EASHL lobby exchange (Club Rules on, bytes 0/1) places them when on.
- First faceoff: `LogLineup`; C1 capture + agreement with the relay (`c1_capture.cpp`).
- Play: multi comm with relay CombinedInputs; EASHL majors without misconducts (`sub_83481650`), fights need both Y (`fight_rules.cpp`), 3 on 3 strength (`shared/gameplay/overtime.cpp`) and outdoor rink (`three_on_three.cpp`).
- Sync: every 10 frames a sync record; with 3+ players no lobby rewind and the relay's SyncVote drops the outlier (`sync_vote.cpp`); the desync trace uploads bodies at match end (`desync_trace.cpp`); probe digest if `NHL_PROBE=1`.
- Match end: `probe` FinishMatch (15 s idle), desync upload (15 s idle), `SetInGame(false)`.
- Failure text: protocol mismatch / draining slot shows "Client version and server version out of sync" (`version_refusal.cpp`).

## 13.4 Invite flows
Play a Friend co-op (both friends against the CPU): section 5.1.
Friends list (kind 5/6), `XamShowFriendsUI` picker or `Invite to Game` from a room, invite (kinds 7/8/9), accept -> `XN_LIVE_INVITE_ACCEPTED` -> the game's own join (`sub_830D74C0` hands it the inviter's `XSESSION_INFO`).
Spectating reuses this with `AcceptGameInvite`.

## 13.5 Known unknowns
- The meaning of most guest function names beyond what comments establish is (unknown); this document only repeats comment-given roles.
- The `observer::OnGame` attribute behaviour and `RelayPort()` source are in `observer*.cpp` (not read for this doc).
- `shared/diagnostics/import_trace.gen.cpp` below the first 70 lines was not read; it is a generated list (237 `NHL_IT` lines).
- How `nhl::account::PostNetstats`/`UploadDesyncTrace` authenticate is in `online/client/profile/account.cpp` (not in this scope).

Faceoff archive agreement is keyed by the existing C1 faceoff ordinal, checked by the client before loading the first archive.
The ordinal (SitcomData+0x44) starts over every period, so the client also requires the relay's X within 1800
records (60 s) of its own, and the relay replaces a stored checkpoint whose X is further away. Keyed by the ordinal alone
(0.31.5, 0.31.6), the first faceoff after each intermission loaded the 1st period's opening checkpoint on every copy:
period, score and clock back to the start (player report and log, 2026-11-27: "period and score resetting after every
intermission"; `[c1] ... ordinal 1 take tick 297462 ... loading the first copy's` with take tick 0).
It does not require equal local queue-removal counts X: long presentation waits can
leave those counts different even at the same faceoff record. The stock restore
still executes; only its agreed archive and take tick can be replaced. See the
November 26 local verification in `desync-investigation-2026-11-25.md`.

The native skip predicate also clears SitcomData+0x24 bit 0x01000000 at
0x8330CAD0..0x8330CAD4. 0.31.5's unanimous-skip hook deferred that clear until every
vote had arrived; it was removed (section 8.1), and the predicate runs unhooked.
