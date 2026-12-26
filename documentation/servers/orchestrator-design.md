# RinkSide game orchestration in Rust: design

Status: design for approval. No code yet. Plan references (2.2, 7.6, Phase 3...) are to
`documentation/archive/netcode-plan-detail.md`.

## 1. Summary

A Rust **node agent**, `rinkside-node`, runs on each game host. It starts, stops and
supervises match server instances: relays now, referees (M3) and the spectator relay (M4)
later. Blaze stays the only matchmaker and placement authority.

| Question | Decision |
|---|---|
| Blaze link, M1 | **Drop-in ZProtocol v3.** Blaze is unchanged. Contract A. |
| Blaze link, M2 on | A new authenticated link that the **node dials out to Blaze**, behind a Blaze switch (`ProviderLink`, default `ZProtocol`). Contract C. |
| Process model | **One relay process per match**, a child of the node, talking JSON lines on stdin/stdout (contract B). The H2H forwarder (Relayed topology) runs as a thread inside the node. |
| Rust layout | One new crate, `online/rust/crates/node`, in the existing workspace. M1 needs only `serde` and `serde_json`, both already workspace dependencies. |
| Deployment | Windows dev: run the exe. Linux x64/ARM64: a systemd unit (the way production runs today), or Docker Compose with host networking on regional hosts (plan 7.4). |
| Control channel security | M1 binds only to loopback or private addresses, plus a source allowlist. Public hosts wait for M2, which has no inbound control port. |
| Observability | JSON lines on stdout. Each line carries `game_id` and `uuid`. The event set is in section 7, `port_alert` included. |
| Placement by worst-player RTT | Stays in Blaze. No central Rust service is planned (section 9). |

Why M1 cannot go to production: plan 7.6 says "the heartbeat ships before any relay runs
outside the Blaze process". ZProtocol has no heartbeat, no PlayStarted and no abnormal-end
event. So M1 is for rigs and LANs. M2 is the first production release.

## 2. What exists today (verified in code)

- **Provider** (`online/zamboni/ZamboniGameServerProvider`). A TCP listener on `ZProtocolPort` (3737) bound to `IPAddress.Any`, with a source-IP allowlist (`MatchmakingServers`). It handles one request per connection, then closes. Ports come from a FIFO queue over `[PortRangeStart, PortRangeEnd)`, default 17600-17699, which is 100 ports. Dedicated topology creates an in-process `Dedicated(30 tps, MaxPlayers, port, standalone:false)`. Any other topology creates an `H2HRelay`, which forwards UDP between the first two senders. Destroy and ResetAll stop instances and return their ports. PlayerJoining calls `Dedicated.AddJoiningPlayer(slot, ip)`. PlayerLeaving goes back to Blaze at `<reserve source IP>:MatchMakerZProtocolPort` (3939).
- **In-process mode.** With `StartLocalGameServerProvider: true`, Blaze constructs `GameServerProvider` in its own process. Only then does the static `GameServerProvider.PlayStarted` event reach Blaze (`Program.cs`), and only then does `ServerGame.PlayedSeconds` time forfeits from the puck drop. Otherwise it falls back to IN_GAME minus 45 s.
- **Production** (`tools/deploy/setup.sh`). This is **systemd, not Docker**. `nhl-blaze` runs with `StartLocalGameServerProvider: true` on one ARM64 or x64 VM. Port 3737 is dropped on every interface except lo, and UDP 17600:17700 is open. There are no Dockerfile or compose files in the repo. Docker appears only in plan 7.4, for future regional hosts.
- **Blaze addressing** (`GameServerCommunicator.cs`). Reserve goes to the configured provider address. **Destroy and PlayerJoining go to the instance's reported `Host`** (its player-facing address) on the provider's `ZProtocolPort`. `ControlIp` maps that address to 127.0.0.1 only when `StartLocalGameServerProvider` is on. So an out-of-process provider must accept control traffic on the same address players use. That is the main reason M2 addresses nodes by identity rather than by IP.
- **Relay program** (`ZamboniDedicated/Program.cs`). Takes positional args `tps maxClients port logLevel standalone`. It has no control channel, and with `standalone=true` it admits anyone. `Dedicated` stops itself when the last player leaves, or after 324000 empty ticks (3 h). It binds its UDP port in the constructor, honours `NHL_DEDICATED_BIND`, and logs to the console and to `logs/server-<date>.log` in the working directory.
- **Rust services** (`online/rust`). Resolver 2, edition 2021, Rust 1.92. See the [crate list](../../online/rust/README.md).

## 3. Decisions and reasons

### 3.1 Blaze link

| | ZProtocol v3 drop-in | New link |
|---|---|---|
| Blaze change | None | A link listener and client behind a switch (contract C) |
| Wire complexity | One JSON object per line, one request per TCP connection (contract A) | Same framing, persistent, with a MAC per frame |
| Versioning | `Version` is a computed getter, so the receiver always reads 3 (verified: a frame with `"Version":9` deserialises as 3). The version check is dead code. | `v` in the handshake; unknown message types are ignored |
| Auth | Source IP only | Per-node key, HMAC-SHA256 challenge and per-frame MAC |
| Heartbeat, abnormal end, PlayStarted, capacity, drain | Not expressible. The ZProtocol repo is a pinned dependency. | First-class |
| Addressing | By instance IP (above) | By node id |

M1 ships drop-in. It changes no Blaze code, so the in-process path and production cannot
regress. M2 needs the new link regardless (plan 7.6), and the Rust ZProtocol codec stays as
a small compatibility mode.

### 3.2 Process model: one process per match

- **Crash isolation.** One bad match kills one process. Plan 7.6 needs a per-instance abnormal-end event, and a process exit code gives it for free.
- **Drain deploys for free.** `relay.command` points at a `current` symlink or directory. Running children keep the old build, and new matches start the new one. Only a node upgrade needs a drain.
- **M3 reuses it.** Per-instance directories, core pinning (`taskset`) and the watchdog all work on processes. The referee is a separate exe anyway.
- **Cost.** One .NET process per match is an estimated 30-60 MB RSS (unverified; the M1 rig measures it). 100 matches at 6 GB fit a regional host, but not the 1 GB central VM. The central VM keeps the in-process provider, which is the default.
- **Rejected: one relay host per node** (many `Dedicated` instances in one C# process). It saves memory, but one crash ends every match, and it needs a second protocol inside the host.
- The C# in-process provider is untouched. `DedicatedInstance` still calls `new Dedicated(...)`, and the new managed mode is only a different `Program.Main` path.

### 3.3 Rust layout

New crate `online/rust/crates/node` (package and binary `rinkside-node`), added to
`members`. It uses `version`, `edition` (2021) and `rust-version` (1.92) from the workspace.
It does not depend on `rinkside-core`, which is client code.

```
crates/node/src/main.rs        args, config load, start listener (+ link in M2)
crates/node/src/config.rs      config struct, defaults, validation (bind rule, ranges)
crates/node/src/zprotocol.rs   contract A codec: Id-first writer, <=64 KiB line reader
crates/node/src/node.rs        state: port FIFO, instances, alert hysteresis, command handling
crates/node/src/relay.rs       spawn/stop/kill a relay per contract B, stdout/stderr readers
crates/node/src/h2h.rs         Relayed topology: UDP forward between first two senders
crates/node/src/log.rs         JSON-line events (section 7)
crates/node/src/bin/fake-relay.rs  test double speaking contract B (FAKE_RELAY env picks crash/bindfail/hang)
crates/node/tests/control.rs   end-to-end over real TCP with fake-relay
```

| Dependency | Milestone | Why |
|---|---|---|
| serde, serde_json (workspace) | M1 | Config, contract A and contract B are JSON |
| std threads, `std::process`, `std::net` | M1 | Low request rate and at most a few hundred children. No async runtime. |
| hmac 0.12 (new; sha2 is already in the workspace) | M2 | Link authentication. Security code is not hand-rolled. |
| ureq (workspace) | M2 | Tick-log upload to the match server |

Not used: tokio, because threads suffice at this scale (revisit above about 1000 instances
per node); a TOML or YAML crate, because the config is JSON; uuid, because UUIDs are opaque,
validated, lowercased strings; chrono, because logs carry `ts_ms`; libc, because pinning uses
`taskset`.

`cargo build --workspace` and `cargo test --workspace` must keep passing, Tauri crates
included. Linux images build with `cargo build --release -p rinkside-node --locked`, so
WebKitGTK is not needed.

### 3.4 Children never outlive the node

A relay treats **stdin EOF as stop** (contract B). If the node dies by any means (SIGKILL,
crash, container stop), the kernel closes the pipes and every child exits within 2 s. So
there are no PID files and no orphan sweep. systemd `KillMode=control-group` and Docker's
stop provide a second line of defence.

## 4. Contract A: ZProtocol v3 (Blaze to node, M1)

**Transport.** TCP. The node listens on `control.bind`:`control.port` (default
127.0.0.1:3737). Each connection carries exactly one command frame, then at most one
response frame, then closes. The reverse direction (node to Blaze, PlayerLeaving) works the
same way: the node connects to `<source IP of the Reserve connection>:MatchMakerZProtocolPort`.

**Framing.** One UTF-8 JSON object, then a single `0x0A`. There is no length prefix and no
`\r`. The node rejects a line over 64 KiB, and a connection idle for 5 s, by closing it.

**Encoding** (System.Text.Json defaults, verified with the real serializer):
- Property names are PascalCase and case-sensitive.
- The discriminator `Id` **must be the first property**. .NET 8 throws `NotSupportedException` otherwise.
- Derived-type properties come next in declaration order, then the base properties (`Version`, then `Status` on responses).
- Enums are numbers. `byte`, `ushort`, `int` and `ulong` are JSON numbers.
- GUIDs are 36-character hyphenated strings. Upper or lower case is accepted on read; the 32-character form is rejected. The node lowercases them.
- Unknown properties are ignored on read.
- `Version` is always written as 3. The node rejects a frame whose `Version` is present and not 3.

| Id | Command (direction) | Fields, in order | Node behaviour | Response |
|---|---|---|---|---|
| 1 | ReserveInstance (B→N) | `Request`: {`GameId` u64, `Guid` uuid, `Topology` 0/1/2, `GameProtocolVersion` string, `MaxPlayers` int 1-12, `MatchMakerZProtocolPort` u16} | Takes a port and starts the instance. Topology 2 starts a relay process and waits up to 5 s for `ready`. 0 or 1 starts an H2H thread (parity). Any other value is an error. | Reserve(2) Ok with `GameInstanceInfo` {`Host`, `Port`}; Generic NoCapacity(3) if no port is free; Generic Error(2) on start failure or a duplicate Guid |
| 2 | DestroyInstance (B→N) | `Guid` | Stops it (contract B shutdown). The port is freed once the process has exited. | Generic Ok, or Error if the Guid is unknown |
| 3 | ResetAllInstances (B→N) | `GameProtocolVersions` string[] | Stops every instance whose protocol is in the list | Generic Ok |
| 4 | PlayerJoining (B→N) | `IpAddress` string, `Slot` u8, `Guid` | Relay: `join` on stdin, then waits up to 2 s for `join_result`. H2H: Ok if fewer than two endpoints are seen (parity). | Generic Ok or Error |
| 5 | PlayerLeaving (N→B) | `Slot` u8, `Guid` | Sent when the relay emits `player_leaving`. 5 s timeout, no retry (parity). | Blaze answers Generic Ok or Error |

Responses: `Id` 1 = Generic, 2 = Reserve. `Status`: 1 Ok, 2 Error, 3 NoCapacity. A
malformed frame, a blocked source or an unknown Id gets no response; the connection is
closed (parity).

**Byte-level example** (captured from `JsonSerializer` on ZProtocol.cs; the GUID is a
sample). Blaze sends 186 bytes, 185 of JSON plus `0A`:

```
{"Id":1,"Request":{"GameId":42,"Guid":"0f8fad5b-d9cb-469f-a165-70867728950e","Topology":2,"GameProtocolVersion":"NHL16_1.00","MaxPlayers":12,"MatchMakerZProtocolPort":3939},"Version":3}\n
```

The node answers with 85 bytes:

```
{"Id":2,"GameInstanceInfo":{"Host":"192.0.2.1","Port":17600},"Version":3,"Status":1}\n
```

Generic Ok as bytes:
`7b 22 49 64 22 3a 31 2c 22 56 65 72 73 69 6f 6e 22 3a 33 2c 22 53 74 61 74 75 73 22 3a 31 7d 0a`
(`{"Id":1,"Version":3,"Status":1}` + LF). The other golden lines, which the Rust tests must
reproduce byte for byte:

```
{"Id":2,"Guid":"0f8fad5b-d9cb-469f-a165-70867728950e","Version":3}
{"Id":3,"GameProtocolVersions":["NHL16_1.00"],"Version":3}
{"Id":4,"IpAddress":"192.0.2.10","Slot":3,"Guid":"0f8fad5b-d9cb-469f-a165-70867728950e","Version":3}
{"Id":5,"Slot":3,"Guid":"0f8fad5b-d9cb-469f-a165-70867728950e","Version":3}
```

**Blaze configuration for M1 rigs** (no code change):
- `StartLocalGameServerProvider: false`, so the in-process provider does not take port 3737.
- `GameServerProviders.<site>.Ip` is the node's address, and the node's `public_host` must be that same address, because Destroy and Join go to it.
- On one PC, set `CoreServerIp: 127.0.0.1` and `public_host: 127.0.0.1`.
- On a LAN rig, use the LAN address for both.
- Forfeits on these rigs are timed by the peer heuristic, because PlayStarted cannot cross ZProtocol.

## 5. Contract B: relay process (node to ZamboniDedicated)

**Switch.** If the first argument is `--managed`, managed mode runs. Otherwise the positional
parsing is unchanged, which keeps the old behaviour as the default. The in-process provider
never runs `Program.Main`, so it is unaffected.

**Command line.**

| Arg | Required | Meaning |
|---|---|---|
| `--managed` | yes, first | Selects this contract |
| `--port <1-65535>` | yes | UDP port to bind. The node assigns it; the relay never picks one. |
| `--max-players <1-12>` | yes | `ReserveRequest.MaxPlayers` |
| `--tps <n>` | no, default 30 | Tick rate |
| `--log-level <0-6>` | no, default 2 (Info) | NLog ordinal, as in positional mode |

The relay runs `new Dedicated(tps, maxPlayers, port, standalone: false)`, subscribes
`PlayerLeavingAction`, `PlayStarted` and `Stopped`, then calls `Start()`.

**Environment.** Inherited from the node, plus `relay.env` from the node config. Meaningful
variables today: `NHL_DEDICATED_BIND`, `NHL_DEDICATED_LAGKICK`, `NHL_DEDICATED_CATCHUP`,
`NHL_DEDICATED_LAG`, and `DOTNET_*` GC settings. The node adds nothing else in M1.

**Working directory.** `relay.work_dir`. Managed mode writes no files: NLog goes to
**stderr only**, with no file target, so concurrent processes never share a log file. The
node forwards each stderr line as a `relay_log` event tagged with the instance.

**Stdin, node to relay.** One JSON object per line, UTF-8, LF.

| Line | Effect | Reply on stdout |
|---|---|---|
| `{"cmd":"join","id":7,"slot":3,"ip":"192.0.2.10"}` | `AddJoiningPlayer(slot, ip)`. `id` is a u32 the node chooses. | `{"ev":"join_result","id":7,"ok":true}` |
| `{"cmd":"stop"}` | `Dedicated.Stop()` | `stopped`, then exit 0 |
| EOF | Same as stop | Same |
| Anything else | Ignored | `{"ev":"error","msg":"..."}` |

`--host` (many matches in one process, 2026-12-26) uses the same lines with the match's port in front (`"m":17700`):
[zamboni-node.md](zamboni-node.md), "Many matches in one process".

**Stdout, relay to node.** One JSON object per line, flushed per line. Nothing else goes to
stdout in managed mode.

| Line | When |
|---|---|
| `{"ev":"ready","port":17600}` | After the UDP bind and `Start()`; always the first line |
| `{"ev":"join_result","id":7,"ok":false}` | Reply to `join` |
| `{"ev":"player_leaving","slot":3}` | `PlayerLeavingAction` |
| `{"ev":"play_started"}` | `PlayStarted` (at most once) |
| `{"ev":"stopped"}` | `Stopped`, for any cause: command, EOF, last player gone, idle |
| `{"ev":"error","msg":"..."}` | Unparseable stdin line |

**Exit codes.**

| Code | Meaning | Node reaction |
|---|---|---|
| 0 | Clean stop; `stopped` was written | Requested: free the port. Unrequested (self-stop): instance `ended`, port held until Destroy or Reset (parity). |
| 2 | Bad arguments | Error to Blaze, port back to the free queue, `relay_start_failed` |
| 3 | UDP bind failed (port in use or denied) | Port to the back of the queue, retry with the next free port, at most 3 tries in total, then Error |
| 4 | Stop requested but `Stopped` not seen within 2 s; exited anyway | Treated as 0, logged |
| any other, or a signal | Crash | `instance_exit` with `abnormal:true`; port held until Destroy or Reset; joins answer Error |

**Shutdown.** The node writes `stop` and closes stdin. The relay must exit within 2 s and
the node kills it after 5 s (SIGKILL on Linux, `TerminateProcess` on Windows). Reset stops
all matching instances in parallel. A port returns to the free queue only after its process
has exited, so a fresh relay never races a dying one for the bind.

**Ports.** The free set is a FIFO over `[port_range_start, port_range_end)`, the same as
C#. A freed port goes to the back of the queue, which delays reuse and lets stale packets
die.

**PlayerJoining path.** Blaze sends ZProtocol 4 to the node. The node writes `join` to that
instance's stdin and gets back `join_result`. ZProtocol answers Ok or Error. A crashed,
ended or unknown instance, or no reply within 2 s, gives Error.

**On a crash, M1 does not report player leaves.** Synthesising PlayerLeaving would charge
the first leaver a forfeit, which is the bug plan 7.6 describes. M1 only logs. M2 sends
`instance_ended` so that Blaze voids the game. The node never restarts a relay, because a
restarted relay has no state.

**C# side, for the parallel track.**
- Put the stdin-line parsing in a small dependency-free class, for example `ManagedCommand.Parse(string) -> Join(id, slot, ip) | Stop | Invalid(msg)`. `tools/tests/test_managed_relay_smoke.ps1` checks it end to end.
- Write stdout lines through one lock.
- The stdin reader is its own background thread.
- After `stop` or EOF, `Environment.Exit` within 2 s even if `Stopped` never fires.

## 6. Node configuration and behaviour

`rinkside-node --config <path>` reads a JSON file. Every field has a default, so
`{"public_host":"127.0.0.1","relay":{"command":"..."}}` is a complete dev config. The exit
code is 2 for a config error and 3 if the control port fails to bind.

| Field | Default | Notes |
|---|---|---|
| `public_host` | required | Returned as `GameInstanceInfo.Host`. There is no `auto`: the C# lookup calls a third-party service at type init. |
| `control.bind` | `127.0.0.1` | **Must be loopback, RFC 1918, 100.64/10 or fc00::/7**. Anything else refuses to start. |
| `control.port` | 3737 | |
| `control.allow` | `["127.0.0.1","::1"]` | Exact source IPs; IPv4-mapped IPv6 is normalised |
| `port_range_start`, `port_range_end` | 17600, 17700 | Half-open, so 100 ports |
| `relay.command`, `relay.args` | required, `[]` | e.g. `ZamboniDedicated` or `dotnet` + `["ZamboniDedicated.dll"]`; contract B args are appended |
| `relay.work_dir` | node's cwd | |
| `relay.env` | `{}` | Extra environment for relays |
| `relay.ready_timeout_ms` | 5000 | |
| `alert.port_use_pct`, `alert.clear_pct` | 80, 70 | Hysteresis |
| `link.connect`, `link.node_id`, `link.key_file`, `link.site` | unset | M2. Set, the node dials Blaze (`host:port`) and opens **no** control port. The key file holds 64 hex characters; Blaze's `NodeKeysFile` has the same key under `node_id`. |
| `drain_file` | unset | M2. Once this file exists the node drains (section 8); it deletes the file when it exits drained. |
| `ticklog.dir`, `ticklog.url`, `ticklog.backlog_bytes` | unset, unset, 8 MiB | M2, needs `link`. Each relay gets `NHL_DEDICATED_TICKLOG=<dir>/<uuid>`, and the node ships that log to the match server at `url` (section 9, M2 as built). |

**Port alert.**
- `port_alert` fires once when the number of ports in use rises to at least `ceil(total × 80%)`. That is 80 of 100.
- `port_alert_cleared` fires when use falls below `floor(total × 70%)`.
- `no_capacity` fires on every refused reserve.
- A port counts as in use from reserve until its process exits.

**Threads.**
- One accept thread, plus one short-lived thread per control connection.
- Two threads per relay: a stdout event reader that also reaps the child, and a stderr forwarder.
- One thread per H2H instance.
- State lives in one `Mutex`, which is never held across I/O or waits. Waits use a channel per pending join id.

**Console.** The node reads no console commands. The C# `status` command becomes a
`status` event every 60 s, plus one at startup.

## 7. Observability

The node writes one JSON object per line to stdout. journald and Docker add their own
timestamps; `ts_ms` is Unix milliseconds. Every instance event carries `game_id`, `uuid`
and `port`. These events are the telemetry contract. Until the match server has a telemetry
intake (plan Phase 0, not built), they live in the log. M2 also sends the alert events over
the link.

| `event` | Level | Fields beyond ts_ms/level |
|---|---|---|
| `node_started` | info | `version`, `public_host`, `control`, `ports_total` |
| `status` | info | `instances`, `ports_in_use`, `ports_total` |
| `control_rejected` | warn | `peer` (blocked source or bad frame), `reason` |
| `instance_started` | info | `game_id`, `uuid`, `topology`, `protocol`, `max_players`, `port`, `pid` |
| `instance_ready` | info | the same keys, plus `ready_ms` |
| `relay_start_failed` | error | `uuid`, `port`, `code`, `attempt` |
| `player_join` | info | `uuid`, `slot`, `ok` (player IP addresses are not logged) |
| `player_leaving` | info | `uuid`, `slot`, `delivered` (Blaze answered Ok) |
| `play_started` | info | `uuid` |
| `instance_stopped` | info | `uuid`, `port`, `requested` (bool), `code` |
| `instance_exit` | error | `uuid`, `port`, `code` or `signal`, `abnormal: true` |
| `relay_log` | as relay | `uuid`, `line` |
| `port_alert` | warn | `in_use`, `total`, `pct` |
| `port_alert_cleared` | info | `in_use`, `total`, `pct` |
| `no_capacity` | warn | `game_id`, `uuid`, `total` |
| `reset` | info | `protocols`, `stopped` (count) |
| `link_up` | info | `blaze`, `node` (M2) |
| `link_down` | warn | `error` (`bad MAC`, `no frame for 5 s`, ...), `retry_ms` (M2) |
| `link_keep` | info | `kept`, `stopped`: instances stopped because `welcome.keep` did not list them (M2) |
| `drain_started` | info | `by` (`drain_file` or `blaze`), `instances` (M2) |
| `drained` | info | none; the node exits 0 next (M2) |
| `ticklog_store_down`, `ticklog_store_up` | warn, info | `uuid`, `error`: the first failed post of an outage, and the first good one after it (M2) |
| `ticklog_gap` | warn | `uuid`, `dropped`: unshipped bytes past `backlog_bytes` skipped (M2) |
| `ticklog_shipped` | info | `uuid`, `bytes` (held by the store), `dropped` (M2) |
| `ticklog_dropped` | warn | `uuid`, `bytes`, `unshipped`, `dropped`: the store stayed down for 10 min after the relay exited (M2) |

Example:
`{"ts_ms":1793865600123,"level":"warn","event":"port_alert","in_use":80,"total":100,"pct":80}`

## 8. Deployment

- **Windows dev.**
  - Build the relay with `dotnet build online/zamboni/ZamboniDedicated`.
  - Run `target\debug\rinkside-node.exe --config node.json`, with `relay.command` pointing at `ZamboniDedicated.exe` in `bin\Debug\net8.0`.
  - Blaze uses the M1 rig settings from section 4.
  - Ctrl+C kills the node, and its relays exit on stdin EOF.
- **Linux, systemd** (as production runs today):
  - `/opt/rinkside/node/rinkside-node` and `/opt/rinkside/relay/<version>/`, with a `current` symlink.
  - The unit runs `ExecStart=/opt/rinkside/node/rinkside-node --config /opt/rinkside/node/node.json` with `Restart=on-failure`, `KillMode=control-group` and user `nhl`.
  - The relay is a self-contained `dotnet publish -r linux-x64|linux-arm64`, as `build_package.ps1` already does for Blaze.
  - A drain deploy of the relay flips `current`.
  - A node upgrade is a drain deploy with two slots, `a` and `b`, each with its own config: its own `link.node_id` (both in Blaze's `NodeKeysFile`), half of the UDP range (for example 17600-17650 and 17650-17700) and its own `drain_file`. Start the new build in the idle slot, then create the old slot's `drain_file`. The old node takes no new games, Blaze places on the new one, and the old one exits 0 once Blaze has destroyed its last game and its tick logs have shipped. With `Restart=on-failure` a clean exit stays down. Under compose, `restart: unless-stopped` would bring the drained slot back on the old image (its `drain_file` is deleted on exit), so use `restart: on-failure` for the slots or run `docker compose stop <slot>` as part of the deploy. The units are not written yet.
- **Linux, Docker** (regional hosts, plan 7.4):
  - One multi-arch image (linux/amd64, linux/arm64). The build stage runs `cargo build --release -p rinkside-node --locked` and `dotnet publish` of ZamboniDedicated. The runtime stage is a Debian slim base.
  - Compose with `network_mode: host`, so UDP ranges need no port mapping and relays bind the host's address. `restart: unless-stopped`.
  - Config is mounted read-only. The M2 key is mounted as a file, never as an environment variable.
- **Firewall.** Open the UDP relay range. In M1 the control port stays on lo or the LAN. In M2 there is no inbound control port at all.
- **Unverified.** Docker is not running on this PC, so the image and both Linux builds are unverified until run on Linux.

## 9. Milestones

**M1: parity with the C# provider for relays (now).**
- Rust: contract A server, contract B supervisor, H2H thread, port FIFO, 80% alert, Reset cleanup.
- C#: `ZamboniDedicated --managed`.
- Blaze: no change.

| Exit check | Evidence |
|---|---|
| Golden frames | Rust codec reproduces the section 4 lines byte for byte and parses the Blaze-shaped frames |
| Supervision | Integration tests with `fake-relay`: reserve, ready, join Ok/Error, destroy frees the port only after exit, reset by protocol, crash holds the port, bind failure moves to the next port, hang killed after 5 s |
| Real relay | `tools/tests/test_orchestrator_e2e.ps1`: reserve, join and destroy against real managed ZamboniDedicated relays on loopback; node exit makes them exit; one port alert at 80% of the range, cleared after |
| Rig | One-PC rig with Blaze (section 4 settings): an Online Team Play match plays to the end through the node |
| Old path | `dotnet build online/blazeserver/BlazeServer.csproj -c Debug` with no new warnings; positional `ZamboniDedicated` args unchanged |

**M2: production link (before any relay runs outside Blaze, plan 7.6).**
- Contract C: heartbeat (lost after 5 s), `instance_ended` with `abnormal`, `play_started`, `player_leaving`, and capacity in every heartbeat.
- Drain: Blaze sends `drain`; the node refuses new reserves and exits when it has no instances; systemd or compose restarts it on the new build.
- The Blaze void rule and forfeit cancellation hang off `ServerFailure` (Blaze track, plan Phase 2).
- Tick-log shipping. When the Phase 0 tick log exists, the relay gets `--work-dir <data>/instances/<uuid>` and writes `ticks.log` there. The node tails it and POSTs chunks to a match-server endpoint `/api/ticklog/<uuid>?offset=N` under the server key. That endpoint does not exist yet. Chunks are retried until acknowledged, and the directory is deleted after the match ends and the log has shipped.
- Exit: plan 7.6 test 1. Kill a relay, and separately the node, in a ranked rig match: no forfeit and no rating change.

**M2 as built (branch impl/orch-m2).**
- Done: the link on both sides (`crates/node/src/auth.rs`, `link.rs`; `online/blazeserver/NodeLink*.cs`), `ProviderLink`, `IGameServerLink`, `GameServerEvents`, heartbeats with loss after 5 s, `instance_ended`, and the void rule (`ServerFailures.cs`, consulted by `ResultForwarder` before any result or forfeit post).
- `ServerFailure` takes the game's UUID and a reason. Games whose relay ended abnormally stay mapped to their node, so Blaze's Destroy still frees the port. A lost node's games are forgotten.
- A node may only report on games Blaze placed on it.
- Tested: Rust unit and integration tests (`tests/link.rs`: wrong key, replay, silent Blaze, `keep`), `tools/tests/test_node_link.ps1` (Blaze side and void rule), and steps 8-10 of `tools/tests/test_orchestrator_e2e.ps1` (real node and relays: crashed relay and killed node void their games, the waiting forfeit is cancelled). Not run in a rig match with real games.
- Drain (branch impl/orch-m2b). The trigger is on the host, `drain_file` (production Blaze has no console), or contract C's `drain` frame, which Blaze has no caller for yet. A draining node answers reserves `no_capacity` and heartbeats `draining: true` at once, so Blaze's placement, which already skipped draining nodes, goes elsewhere. Running games go on. Once the last is destroyed and its tick log shipped, the node logs `drained` and exits 0.
- Tick-log shipping (branch impl/orch-m2b).
  - No relay change: the node sets `NHL_DEDICATED_TICKLOG=<ticklog.dir>/<uuid>`, so each relay's log, `tick-0-<start>-<port>.jsonl` (managed relays have no game id), is alone in its directory.
  - The node reads it every 500 ms and POSTs whole lines (at most 64 KiB) to the match server's `/api/ticklog/<uuid>?offset=N` with `X-Node` and `X-Node-Mac` = HMAC-SHA256(node key, `rinkside-ticklog-v1` || uuid || offset_be64 || body). It uses the node key, not the server key, so a game host cannot post results. The match server reads the same `NodeKeysFile` (`--node-keys`).
  - The store appends at `offset` (a repeat is acknowledged, a gap gets 409 and its size) to `<uuid>.jsonl`, keeps files 14 days and caps a match at 64 MB (`online/matchserver/ticklogs.py`).
  - The relay never waits: it writes its own file. While the store is down the node retries with backoff up to 30 s. The unshipped part is capped at `backlog_bytes` per match; older lines are skipped, counted, and marked with a `{"k":"ship_gap","dropped":N}` line. After the relay exits, an unreachable store is retried for 10 min, then the log is dropped and counted. The directory is deleted either way.
  - Tested: Rust unit tests (`ship.rs`: store down then up, backlog bound, 409 resync), `tests/link.rs` (drain by frame), Python `test_ticklogs.py`, and steps 11 and 12 of `tools/tests/test_orchestrator_e2e.ps1` (two real nodes, real relays, the real match server started late).
- Not built: alert frames; Blaze's own drain trigger; shipping logs left on disk by a node that crashed.

**M3: referees (plan Phase 3; needs the client's server mode, plan 2.7).**
- **Same stdio contract.** Events add `lag_ms`, `digest` and `cpu_ms`.
- **Warm pool.** `referee.pool` processes are started idle and wait for `{"cmd":"assign","uuid":...,"tick_log":...}`. The pool is sized by A4.
- **Per-instance isolation.** Each instance gets its own directory, with a Wine prefix copy on Linux.
- **Core pinning.** Pinning goes through `taskset -c <set>` from a `cores` pool in the config, and relays are pinned away from referees.
- **Watchdog.** A referee is killed and restarted when it is silent for 10 s or exits abnormally. The replacement starts with `--rebuild-from <tick log>`.
- **Capacity.** `referee_free` appears in heartbeats.

**M4: spectator relay (plan Phase 6).** One long-lived child per node, on the same contract,
with `spectate_open` and `spectate_close` commands and a `viewers` count in heartbeats.

**Placement by worst-player RTT stays in Blaze.**
- Only Blaze holds every player's ping-site map (`UserSessionsComponent` stores the latencies; today `GameServerCommunicator.Provider` uses only the creator's best site).
- From M2, Blaze also has each node's capacity from heartbeats. So the plan 7.1 rule (lowest worst-player RTT, then lowest sum, then skip full nodes) is one Blaze function.
- A central Rust placement service is warranted only when a second consumer of node capacity appears, for example match-server spectator allocation in M4, or a second Blaze. That would be reassessed at M4, not built before.

## 10. Contract C: Blaze changes (M2; none in M1)

**Switch.** `ZamboniConfig.ProviderLink`: `"ZProtocol"` (default, today's code paths) or
`"NodeLink"`. Also `NodeLinkPort` (default 3940) and `NodeKeysFile` (lines of
`<node_id> <64 hex key>`, mode 600).

**C# interface.** Today's static `GameServerCommunicator` methods become the ZProtocol
implementation, unchanged. `ServerGame` and `Program` call through this interface:

```csharp
public interface IGameServerLink
{
    Task<ReserveInstanceResponse?> ReserveInstance(ServerPlayer creator, ReserveInstanceCommand command);
    Task DestroyInstance(ServerGame game);
    Task ResetAllInstances(string[] gameProtocolVersions);
    Task<ResponsePacket> InformPlayerJoining(ServerGame game, ServerPlayer player);
}
// Inbound, shared by both links and the in-process provider:
//   GameServerEvents.PlayerLeaving(Guid, byte slot)   (today's PlayerLeavingCommand handler body)
//   GameServerEvents.PlayStarted(Guid)                (today's Program.cs lambda; also sets PlayedSeconds' source)
//   GameServerEvents.ServerFailure(Guid, string why)  (void rule: no forfeit, no rating change)
```

**Link protocol (v1).**
- **Transport.** The node dials Blaze `link.connect` (host:3940) over TCP and keeps the connection; it redials with backoff from 1 s to 30 s.
- **Framing.** Each frame is `<64 hex MAC> <json>\n`, at most 64 KiB, where `MAC = HMAC-SHA256(session_key, dir || seq_be64 || json_bytes)`. `dir` is 0x01 from the node and 0x02 from Blaze. `seq` counts from 0 per direction and is implicit, because TCP is ordered.
- **Handshake.**
  - Blaze sends the unauthenticated line `{"t":"challenge","v":1,"nonce":"<32 hex>"}`.
  - The node computes `session_key = HMAC-SHA256(node_key, "rinkside-link-v1" || blaze_nonce || node_nonce)` and sends `hello`.
  - Blaze verifies the MAC under that node's key and answers `welcome`, or closes the connection.
  - A bad MAC anywhere closes the connection.
- **Confidentiality.** None. Frames carry player IP addresses in `join`. A host that must hide them runs the link over WireGuard; that is optional.

| `t` | Dir | Fields |
|---|---|---|
| hello | N→B | `node`, `site`, `nonce`, `build`, `ports_total`, `instances` [uuid] |
| welcome | B→N | `heartbeat_ms` (1000), `keep` [uuid]: the node stops every instance not listed |
| reserve | B→N | `id`, `game_id`, `uuid`, `topology` (`"relayed"` or `"dedicated"`), `protocol`, `max_players` |
| join | B→N | `id`, `uuid`, `slot`, `ip` |
| destroy | B→N | `id`, `uuid` |
| reset | B→N | `id`, `protocols` |
| drain | B→N | `id` |
| result | N→B | `id`, `status` (`ok`, `error` or `no_capacity`), and `host` and `port` for a reserve |
| heartbeat | both | `in_use`, `total`, `draining`, `instances` (N→B); `{}` (B→N) |
| player_leaving | N→B | `uuid`, `slot` |
| play_started | N→B | `uuid` |
| instance_ended | N→B | `uuid`, `abnormal`, `code` |
| alert | N→B | `event` (`port_alert`, etc.), the fields from section 7 |

Rules: either side declares the peer lost after 5 s without a frame. When Blaze loses a
node, it calls `ServerFailure` for every game on it. When a node loses Blaze, it keeps its
instances, and on reconnect `welcome.keep` decides which survive. Unknown `t` values are
ignored, which is how the protocol grows.

## 11. Assumptions, risks and noticed bugs

**Assumptions (unattended run).**
- "Relay instances" means the Dedicated topology (ZamboniDedicated). H2H is included for parity, but production never uses it (`ZamboniTopology: PeerHosted`).
- M1 is for rigs and LANs only, per plan 7.6.
- The task says production runs in Docker. It does not: production is systemd (setup.sh). The design supports both.
- The "port_alert" event is not defined anywhere in the repo or the plan. Section 7 defines it.

**Risks.**
- .NET memory per process (measured in M1).
- Relay cold start against Blaze's createGame latency: the 5 s ready timeout, measured on the ARM VM.
- Tick-log and telemetry endpoints do not exist yet (M2 dependency).

**Bugs noticed outside scope** (not fixed):
1. ZProtocol `Version` is a computed property, so the receiver's version check never fails (verified with the serializer).
2. `GameServerProvider.PublicIp` (and Blaze `Program.PublicIp`) fetch an external URL during static init even when an IP is configured. Startup fails offline.
3. If an instance fails to start in the C# provider (for example, port in use), it stays in `Servers`, its port leaks and no response is sent.
4. ZProtocol `ReadFrameAsync` has no line-length limit.
5. The provider's default `MatchmakingServers` list contains a hard-coded external address. A freshly generated config trusts it. The production setup.sh writes its own list.
6. Destroy and PlayerJoining address providers by player-facing IP, so a provider behind NAT or with a separate control interface cannot be managed. M2 fixes this for nodes.
