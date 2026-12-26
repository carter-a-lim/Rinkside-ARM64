# Rust port: old vs new benchmarks (official, 2026-11-28)

The final speed, CPU and memory comparison of the Rust ports against the servers and tools they replace: match server
(Python), Zamboni relay (C#), data tools (Python) and Blaze (C#). Earlier numbers in the per-area pages were taken while
other builds ran and are marked provisional; these supersede them.

## How they were taken

- One PC: Intel i7-8700K (6 cores / 12 threads), 48 GB, Windows 11. Linux runs are Docker `rust:1` (Debian 13, glibc
  2.41) on the same PC, through WSL2. Rust 1.99 (1.99.1 in the container) release builds of `rust-port` 3aa8fde; the C# servers are .NET 8 release
  builds; Python 3.12 on Windows, Debian's 3.13 in the Linux container.
- Nothing else ran: no agents, no builds. Benches ran one after another, each old then new. The machine's own CPU
  average during each step was 2-13 % (most of it the bench's own client), and every report records other processes' CPU
  per workload; no workload saw others above 10 %.
- Medians of 3 runs per workload. Each harness drives the server only from the outside (sockets, HTTP, files), so the
  old and new servers get the same load.
- Ratios are Rust / old: below 1.00x is less (better for time, CPU and memory), above 1.00x is more (better for
  throughput).
- The match server load is closed-loop: a faster server answers more requests in the same 10 s, so its total CPU goes
  up. Compare CPU per 1000 requests, not total CPU.

Driver: one PowerShell script runs every step below with a timeout and logs machine CPU every 15 s (kept outside the
repo). The steps are the harness commands in [testing-and-rigs.md](../workflows/testing-and-rigs.md):

```
rinkside-match-harness bench --impl python|rust --out <dir>          # then: compare A/bench.json B/bench.json
rinkside-relay-harness bench --exe <relay> --runs 3 --seconds 20 --matches 4 --label csharp|rust
datatools-golden --runs 3 --generated generated/default
rinkside-blaze-harness bench --games|--relayed|--db|--db --hut --clients 50,200 --runs 3 --impl csharp|rust --blaze <exe>
```

Linux: the same match and relay commands in `rust:1`, with the match data on the `rs-linux-bench` volume and
`RINKSIDE_WEB_ROOT` set (see "Linux" in testing-and-rigs.md). Baselines are in each harness's `baselines/` folder, named
`<impl>[-<mode>]-<os>-2026-11-28.json` (Blaze has a mode; data tools are only in the table below); the harness files still carry `"provisional": true` because the driver did not pass
`--final`.

## Verdict

| Part | Speed | CPU | Memory | Correctness |
|---|---|---|---|---|
| Match server | public reads 10.5x (Windows) / 12.3x (Linux), signed-in 3.4x / 3.1x, logins 1.5x / 0.90x | 0.16-0.94x per request | 0.07-0.88x | 143/143 Linux, 142 + 1 skip Windows |
| Relay | same latency (set by the 30 Hz tick); 5x steadier ticks on Windows | 0.16-0.31x Windows, 0.06x Linux | 0.14x / 0.05x working set | 23/23 both |
| Data tools | 1.5-37x faster | same ratio (single-threaded) | 0.3-1.2x | 12/12 byte-identical |
| Blaze | 4.6-8.4x sign-ins/s, sign-in p99 0.06-0.70x | 0.01-0.64x | 0.09-0.44x | 0 errors vs C#'s join, HUT and 500-client failures |

## Match server (Python -> Rust)

### Windows

| Workload | Metric | Python | Rust | Rust/old |
|---|---|---|---|---|
| startup | seconds | 2.66 | 0.52 | 0.19x |
| idle (10 s) | private / working set MB | 33.4 / 44.4 | 4.1 / 10.4 | 0.12x / 0.23x |
| public_reads | req/s | 306 | 3218 | 10.5x |
| | p50 / p99 ms | 21.4 / 135 | 2.4 / 11.5 | 0.11x / 0.08x |
| | CPU s per 1000 req | 3.90 | 0.74 | 0.19x |
| | peak working set MB | 60.5 | 19.2 | 0.32x |
| signed_in | req/s | 945 | 3208 | 3.40x |
| | p50 / p99 ms | 13.7 / 57.1 | 4.3 / 12.8 | 0.31x / 0.22x |
| | CPU s per 1000 req | 1.44 | 0.93 | 0.65x |
| | peak working set MB | 53.3 | 21.5 | 0.40x |
| server_posts | req/s | 472 | 538 | 1.14x |
| | p50 / p99 ms | 1.82 / 116 | 0.72 / 108 | 0.39x / 0.92x |
| | CPU s per 1000 req | 1.46 | 0.81 | 0.55x |
| | peak working set MB | 47.3 | 15.8 | 0.33x |
| register_login (login) | logins/s | 56 | 84 | 1.50x |
| | p50 / p99 ms | 66 / 102 | 46 / 57 | 0.69x / 0.56x |
| | CPU s per 1000 | 62.8 | 33.6 | 0.54x |
| | peak working set MB | 104 | 75.6 | 0.72x |
| tunnel_data (12000 pkt/s) | p50 / p99 ms | 0.43 / 0.86 | 0.32 / 0.61 | 0.75x / 0.71x |
| | CPU s per 1000 pkt | 0.025 | 0.018 | 0.69x |
| | peak working set MB, drops | 44.6, 0 % | 10.9, 0 % | 0.24x |
| voice_fanout (8 players) | p50 / p99 ms | 0.51 / 1.21 | 0.34 / 0.94 | 0.66x / 0.78x |
| | CPU s per 1000 pkt | 0.025 | 0.017 | 0.67x |
| rink_streams_200 | KB per open stream | 35.1 | 9.1 | 0.26x |
| spectate_polls_400 | KB per held poll | 39.7 | 9.5 | 0.24x |

Logins are bound by scrypt (n=2^14), which both run at the same cost; Rust runs one hash per core in parallel.

### Linux (Docker, `MALLOC_ARENA_MAX=2` as in production, Python 3.13)

| Workload | Metric | Python | Rust | Rust/old |
|---|---|---|---|---|
| startup | seconds | 0.66 | 0.06 | 0.09x |
| idle (10 s) | private / working set MB | 28.2 / 41.4 | 7.0 / 14.5 | 0.25x / 0.35x |
| public_reads | req/s | 304 | 3747 | 12.3x |
| | p50 / p99 ms | 42.6 / 137 | 4.0 / 12.3 | 0.09x / 0.09x |
| | CPU s per 1000 req | 3.80 | 0.61 | 0.16x |
| | peak working set MB | 53.8 | 47.1 | 0.88x |
| signed_in | req/s | 748 | 2283 | 3.05x |
| | p50 / p99 ms | 20.5 / 46.7 | 5.9 / 18.8 | 0.29x / 0.40x |
| | CPU s per 1000 req | 1.63 | 1.53 | 0.94x |
| | peak working set MB | 47.2 | 21.0 | 0.44x |
| server_posts | req/s | 364 | 345 | **0.95x** |
| | p50 / p99 ms | 1.37 / 155 | 0.49 / 183 | 0.35x / **1.18x** |
| | CPU s per 1000 req | 1.00 | 0.54 | 0.54x |
| | peak working set MB | 42.8 | 16.9 | 0.39x |
| register_login (login) | logins/s | 66 | 59 | **0.90x** |
| | p50 / p99 ms | 56 / 75 | 66 / 93 | **1.18x / 1.25x** |
| | CPU s per 1000 | 42.5 | 37.3 | 0.88x |
| | peak working set MB | 121 | 78.8 | 0.65x |
| tunnel_data (12000 pkt/s) | p50 / p99 ms | 0.47 / 0.95 | 0.34 / 0.70 | 0.73x / 0.74x |
| | CPU s per 1000 pkt | 0.032 | 0.023 | 0.71x |
| | peak working set MB, drops | 41.5, 0 % | 14.8, 0 % | 0.36x |
| voice_fanout (8 players) | p50 / p99 ms | 0.96 / 2.16 | 0.67 / 1.42 | 0.69x / 0.66x |
| | CPU s per 1000 pkt | 0.033 | 0.023 | 0.68x |
| rink_streams_200 | KB per open stream | 20.0 | 4.5 | 0.23x |
| spectate_polls_400 | KB per held poll | 24.8 | 1.7 | 0.07x |

Two Linux rows were worse in Rust in this run; both are fixed (section "After the fixes" below):
- **Logins: 10 % fewer per second**, and **server_posts: 5 % fewer req/s and a 1.18x p99.** Cause, measured: the
  bundled SQLite syncs each commit with `fsync`, Python's with `fdatasync` (8-9 ms against 6.6 ms a commit), and logins
  and posts queue on those commits. Not the mmap threshold, which was the first guess.

Both write to SQLite on the Docker volume. The container saw 23.4 GB of the PC's RAM (the WSL2 limit).

## Relay (C# ZamboniDedicated -> rinkside-relay)

4 matches at once, 20 s a run, median of 3. Input-to-round latency is set by the 30 Hz tick (a round waits up to one tick
for inputs), so equal latency is the expected result; CPU, memory and tick steadiness are what the port changes.

| OS | Players | CPU % of one core | Peak working set MB | Peak private MB | Input->round p50 / p99 ms | Tick jitter sd ms | Startup ms |
|---|---|---|---|---|---|---|---|
| Windows | 2 | 7.39 -> 1.40 | 168 -> 25.2 | 57.1 -> 4.7 | 17.4 / 33.7 -> 18.6 / 33.7 | 4.81 -> 0.92 | 123 -> 8 |
| Windows | 3 | 6.84 -> 1.09 | 180 -> 25.3 | 67.3 -> 4.7 | 16.2 / 34.5 -> 17.8 / 33.7 | 4.91 -> 0.89 | 123 -> 8 |
| Windows | 6 | 8.32 -> 2.57 | 184 -> 25.3 | 70.9 -> 4.8 | 18.2 / 33.1 -> 17.3 / 33.5 | 5.08 -> 1.02 | 123 -> 8 |
| Linux | 2 | 13.4 -> 0.75 | 217 -> 12.5 | 44.3 -> 1.3 | 17.5 / 34.5 -> 17.4 / 33.5 | 0.61 -> 0.71 | 132 -> 1 |
| Linux | 3 | 16.7 -> 1.00 | 230 -> 12.7 | 55.2 -> 1.3 | 17.5 / 33.5 -> 17.4 / 33.4 | 0.62 -> 0.74 | 132 -> 1 |
| Linux | 6 | 26.1 -> 1.59 | 246 -> 12.7 | 70.6 -> 1.4 | 17.5 / 33.5 -> 17.4 / 33.4 | 0.57 -> 0.68 | 136 -> 1 |

On Linux the Rust relay's ticks are about 0.1 ms less steady (sd 0.7 vs 0.6 ms); both are well under a millisecond.

## Data tools (Python -> rinkside-data)

All 12 outputs byte-identical. Median of 3, Windows.

| Tool | Python s | Rust s | Speed-up | Python peak MB | Rust peak MB |
|---|---|---|---|---|---|
| make_branding_wordmark | 4.835 | 0.132 | 36.6x | 55.3 | 27.3 |
| roster_xbox_export | 0.472 | 0.015 | 31.1x | 21.4 | 9.2 |
| roster_xbox_install | 0.499 | 0.020 | 24.7x | 21.4 | 9.5 |
| ui_patch | 8.936 | 0.428 | 20.9x | 37.2 | 12.7 |
| roster_pack | 4.728 | 0.297 | 15.9x | 34.3 | 19.4 |
| gmc_template | 1.601 | 0.169 | 9.5x | 99.2 | 85.1 |
| art_pack | 11.962 | 3.134 | 3.8x | 50.4 | 34.1 |
| tunables_build_schema | 0.407 | 0.109 | 3.7x | 46.5 | 43.4 |
| gen_import_trace | 0.112 | 0.038 | 2.9x | 20.6 | 9.0 |
| tunables_merge_refined | 0.279 | 0.133 | 2.1x | 50.7 | 38.9 |
| tunables_emit_runtime | 0.121 | 0.078 | 1.5x | 38.6 | 33.2 |
| tunables_prep_chunks | 0.281 | 0.183 | 1.5x | 36.5 | 44.8 |

CPU seconds track wall seconds for both (single-threaded tools). tunables_prep_chunks was the only tool using more memory in Rust (44.8 MB, table above); after reading its JSON entry by entry it peaks at 33.4 MB in a rerun on a busy machine (to be rerun quiet).

## Blaze (C# -> rinkside-blaze), Windows

Median of 3 runs at each client count. Errors are the median run's count; C#'s are the bugs listed in
[blaze-rust-port.md](blaze-rust-port.md) (the game id race with the DB off, the HUT 200-client failures, thread pool
starvation at 500).
"Games s" is how long the games phase took; the harness gives up waiting at 30 s, which is where C# ends whenever a
client's join fails.

### Games (sign-in then matchmaking, peer-hosted, DB off)

| Clients | Sign-ins/s | Sign-in p99 ms | Games done | Games s | Errors | Server CPU in games ms | Peak private MB |
|---|---|---|---|---|---|---|---|
| 50 | 354 -> 2526 | 88.4 -> 5.6 | 48 -> 50 | 30.1 -> 2.5 | 2 -> 0 | 1390 -> 0 | 36.1 -> 6.1 |
| 200 | 672 -> 3956 | 124 -> 31.8 | 188 -> 200 | 30.1 -> 2.4 | 12 -> 0 | 2578 -> 15 | 41.7 -> 13.9 |
| 500 | 470 -> 3672 | 129 -> 90.2 | 492 -> 500 | 30.2 -> 2.4 | 8 -> 0 | 4484 -> 218 | 55.2 -> 24.1 |

Idle: working set 81.9 -> 7.6 MB, private 24.9 -> 1.9 MB. Startup 0.59 -> 0.53 s.

### Relayed (each game gets a relay child)

| Clients | Sign-ins/s | Sign-in p99 ms | Games done | Games s | Errors | Server CPU in games ms | Peak private MB |
|---|---|---|---|---|---|---|---|
| 50 | 344 -> 2586 | 89.9 -> 5.3 | 46 -> 50 | 30.4 -> 2.5 | 4 -> 0 | 2328 -> 140 | 54.8 -> 9.9 |
| 200 | 687 -> 3363 | 123 -> 28.2 | 194 -> 200 | 38.2 -> 2.5 | 6 -> 0 | 5500 -> 546 | 84.8 -> 25.3 |
| 500 | 477 -> 4020 | 129 -> 90.0 | 0 -> 500 | 30.0 -> 2.9 | 500 -> 0 | 4234 -> 2234 | 145 -> 47.4 |

At 500 clients C# stalls (ping p99 288 ms against 0.24 ms) and no game completes.

### Database on (Postgres 16 in Docker; sign-in, settings, clubs)

| Clients | Sign-ins/s | Sign-in p99 ms | Club list p50 ms | Server CPU in sign-in ms | Peak private MB | Ping p99 ms |
|---|---|---|---|---|---|---|
| 50 | 123 -> 725 | 135 -> 33.3 | 67.3 -> 10.0 | 1421 -> 218 | 42.9 -> 8.5 | 0.49 -> 0.22 |
| 200 | 192 -> 937 | 511 -> 80.4 | 108 -> 48.8 | 5031 -> 140 | 47.7 -> 14.2 | 0.94 -> 0.22 |
| 500 | 182 -> 1136 | 481 -> 160 | 201 -> 178 | 10625 -> 531 | 62.9 -> 24.9 | 144 -> 0.28 |

### Ultimate Team (DB on; starter pack, store packs, squads)

| Clients | Sign-ins/s | HUT phase s | HUT server CPU ms | HUT peak private MB | Store pack p50 ms | Starter pack p50 ms | Errors |
|---|---|---|---|---|---|---|---|
| 50 | 112 -> 715 | 2.0 -> 1.4 | 4218 -> 1187 | 53.6 -> 9.4 | 236 -> 189 | 714 -> 588 | 0 -> 0 |
| 200 | 201 -> 932 | 21.0 -> 5.1 | 7593 -> 3875 | 64.7 -> 14.9 | 302 -> 727 | 966 -> 2034 | 127 -> 0 |

At 200 clients Rust gets every client through in a quarter of the time, but each pack step takes about twice as long.
Pack opening is bound by PostgreSQL on both (an `ORDER BY random()` roll over fcc_playercards per card): with Rust all
200 clients roll at once (other processes, mostly PostgreSQL, averaged 80 % of the machine in that phase), while C#
failed 127 of them early (ERR_SYSTEM on getDeckInfo / gamerSetInfo), so fewer clients competed for the database.

## After the fixes (rerun 2026-11-29)

Every place Rust was worse above was fixed and measured again: the same commands, one at a time, old then new, on
`rust-port` 29f28cbc (before master's HUT rules were ported: their speed is not measured). Other processes used 2-4 %
of the machine in the Linux match runs and 7-18 % in the data tools runs. Raw output: `out\official-2026-11-29\`.
"Old" and "Rust after" are this rerun's (each pair run back to back); "Rust before" is the run above.

| Where | Fix | Old | Rust before | Rust after |
|---|---|---|---|---|
| Linux server_posts req/s | SQLite built with `fdatasync` (`.cargo/config.toml`), as Python's system SQLite | 348 | 345 | **444** (1.28x) |
| Linux server_posts p50 / p99 ms | same | 1.39 / 162 | 0.49 / 183 | **0.52 / 130** (0.37x / 0.80x) |
| Linux logins/s, p50 ms | same | 69, 56.2 | 59, 66 | **69, 55.9** (1.01x, 0.99x) |
| Linux login p99 ms | same | 72 | 93 | 81 (1.12x: one of 60 logins; it moves 72-84 between runs) |
| Relay tick jitter sd ms, Linux 2 / 3 / 6 players | the default loop sleeps the exact time left, not whole ms | 0.64 / 0.62 / 0.53 | 0.71 / 0.74 / 0.68 | **0.38 / 0.35 / 0.34** |
| Relay input->round p50 ms, Windows 2 / 3 / 6 | same | 18.1 / 18.3 / 17.7 | 18.6 / 17.8 / 17.3 | **17.8 / 17.8 / 17.8** |
| `tunables_prep_chunks` peak MB | schema and catalog read entry by entry, only the fields used | 36.7 | 44.8 | **33.4** |
| HUT starter pack p50 ms, 50 / 200 clients | card tables in memory, a pack's writes on one connection, 32 transaction connections | 721 / 2664 | 588 / 2034 | **161 / 320** |
| HUT store pack p50 ms, 50 / 200 clients | same | 243 / 857 | 189 / 727 | **60 / 261** |

C# got all 200 HUT clients through this time (0 errors), so the 200-client row compares like with like. The rest of
the HUT run: phase 7.3 -> 2.3 s and server CPU 17.4 -> 1.8 s at 200 clients; at 50 clients 2.2 -> 0.7 s.

**Worse after that rerun** (fixed below): HUT squad steps. Load squad p50 50.5 -> 67.3 ms at 50 clients (1.33x) and
190 -> 199 ms at 200, p99 232 -> 368 ms; save squad p50 44.6 -> 52.9 ms at 200 (1.19x), p99 73.7 -> 97.4 ms.
Database-on sign-in, settings and clubs stay ahead of C# at 50, 200 and 500 clients.

### HUT squad steps (2026-11-29, afternoon)

Two causes, each measured by changing it alone (`bench --db --hut --clients 50,200 --runs 3 --idle-secs 5`, C# then Rust
back to back on master 144d7aa1 plus the fixes; PostgreSQL and the other processes used 68-83 % of the machine in the
HUT phase on both; raw output `out\hut-fix\bench-*`):

- **One query at a time.** squadLoad waited for eight round trips in a row (the squad, its players, the four active
  kit, logo and stadium lists, the manager card, the club's name); C# waits for five (it runs the four lists at once).
  Rust now runs everything after the squad's row at once, with the club's name beside the squad: two in a row.
  squadLoad at 50 clients 49.0 -> 29.8 ms p50, 94.3 -> 41.9 ms p99.
- **Too few shared connections.** A query waits behind the ones before it on its connection (PostgreSQL runs a
  connection's queries one after another). 16 shared connections instead of 8, and 24 for transactions instead of 32
  (two slots still hold at most 80 of PostgreSQL's 100): at 200 clients squadSave p50 73.8 -> 51.9 ms and getDeckInfo
  454 -> 278 ms; packs about 5-15 % slower.

| p50 / p99 ms | C# | Rust before | Rust after |
|---|---|---|---|
| squadLoad, 50 / 200 clients | 42.6 / 81.2, 189 / 230 | 49.0 / 94.3, 110 / 245 | **26.0 / 44.8, 64.1 / 128** |
| squadSave, 50 / 200 clients | 22.0 / 51.4, 78.7 / 102 | 22.8 / 43.3, 63.0 / 134 | 24.8 / 41.8, **51.9** / 128 |
| getDeckInfo p50, 50 / 200 | 289, 447 | 104, 464 | **85.1, 278** |
| starter pack, store pack p50 at 200 | 2511, 903 | 218, 186 | 232, 220 |
| HUT phase s, 50 / 200 | 2.3, 7.2 | 0.6, 1.8 | **0.5, 1.6** |

Still worse than C# then: squadSave's p99 at 200 clients (128 against 102 ms); fixed in the evening, below. One of
C#'s three 200-client runs failed 112 clients again (its medians include that run).

### HUT: what PostgreSQL spends its time on (2026-11-29, evening)

Measured, not guessed: `$env:RINKSIDE_PG_PROFILE = "1"` (pg_stat_statements in the bench's PostgreSQL, see
testing-and-rigs.md) and `pg_stat_activity` wait events sampled every 20 ms during a 200-client run.

- **Planning was half of PostgreSQL's time** (3.4 of 6.5 s in the HUT phase): every statement went as an unnamed one,
  parsed and planned on every call (Npgsql does the same). Each connection now prepares a statement once and keeps it
  by its SQL text (`db::prepared`): 6.5 -> 3.7 s, planning 3.4 -> 1.1 s (the rest is each connection's first calls, as a
  bench run's server is new).
- **A write's commit waits for its WAL flush**: 59 % of active backends' samples were `LWLock:WALWrite` or
  `IO:WALSync`, against 36 % on CPU. A flush itself is fast here (`pg_test_fsync`: fdatasync 1.4 ms); the cost is that
  a write on a shared connection holds every query queued behind it until its flush. squadLoad rewrote every squad's
  active flag on each load (C# too): it now writes only a flag that changes, so loading the active squad writes
  nothing. Independent writes run at once (their commits share a flush): getDeckInfo's reads in three rounds instead
  of a dozen in a row, the club's first general info and its version bump together, the starting credits' claim with
  its first-club test in one statement. squadSave reads the club's coach in the same statement as the save (one round
  trip, not two).
- **A pack's cards in one statement** instead of one INSERT each (8800 statements for 200 clients): its own effect on
  PostgreSQL's time was small, but the starter pack (32 cards) went 168-227 -> 104-145 ms p50 over six runs each.
- Not worth it: turning `synchronous_commit` off (PostgreSQL's setting) made the phase no faster (1.32 s), so it stays
  on; the per-pack `hut_static_files` read (3 % of the time; it keeps a pack off a card set the other slot replaced).
- The bench's other cost is this machine's: during the HUT phase the Docker VM used 3.6-4.6 cores but the PostgreSQL
  container only about 1.8 CPU s over a whole run; the rest is Docker Desktop forwarding every packet between Windows
  and the container. Both servers pay it per round trip; on a server PostgreSQL is local.

Same machine, same bench (`--clients 50,200 --runs 3 --idle-secs 5`); C# from the afternoon's run (a rerun failed 200
and 39 of its 200 clients in two of three runs: ERR_SYSTEM on getDeckInfo, findClubs), Rust identical binaries vary
about +-20 % from run to run:

| p50 / p99 ms | C# | Rust afternoon | Rust evening |
|---|---|---|---|
| squadLoad, 50 / 200 clients | 42.6 / 81.2, 189 / 230 | 26.0 / 44.8, 64.1 / 128 | **23.4 / 43.4, 24.3 / 79.3** |
| squadSave, 50 / 200 clients | 22.0 / 51.4, 78.7 / 102 | 24.8 / 41.8, 51.9 / 128 | **12.7 / 27.9, 14.0 / 54.7** |
| getDeckInfo p50, 50 / 200 | 289, 447 | 85.1, 278 | **74.9, 235** |
| starter pack, store pack p50 at 200 | 2511, 903 | 232, 220 | **121, 128** |
| HUT phase s, 50 / 200 | 2.3, 7.2 | 0.5, 1.6 | **0.4, 1.1** |

Every HUT step is now ahead of C# at both sizes, p99 included. Checks: Blaze `conformance --db` 399/399, `dbcompat`
C# <-> Rust 80/80.

## 10,000 players at once (2026-12-26)

Ryzen 7950X3D, WSL (Ubuntu 22.04), servers and harness on separate cores, all over loopback, so without a network card's cost.

Playing: `rinkside-relay-harness bench --hosted --pump-ms 8 --players 2 --matches n --seconds 8`.

| 1v1 matches | Relay cores given | CPU used (cores) | Private memory | Tick p50 / p99 ms | Inputs late for their tick |
|---|---|---|---|---|---|
| 500 | 4 | 0.27 | 21 MB | 33.39 / 33.47 | 0.05 % |
| 2,000 | 2 | 1.05 | 25 MB | | 0.07 % |
| 5,000 | 4 | 3.37 | 59 MB | 33.37 / 62.2 | 0.42 % |
| 5,000 | 6 | 3.22 | 68 MB | 33.39 / 38.6 | 0.14 % |

5,000 matches are 643,000 packets a second. On four cores they are carried, but with too little room: some ticks come late.

Signing in and starting 5,000 matches: `rinkside-blaze-harness bench --db --clients 10000 --dedicated`, Blaze and its relays on four
cores. All 10,000 signed in (2,600 a second) and played on a relay, no error in two runs; join p99 1.8 s; Blaze 560 MB at its peak.
Three things failed or slowed it before: a club's online count walked every player online, the provider's own port dropped
connections, and a third search could take a pair's second seat (that one also with few players).

## Caveats

- The harness's own client runs on the same PC. For the fastest workloads (public_reads, signed_in) the Rust match
  server is fast enough that the harness uses more CPU than the server does.
- Blaze `--games` at 500 clients: one Rust run of three had 10 errors, all `os error 10055` on the harness's own
  redirect connect (Windows ran out of client socket buffers late in the series). The server logged nothing; the median
  run had 0.
- Production runs the match server with `MALLOC_ARENA_MAX=2`, which the Linux bench applies; it costs the Rust server
  about a third of its signed_in rate (see [rust-linux.md](rust-linux.md)).
