# rinkside-node (Rust game host agent)

`rinkside-node` is a Rust binary (`online/rust/crates/node`, package and binary `rinkside-node`) that
runs on a game host. It starts, stops and supervises one `ZamboniDedicated --managed` relay process per match
(or an in-process UDP forwarder for the Relayed topology) on behalf of Blaze, and can ship each relay's tick log
to the match server. It replaces the C# `GameServerProvider` for out-of-process or multi-host setups; Blaze
stays the only matchmaker. Design and decisions: `documentation/servers/orchestrator-design.md` (contracts A, B and C). Relay
side of contract B: `documentation/servers/zamboni.md` (Managed.cs). Blaze side of contract C:
`online/blazeserver/NodeLink*.cs`, `GameServerLink.cs` (`documentation/servers/blaze.md`).

Run: `rinkside-node --config <path>` (exactly these two args). Exit codes: 2 usage, config error or bad key file;
3 control port failed to bind (M1 mode); 0 after a completed drain.

## Where is ...

| Concept or task | File and symbol |
|---|---|
| Start-up, argument parsing, control accept loop, drain thread | `online/rust/crates/node/src/main.rs` (`main`, `serve`) |
| Config schema, defaults, validation | `src/config.rs` (`Config::load`, `private`) |
| Port FIFO, instances, reserve/destroy/reset/join logic, events from relays | `src/node.rs` (`Node`, `Ports`, `Instance`, `State`) |
| Spawn / stop / kill a relay process, parse its stdout | `src/relay.rs` (`spawn`, `watch`, `send`, `stop`, `kill`) |
| Contract A codec (ZProtocol v3 JSON lines) | `src/zprotocol.rs` (`Command`, `Response`, `Reserve`, `read_frame`, `guid`) |
| Contract C link to Blaze (dial, handshake, heartbeat, dispatch) | `src/link.rs` (`run`, `session`, `dispatch`) |
| HMAC framing and tick-log MAC | `src/auth.rs` (`Channel`, `session_key`, `ticklog_mac`, `read_key`) |
| Tick-log shipping to the match server | `src/ship.rs` (`Tail`, `start`, `run`, `post`) |
| Relayed topology forwarder thread | `src/h2h.rs` (`start`, `forward`) |
| JSON-line event output | `src/log.rs` (`emit`) |
| Test double for a relay | `src/bin/fake-relay.rs` |
| Integration tests | `tests/control.rs` (contract A), `tests/link.rs` (contract C) |
| Golden ZProtocol frames and link vectors | `tests/golden/*.txt`, generator `gen_golden.ps1` / `gen_golden.cs` |
| Cargo manifest | `Cargo.toml` (deps: serde, serde_json, sha2, hmac 0.12, getrandom 0.3, ureq; workspace edition 2021, rust 1.92) |
| End-to-end run against real relays | `tools/tests/test_orchestrator_e2e.ps1` (and `.cs`), `tools/tests/test_node_link.ps1` |

No async runtime: plain threads. One accept thread plus a short-lived thread per control connection; two threads
per relay (stdout events and reaping, stderr forwarding); one thread per H2H instance; one per tick-log shipper;
a status thread (every 60 s) and a drain-poll thread (every 250 ms). All state is one `Mutex<State>` in `Node`,
never held across I/O or waits; poisoned locks are still taken (`node::lock`).

## Modes

- **M1, ZProtocol control port** (no `link` in config): listens on `control.bind:control.port` (default
  `127.0.0.1:3737`), one command per TCP connection (contract A). Only for rigs and LANs (no heartbeat,
  PlayStarted or abnormal-end event in ZProtocol; the design doc says it must not run outside the Blaze process
  in production).
- **M2, node link** (`link` in config): the node dials Blaze, opens **no** control port, and everything goes over
  one authenticated connection (contract C). `main` branches on whether a key was read: `link::run(node)` never
  returns.

## main.rs

- Reads config, then the link key file if `link` is set, binds the control listener only when there is no key,
  builds `Node`, emits `node_started` (`version`, `public_host`, `control` (addr or null), `link`, `ports_total`).
- Status thread: `Node::status` every 60 s (`STATUS_EVERY`).
- Drain thread (250 ms): if `drain_file` exists, `Node::drain("drain_file")`. When `Node::drained()` it emits
  `drained`, sleeps one poll (so the last frames reach Blaze), re-checks, deletes the drain file, `exit(0)`.
- `serve` (M1): checks the peer against `control.allow` (canonicalised IPv4-mapped IPv6), 5 s read/write timeout
  (`IDLE`), reads one frame, decodes, runs `Node::handle`, writes the response. Rejections emit
  `control_rejected` (`reason`: `blocked`, a decode error, `unexpected command`) and send nothing.
  Accept errors emit `accept_failed` and back off 100 ms.

## config.rs: node config (JSON file, `deny_unknown_fields`)

| Field | Default | Notes |
|---|---|---|
| `public_host` | required | Returned as `GameInstanceInfo.Host`; only letters, digits, `.`, `:`, `-` |
| `control.bind` | `127.0.0.1` | Must be loopback, RFC 1918, 100.64/10 or fc00::/7 (`private`) or the node refuses to start |
| `control.port` | 3737 | |
| `control.allow` | `["127.0.0.1","::1"]` | Exact source IPs |
| `port_range_start`, `port_range_end` | 17600, 17700 | Half-open; start >= 1 and < end |
| `relay.command` | required | Must be the relay itself or an exec-ing wrapper (the node reaps on stdout EOF) |
| `relay.args` | `[]` | Contract B args are appended |
| `relay.work_dir` | node cwd | |
| `relay.env` | `{}` | Extra env for relays (for example `NHL_DEDICATED_*`; the relay also inherits the node's env) |
| `relay.ready_timeout_ms` | 5000 | |
| `relay.hosts` | 0 | Run the matches in this many `rinkside-relay --host` processes, each new match on the one with the fewest. 0: a process for each. Blaze's own provider: one for each CPU on Linux (`RelayHosts` in its config) |
| `alert.port_use_pct`, `alert.clear_pct` | 80, 70 | `clear_pct <= port_use_pct <= 100` |
| `link.connect` | unset | `host:port` of Blaze's NodeLinkPort (3940 in the design) |
| `link.node_id`, `link.site` | unset | letters, digits, `-`, `_`, `.`; `site` is the ping site this node serves |
| `link.key_file` | unset | 64 hex characters; Blaze's `NodeKeysFile` holds the same key under `node_id` |
| `drain_file` | unset | Existence triggers a drain; deleted on a clean drained exit |
| `ticklog.dir`, `ticklog.url` | unset | needs `link`; `url` must start `http://` or `https://` |
| `ticklog.backlog_bytes` | 8 MiB | must be >= `ship::CHUNK` (64 KiB) |

A minimal dev config: `{"public_host":"127.0.0.1","relay":{"command":"<path to ZamboniDedicated>"}}`.

## zprotocol.rs: contract A (Blaze to node, M1 only)

One UTF-8 JSON object plus `\n` per frame, max 64 KiB (`MAX_LINE`). Property names PascalCase; `Id` must be the
**first** property (.NET 8 polymorphic deserialisation); `Version` is always written as 3 and a present
`Version` other than 3 is rejected. GUIDs are 36-character hyphenated, lowercased by the node (`guid`).
Enums are numbers.

| Id | Command | Fields | Node behaviour (`Node::handle`) |
|---|---|---|---|
| 1 | Reserve | `Request{GameId, Guid, Topology, GameProtocolVersion, MaxPlayers, MatchMakerZProtocolPort}` | `reserve`: topology 0..2 and max players 1..12 else Error; takes the next free port; topology 2 starts a relay and waits for `ready`; 0 or 1 an H2H thread. Reply Reserve(Ok, `Host`, `Port`), NoCapacity, or Error |
| 2 | Destroy | `Guid` | marks destroyed, stops the instance; Ok or Error if unknown |
| 3 | ResetAll | `GameProtocolVersions` | stops every instance whose protocol is listed; Ok |
| 4 | PlayerJoining | `IpAddress`, `Slot`, `Guid` | relay: `join` on stdin and wait up to 2 s (`JOIN_TIMEOUT`) for `join_result`; H2H: records the slot's address; Ok unless two other slots are already announced |
| 5 | PlayerLeaving | `Slot`, `Guid` | node to Blaze only; `handle` returns no response if received |

Responses: Id 1 Generic `{"Id":1,"Version":3,"Status":N}`, Id 2 Reserve with `GameInstanceInfo{Host,Port}`;
`Status` 1 Ok, 2 Error, 3 NoCapacity. A bad frame, blocked source or unknown Id gets no response. Golden frames
in `tests/golden/` are produced from the real `ZProtocol.cs` and must round-trip byte for byte
(`zprotocol::tests`); `reserve.txt` is 186 bytes, `reserve_ok.txt` 85.

## node.rs: state and logic

- `Ports`: FIFO of free ports (a freed port goes to the back); `check` emits `port_alert` when use rises to
  `ceil(total * port_use_pct / 100)` and `port_alert_cleared` when it falls below `floor(total * clear_pct / 100)`
  (hysteresis); a reserve takes its port with `take_for(game_id)`, so its `port_alert` names the game (`game_id`),
  which Blaze's in-process provider posts as telemetry. A port counts as in use from reserve until its process has
  exited and the instance is removed.
- `Instance`: `game_id`, `uuid`, `protocol`, `topology`, `max_players`, the Blaze address for PlayerLeaving
  (`SocketAddr(peer, MatchMakerZProtocolPort)`), `phase` (`Starting`, `Running`, `Exited`), `destroyed` (unknown
  to Blaze; port frees when it exits), `abnormal` (crashed; never listed to Blaze), `run` (`Run::Relay` or
  `Run::H2h`). `State.instances` is keyed by port.
- `Node::reserve` loop (up to `TRIES` = 3): duplicate live Guid gives Error; a draining node answers NoCapacity
  (event `no_capacity` with `draining: true`); no free port gives NoCapacity (event `no_capacity`).
  `start_relay` spawns the child, inserts the instance, waits up to `relay.ready_timeout_ms` for `Start::Ready`.
  Child exit during start: code 3 (bind failed) retries with the next port; any other exit gives Error;
  timeout kills the child and gives Error. Events: `instance_started`, `instance_ready` (`ready_ms`),
  `relay_start_failed` (`code`, `signal`, `attempt`, `error`).
- Tick-log shipping counts a shipper (`shippers`) before the instance exists and starts `ship::start` on ready.
- `Node::destroy`: the instance is marked destroyed and told to stop (`relay::stop`); the port is freed only
  after the process exits (`on_exit`) so a new relay never races a dying one for the bind. `reset` / `keep_only`
  use `stop_where`.
- `Node::join`: needs a live, `Running` instance; relay path writes `{"cmd":"join","id":N,"slot":S,"ip":"<ip>"}`
  and waits on a channel keyed by a never-reused id; emits `player_join` (`ok`; IPs are not logged).
- Events from relay watchers: `on_ready`, `on_join_result`, `on_play_started` (event `play_started`; over the link
  also a `play_started` frame), `on_observer_hello` (over the link only: `{"t":"observer_hello","uuid","name","ip"}`),
  `on_player_leaving` (over the link a `player_leaving` frame; in M1 a ZProtocol 5 to Blaze on a thread, 5 s
  timeout, no retry; event `player_leaving` with `delivered`), `on_exit`.
- After each welcome, `Node::resend(keep)` sends `play_started` again for every kept instance whose play began
  (Blaze keeps the first one it hears) and the `player_leaving` frames that found the link down, for kept games
  only. A frame written into a connection that is dead but not yet detected is still lost.
- `on_exit` rules: exit during `Starting` goes to the waiting reserve. Otherwise phase becomes `Exited`;
  `abnormal = code not in {0, 4}`; if not destroyed a link frame `instance_ended {uuid, abnormal, code}` is sent.
  Destroyed: event `instance_stopped` (`requested: true`) and remove (port freed). Self-stop (not abnormal): event
  `instance_stopped` (`requested: false`), the port is held until Destroy. Abnormal: event `instance_exit` with
  `abnormal: true`, port held; **no synthetic PlayerLeaving** (it would charge the first leaver a forfeit).
- Heartbeat (`Node::heartbeat`): `{"t":"heartbeat","in_use","total","draining","instances":[live uuids]}`;
  `live_uuids` excludes destroyed and abnormal instances.
- Drain: `Node::drain(by)` sets `draining`, emits `drain_started` and heartbeats at once. `Node::drained()` =
  draining, no instances, no port in use, no shippers.
- `revoke(uuid, name)`: writes `{"cmd":"revoke","name":...}` to the game's relay (observer taken out of the game).
- `kick(uuid, slot)`: writes `{"cmd":"kick","slot":N}` to the game's relay (vote kick); its `{"ev":"kicked"}` reply
  is emitted as `vote_kick`.
- Relayed topology (`h2h.rs`): `UdpSocket` bound to `NHL_DEDICATED_BIND` from `relay.env` or `0.0.0.0` and the
  port, forwards between the two players announced by PlayerJoining (`H2h::announce`, at most two slots). A
  datagram is taken only from an announced address (every loopback address counts as one, as in the C# relay):
  the first one from an address binds that slot's endpoint, and with one player on that address a new source
  port replaces its endpoint (NAT rebinding); anything else is dropped. Stops via an atomic flag (200 ms read
  timeout) then calls `on_exit` with code 0.

## relay.rs: contract B supervisor

`spawn` runs `relay.command relay.args --managed --port <p> --max-players <n> [--game-id <id>]` (game id only if
> 0), `relay.env`, cwd `relay.work_dir`, all three stdio piped, and `NHL_DEDICATED_TICKLOG=<ticklog.dir>/<uuid>`
when tick-log shipping is configured. `NHL_DEDICATED_OBSERVER_KEY` is not set by the node: relays inherit the
node's environment (so it is the same value Blaze signs observer tokens with, if set on the node).
`watch` starts a stderr thread (each line becomes a `relay_log` event) and a stdout thread parsing `ev`:
`ready`, `join_result`, `player_leaving`, `play_started`, `observer_hello`, `telemetry` (to Blaze as `{"t":"telemetry","uuid","line"}`, not logged), `stopped` (no-op), anything else is
logged as a warn `relay_log`; when stdout closes it polls `try_wait` (20 ms) and calls `on_exit`.
`stop`: starts a 5 s kill timer (`KILL_AFTER`), writes `{"cmd":"stop"}` and closes stdin (EOF also stops the
relay). `kill` forces termination. Stdin EOF as stop means relays never outlive the node.

### Many matches in one process (`relay.hosts`, relay/src/host.rs)

`rinkside-relay --host` runs many matches: contract B's lines both ways, each with its match's port first
(`{"m":17700,"cmd":"open","max_players":2,"game_id":7,"ticklog":"<dir>"}`, then the usual commands; events the same, and
`{"m":17700,"ev":"closed","code":0}` for what was the process's exit, 3 for a taken port). Log lines start `<port>|`.

- One thread runs every match's ticks. The 33 ms are cut into 16 slices, each match keeps one: a slice's matches run on one wake.
  Nothing there may wait: output is queued for writer threads, a match that ends is taken down on a thread of its own.
- On Linux the tick reads its socket itself with the kernel's arrival times (dedicated/drain.rs), so no thread wakes for a packet.
- One thread takes every match's TCP connections (observer/accept.rs), one moves old spectator blocks to disk; an observer's
  fan-out thread starts with the first observer. A match nobody watches has no thread of its own.
- A host that dies ends its matches as abnormal (void, no forfeit) and the next match starts a new one. One that does not stop a
  match in 10 s, or never answers an open, gets no more matches (`relay_host_stuck`).
- 200 1v1 on one core (2026-12-26, Ryzen 7950X3D): 45 % with a process each, 24 % once the tick read the socket, 11 % in a host;
  private memory 68, 52 and 6 MB. `rinkside-relay-harness` takes `--hosted` for its checks and its bench (`--hosts n`).

## link.rs and auth.rs: contract C (M2)

Frame: `<64 hex MAC> <json>\n` (<= 64 KiB). `MAC = HMAC-SHA256(session_key, dir || seq_be64 || json)`, `dir` =
`FROM_NODE` 1 or `FROM_BLAZE` 2, `seq` implicit and counted from 0 per direction; `Channel::seal` / `open`.
`session_key = HMAC-SHA256(node_key, "rinkside-link-v1" || blaze_nonce || node_nonce)`; nonces are 16 bytes
(`auth::nonce` uses the OS RNG). Golden vectors in `tests/golden/link_v1.txt` (shared with the C# test
`tools/tests/test_node_link.cs`). No confidentiality: `join` frames carry player IPs; a host that must hide them runs the
link over WireGuard (design doc).

Session (`link::session`): connect (5 s `LOST`), read Blaze's unauthenticated `{"t":"challenge","v":1,"nonce":hex32}`,
send `hello {node, site, nonce, build, ports_total, instances:[live uuids]}`, read `welcome {heartbeat_ms, keep:[uuid]}`
(a wrong key makes Blaze close the connection, so the read fails). The node stops every instance not in
`keep` (`Node::keep_only`, event `link_keep`), starts heartbeats every `heartbeat_ms` (clamped 100..2000 ms, default
1000) and emits `link_up`. A writer thread seals frames from an mpsc channel (`Node::tell` pushes; heartbeat on
timeout); the reader loop dispatches. Command results go on the channel of the session that received the command,
never the current one: Blaze's ids restart with each session, so a late result from an old session is dropped. Either side declares the other lost after 5 s without a frame. `run`
redials with backoff 1 s to 30 s (reset after a welcomed session) emitting `link_down {error, retry_ms}`; instances
keep running while the link is down and are reconciled by `welcome.keep` on reconnect.

`link::dispatch` (commands from Blaze, each run on its own thread except drain/revoke):

| `t` from Blaze | Fields | Action | Reply |
|---|---|---|---|
| `reserve` | `id, game_id, uuid, topology ("relayed"=1 / "dedicated"=2), protocol, max_players` | `Node::handle(Reserve)` (peer fixed to 127.0.0.1; MatchMakerZProtocolPort unused) | `result {id, status ok/error/no_capacity, host, port}` |
| `join` | `id, uuid, slot, ip` | PlayerJoining | `result` |
| `destroy` | `id, uuid` | Destroy | `result` |
| `reset` | `id, protocols` | ResetAll | `result` |
| `drain` | `id` | `Node::drain("blaze")` | `result ok` |
| `revoke` | `uuid, name` | `Node::revoke`, fire and forget | none |
| `kick` | `uuid, slot` | `Node::kick`, fire and forget (vote kick) | none |
| `heartbeat` and unknown `t` | | ignored | none |

Frames from the node: `hello`, `heartbeat`, `result`, `player_leaving {uuid, slot}`, `play_started {uuid}`,
`observer_hello {uuid, name, ip}`, `instance_ended {uuid, abnormal, code}`. The design doc's `alert` frame is
not built. A node may only report on games Blaze placed on it (enforced on the Blaze side). Tests:
`tests/link.rs` (wrong key both ways, replay, silent Blaze lost after 5 s, `keep`, crash during link-down,
drain frame, observer hello and revoke).

## ship.rs: tick-log shipping (M2, needs `link` and `ticklog`)

Each relay writes its own tick log into `<ticklog.dir>/<uuid>/tick-<game>-<start>-<port>.jsonl`
(`NHL_DEDICATED_TICKLOG`; see TickLog in `documentation/servers/zamboni.md`). One `ship::start` thread per
instance reads it every 500 ms (`POLL`) and POSTs whole lines (at most `CHUNK` 64 KiB; a longer line goes in
pieces) to `<ticklog.url>/api/ticklog/<uuid>?offset=N` with headers `X-Node: <node_id>`,
`X-Node-Mac: auth::ticklog_mac(node_key, uuid, offset, body)` = hex HMAC-SHA256(key, `"rinkside-ticklog-v1"` ||
uuid || offset_be64 || body) and `application/x-ndjson`. Receiver: `online/matchserver/ticklogs.py` (appends at
`offset`; a repeat is acknowledged; a gap gets 409 with its size; 14-day retention; 64 MB per match). The
answer carries `size`.
- `Tail` tracks `pos` (read), `sent` (what the store holds), `pending`, `dropped`, `rejected`. Over `backlog_bytes`
  unshipped, the oldest lines are skipped and a `{"k":"ship_gap","dropped":N}` line is inserted; event `ticklog_gap`.
- 409 (`Post::Behind`): resync from the store's size and mark the loss; 400/403/413 (`Post::Rejected`): give up
  (`ticklog_rejected`); network or other errors: retry with backoff up to 30 s (`BACKOFF_MAX`), events
  `ticklog_store_down` / `ticklog_store_up`. POST timeout 5 s. Each shipper thread has one `ureq::Agent`, so its
  connection to the store is kept alive between posts.
- After the relay has exited, the loop finishes when caught up (`ticklog_shipped {bytes, dropped}`) or after
  `LINGER` (10 min) of an unreachable store (`ticklog_dropped`). The per-instance directory is deleted either way,
  and `node.shippers` is decremented (a drain waits for it).
- Not built (design doc): shipping logs left on disk by a node that crashed.

## log.rs: events

Each event is one JSON line on stdout: `{"ts_ms":..,"level":..,"event":..,<fields>}`; instance events carry
`game_id`, `uuid`, `port`. Events emitted by the code: `node_started`, `status`, `control_rejected`,
`accept_failed`, `instance_started`, `instance_ready`, `relay_start_failed`, `player_join`, `player_leaving`,
`play_started`, `observer_hello`, `instance_stopped`, `instance_exit`, `relay_log`, `port_alert`,
`port_alert_cleared`, `no_capacity`, `reset`, `link_up`, `link_down`, `link_keep`, `drain_started`, `drained`,
`ticklog_store_down`, `ticklog_store_up`, `ticklog_gap`, `ticklog_shipped`, `ticklog_dropped`,
`ticklog_rejected`. Field details: `documentation/servers/orchestrator-design.md` section 7 (that list omits `accept_failed`,
`observer_hello` and `ticklog_rejected`).

## fake-relay and tests

`src/bin/fake-relay.rs` speaks contract B without a game: binds its UDP port on 127.0.0.1 for real (taken port
gives exit 3); datagrams `leave <slot>`, `observer <name> <ip>`, `play`, `end` (self-stop), `crash` (exit 7) drive
it; `FAKE_RELAY=hang|noready|deaf` simulate failures; it reports `--game-id` and whether
`NHL_DEDICATED_OBSERVER_KEY` is set as an `observer_args` event. `tests/control.rs`: reserve/join/leave/destroy
with FIFO port reuse, reset by protocol, crash and self-stop hold the port, bind-failure retry (3 tries), hung relay
killed after 5 s, a relay that never reads stdin, ready timeout, H2H forwarding with alert hysteresis, blocked
sources and bad frames. Unit tests in `config.rs`, `zprotocol.rs`, `auth.rs`, `ship.rs`, `node.rs` (drain rules).
Run: `cargo test -p rinkside-node` (do not run these from a documentation task).

## Deployment notes (from the design doc; not verified here)

- Windows dev: run the exe with `relay.command` pointing at `ZamboniDedicated.exe`. Linux: a systemd unit
  (`KillMode=control-group`, `Restart=on-failure`) or Docker Compose with host networking; the units and images
  are not in the repo. Drain deploys use two slots with their own `link.node_id`, port halves and `drain_file`.
- Production today uses the in-process C# provider (`StartLocalGameServerProvider: true`); see
  `documentation/workflows/deploy-and-operations.md`.

## Gotchas

- Ports are held after a self-stop or crash until Blaze sends Destroy/Reset (parity with the C# provider).
- `relay.command` must not be a wrapper that leaves a grandchild holding the stdout pipe.
- In M1, Blaze must be configured with `StartLocalGameServerProvider: false` and the node's `public_host` as the
  provider address, because Destroy and Join are addressed to the instance's reported host.
- `Version` of ZProtocol frames is not really checked on the C# receiver (computed getter), so the Rust side
  being strict is stricter than upstream.
