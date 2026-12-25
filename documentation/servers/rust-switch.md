# Switching production to the Rust servers

How to move each server from the Python and C# implementations to their Rust ports
(`online/rust`), what carries over untouched, what was tested before the switch, and how to go
back. Production runs the Rust servers since 2026-12-02 (section "Production switch, 2026-12-02"); staging
still runs Python and C#.

## What switches

| Server | Today (unit) | Rust | Same flags and files |
|---|---|---|---|
| Match server api | `matchserver.py --role api ...` (`nhl-match`) | `rinkside-match --role api ...` | every flag; `matchserver.db`, `gmconnected.db`; finds `web/` beside the binary (or `RINKSIDE_WEB_ROOT`), and `nhlng-roster-meta.xml` (GM Connected custom rosters) beside the binary |
| Game tunnel | `matchserver.py --role tunnel ...` (`nhl-tunnel`) | `rinkside-match --role tunnel ...` | every flag; a Rust tunnel works with a Python api and the reverse |
| Discord bot | `discordbot.py ...` (`nhl-bot`) | `rinkside-bot ...` | every flag |
| Issue bot | `discordbot.py --issues-only ...` (`nhl-issues`) | `rinkside-bot --issues-only ...` | every flag; `issuebot.json` |
| Blaze slots, redirector | `slots/<a\|b>/build/blazeserver` (`nhl-blaze@`, `nhl-redirector`) | `rinkside-blaze`, installed as `build/blazeserver` | `zamboni-config.yml`, `game-server-provider-config.yml`, `hut/` beside the binary, the PostgreSQL database, `ResultQueuePath` |
| Game servers (relays) | `ZamboniDedicated` children of Blaze's provider | `rinkside-relay` beside `rinkside-blaze` | the provider config; `--managed` JSON lines |
| Data tools | `tools/*.py` | `rinkside-data <tool>` | byte-identical output (12/12 golden); callers not switched |

## What carries over (tested both ways)

- Match server database: each implementation signs in on and reads a database the other wrote, with production
  scrypt cost (`rinkside-match-harness`, check `db.written_by_the_other_impl`). Foreign keys stay off as in Python.
- Blaze database: a database made by C# opens in Rust and the reverse (`rinkside-blaze-harness dbcompat`, 78/78);
  in the switch rig a C# slot and a Rust slot share one PostgreSQL.
- Result queue: files left by one implementation are sent by the other (`queuecompat`, 11/11).
- Config: the same keys and defaults; YAML block style, and flow lists and maps one level deep.
- Issue bot state: each implementation reads on from the `issuebot.json` the other wrote (`issuebot_rig.py --then`).
- Logs: the same layout and messages, `BlazeUtils` request lines included, so log searches keep working.

## Tested before the switch (2026-11-29, `rust-port`)

- Conformance, Windows: Blaze 228/228 and 397/397 with the database (C# fails one, "provider address": with a
  hand-set PublicIp it cannot reach, C# joins fail; Rust reaches its own provider on loopback); match server 144
  (Python) and 143 + 1 skip (Rust); relay 23/23; codec 682/682. Linux: Blaze 228/228 without the database, match
  server 144/144 both, relay 23/23.
- The real game on the Rust servers (`$env:RINKSIDE_SERVERS = "rust"`, optimized build): friend Versus, relay Versus,
  and three-copy Team Play through period changes, all PASS.
- A live blue/green switch with a match in progress (`otp_match.ps1 -SwitchAt 3`, shared PostgreSQL): C# slot a to
  Rust slot b (`$env:RINKSIDE_SERVERS_SLOT_B = "rust"`), 11/11 PASS; and back, Rust slot a to C# slot b, 11/11 PASS.
  The match on the draining slot ends normally, the draining slot refuses new sessions with the version popup and
  exits 0, and new sign-ins land on the other slot.
- Speed, CPU and memory: [rust-port-benchmarks.md](rust-port-benchmarks.md).
- Later (2026-11-29 evening, branch `fix/hut-csharp-20261129`): Blaze `conformance --db` 399/399 (C# 398, "provider
  address"), `dbcompat` C# <-> Rust 80/80. The packages below, built in `rust:1`: they pass `blaze_deploy.sh`'s and the
  staging `deploy.sh`'s package checks, keep `rinkside-relay` executable, and start on Debian 12 (glibc 2.36,
  `runtime-deps:8.0`), Blaze as the staging containers' uid 10001.

Not tested: real players, a production-sized database, a deploy of these packages on staging or production, an ARM
build, and the Blaze checks with the database on Linux (they need a psql the local images lack).

## Production switch, 2026-12-02

Built from master 3113bbd (through #258). No Docker on the build PC: `build_rust_package.sh` ran in a WSL Ubuntu 22.04
with rustup (`git archive HEAD tools` unpacked there, `CARGO_TARGET_DIR` outside the Windows target), so the binaries
need glibc 2.34 at most. Before: Python unit tests 185/185, `cargo test --workspace`, match server conformance 155/155
on both implementations; the Blaze checks with the database were not run (no Docker). Staging was skipped (owner's
call).

| Service | Switched (UTC) | How |
|---|---|---|
| Blaze | 00:29 | `nhl-rust on blaze`: Rust into slot b; slot a (C#) finished its 3 games and exited at 00:43 |
| Match server | 00:35 | `nhl-rust on match`, after a copy of `matchserver.db` and `gmconnected.db` (the backup of then left out `gmconnected.db`; `nhl-backup.timer` copies both, `tools/deploy/README.md`) |
| Bot | 00:37 | `nhl-rust on bot`; slash commands registered |
| Tunnel | 01:08 | players warned 10 minutes ahead (`rinkside-match --db <db> --announce-restart 10`), then `nhl-rust on tunnel --now` and `--announce-restart 0` (a tunnel restart does not clear the notice); players back in about 3 s, the matches in progress went on |

Seen working with real players in the first 40 minutes: sign-ins and lobbies, ranked Versus results and a forfeit
(Elo recorded), Team Play on Rust relays with their reports, HUT cards issued and squad saves, presence samples, the
website and leaderboards. Log lines that both implementations print and that are not faults: HUT `viewCards asked for
card N, which does not exist`, relay `copies differ`, Blaze `unknown stat group StatVersusProgress`, match server
`gmc: unhandled ...`, the startup `username(s) break the username rules`, and one `observers: GET ...spectatable`
refusal when a slot stops. `rinkside-match` on port 8470 answers 404 for `/download` and `/updates/...`: Caddy serves
those itself. One relay lag kick (a player with a choppy link) in the first 40 minutes; C# relays kicked about twice a
day.

## How to switch, step by step

One server at a time, staging before production, each step with its way back: Blaze first (blue/green, no match
ends), then the match server, the bot, and the game tunnel last. The deploy scripts are used as they are: the Blaze
package has the C# package's layout, and the match server, bot and tunnel switch through systemd drop-ins, which
`setup.sh` (it rewrites the unit files on every run) leaves alone.

### 0. Locally

Build (`cargo build --release` in `online/rust`), then `$env:RINKSIDE_SERVERS = "rust"` before any rig that starts
its servers through `tools/e2e/online_test.ps1` (`otp_match.ps1`, `three_humans.ps1`, `coop_friend_versus.ps1`). A
live switch: `$env:RINKSIDE_SERVERS_SLOT_B = "rust"`, `tools\e2e\otp_match.ps1 -SwitchAt 3 -Database <conn>`.

### 1. Build the Linux packages

From the repo on the dev PC (Docker; the first build downloads the crates, a few minutes):

    docker run --rm -v "${PWD}:/work/repo" -w /work/repo rust:1 bash tools/deploy/build_rust_package.sh

It writes `out/rust-package/`: `nhl-server-rust.tar.gz` (a Blaze slot package: `nhl-server/blazeserver-<rid>/` with
`blazeserver` = `rinkside-blaze`, `rinkside-relay` and `hut/`), `rinkside-match.tar.gz` (`rinkside-match`,
`rinkside-bot`, `nhlng-roster-meta.xml`) and the Blaze folder itself (`nhl-server/blazeserver-linux-x64/`, for staging). Built on `rust:1` the
binaries need glibc 2.34+ (Ubuntu 22.04+, Debian 12+); below 2.39 each prints one line at start, `weak version
'GLIBC_2.39' not found`, and runs ([rust-linux.md](rust-linux.md) "glibc and the deploy build"). The server's
`uname -m` says `aarch64`: run the same in an arm64 container (`docker run --platform linux/arm64 ...`, an arm64
`rust:1`), which names the folder `blazeserver-linux-arm64`; not tried.

### 2. Staging: Blaze

    powershell -ExecutionPolicy Bypass -File tools\deploy\deploy_staging.ps1 -RustBlaze out\rust-package\nhl-server\blazeserver-linux-x64

The usual staging deploy (`tools/deploy/staging/deploy.sh`): the Rust Blaze starts in the idle slot, and once healthy
takes new sign-ins while the other slot finishes its matches; unhealthy, it rolls back by itself. Staging keeps its
Python match server (its compose file runs `matchserver.py` in `python:3.12-slim`; switching it means changing that
service's image and command, not done). Check: `docker compose logs blaze-<slot>` has `Hockey Ultimate Team on` and
no `ERROR`; sign in, play a Versus match, an Online Team Play game (a relay), open HUT packs, save a squad. Back:
`deploy_staging.ps1` without `-RustBlaze`; a push to the staging branch (CI) also deploys C# again.

### 3. Production: prepare the server (nothing switches)

The packages, the Blaze build for config checks, and `nhl-rust` (`tools/deploy/rust_switch.sh`) go into
`/opt/nhl/rust`, owned by root. Nothing starts, stops or reloads, and no unit or drop-in is written:

    scp out/rust-package/nhl-server-rust.tar.gz out/rust-package/rinkside-match.tar.gz tools/deploy/rust_switch.sh root@<server>:/tmp/
    ssh root@<server>
    mkdir -p /opt/nhl/rust/blaze && cd /opt/nhl/rust
    install -m 644 /tmp/nhl-server-rust.tar.gz . && install -m 755 /tmp/rust_switch.sh nhl-rust
    tar -xzf nhl-server-rust.tar.gz -C blaze --strip-components=2 --no-same-owner
    tar -xzf /tmp/rinkside-match.tar.gz --strip-components=1 --no-same-owner
    ./nhl-rust check     # the Rust Blaze reads both slots' configs (--check-config: no port, file or database)
    ./nhl-rust status    # what each service runs

After a new Rust build, copy and extract again. Production was prepared so on 2026-11-29 (x86_64, Ubuntu 24.04,
glibc 2.39, PostgreSQL 16 with 33 of its 100 connections used by the C# slot; a Rust slot adds at most 40).

### 4. Production: Blaze

    /opt/nhl/rust/nhl-rust on blaze      # = nhl-blaze-deploy /opt/nhl/rust/nhl-server-rust.tar.gz

The Rust build goes into the idle slot; once its API answers and it reports to the match server, new sign-ins go to it
and the C# slot finishes its matches and exits. Watch `journalctl -u nhl-blaze@<slot> -f`. Back, at once:
`nhl-rust off blaze` (= `nhl-blaze-deploy --rollback`: sign-ins to the other slot and its C# build, which stops
draining if it still runs); later, deploy a C# package (`build_package.ps1`) the same way. The redirector stays C#
(setup.sh installs it from the C# package). After the switch a Blaze release is `build_rust_package.sh`'s package:
deploying `nhl-server.tar.gz` puts C# back in that slot.

### 5. Production: match server, then the bots

    /opt/nhl/rust/nhl-rust on match
    /opt/nhl/rust/nhl-rust on bot
    /opt/nhl/rust/nhl-rust on issues     # needs a rinkside-bot with --issues-only: an older one stays off (back to Python)

Each writes `/etc/systemd/system/<unit>.service.d/rust.conf`: `ExecStart=` emptied, then the unit's own `ExecStart`
with `/usr/bin/python3 /opt/nhl/match/matchserver.py` (or `discordbot.py`) replaced by `/opt/nhl/rust/rinkside-match`
(or `rinkside-bot`), every argument kept, and for the match server `RINKSIDE_WEB_ROOT=/opt/nhl/match/web`. Then it
restarts the unit, and when the Rust one is not up 3 s later it removes the drop-in and restarts Python again (with
the last 20 journal lines). Restarting `nhl-match` ends no match (the tunnel is `nhl-tunnel`); the database files are
the same. `nhlng-roster-meta.xml` sits beside `rinkside-match`, where it reads players' roster saves (GM Connected
custom rosters, `/api/gmc/roster`; without it an upload answers 500); custom rosters live in `gmconnected.db`
(`gmc_custom_rosters`), which both implementations read and write alike. Back: `nhl-rust off match` /
`nhl-rust off bot` / `nhl-rust off issues`. `setup.sh` rewrites the unit files but leaves the drop-ins: after a run that changed a unit's
arguments, `nhl-rust on <service>` again takes the new ones. `MALLOC_ARENA_MAX=2` comes from the unit: to drop it for
Rust (decision below) add `UnsetEnvironment=MALLOC_ARENA_MAX` to the drop-in.

### 6. Production: game tunnel (`nhl-tunnel`), last

    /opt/nhl/rust/nhl-rust on tunnel --now

Restarting the tunnel drops the traffic of matches in progress, so `nhl-rust` refuses without `--now`: run it when none
is running. A Rust tunnel works with a Python api and the reverse. Back: `nhl-rust off tunnel --now`, between matches.

## Decisions before production

- Leave `setup.sh` and `blaze_deploy.sh` as they are (the steps above), or teach `setup.sh` the Rust binaries so the
  drop-ins and the second package go away (then through `tools/deploy/test/slots.sh`). 2026-12-02: left as they are.
- `MALLOC_ARENA_MAX=2` in `nhl-match`: it costs `rinkside-match` about a third of its signed-in throughput, which
  sets its own allocator thresholds ([rust-linux.md](rust-linux.md)); drop it from the Rust drop-in, or keep it for memory.
  2026-12-02: kept (a 2 GB server).
- The server's architecture: production is x86_64 (2026-11-29). A server on ARM (`aarch64`; `tools/deploy/README.md`
  suggests an Oracle Ampere A1 VM) needs an arm64 build, not made or tested: an arm64 machine or container (or a cross
  toolchain), and then the same checks on it as the x64 packages had.
- Keep the C# package of the same release at hand, and the C# slot's build for `--rollback`, until the first real
  matches on the Rust slot look right.
