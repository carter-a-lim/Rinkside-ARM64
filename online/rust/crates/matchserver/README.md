# rinkside-match

A drop-in Rust port of the match server, `online/matchserver/matchserver.py`. It takes the same flags,
answers the same routes with the same JSON, and uses the same SQLite file. The Python source is the spec;
`documentation/servers/matchserver.md` describes it.

Build and run (from `online/rust`; don't build the whole workspace, it has Tauri apps):

    cargo build --release -p rinkside-match
    target/release/rinkside-match --db matchserver.db --http-port 8470

The website files are read from `RINKSIDE_WEB_ROOT`, else `web/` beside the executable, else
`../../../matchserver/web` from the executable (the repo layout of a `target/release` build). The share
cards need `fonts/` and `rinkside.png` there; without them cards are off (as Python without Pillow).

The same build makes `rinkside-bot`, `discordbot.py` as its own service (the `nhl-bot` unit) with the
same flags: `rinkside-bot --match-server http://127.0.0.1:8470 --db matchserver.db --port 8475
--public-url https://<server> --discord-client-id <id> --discord-bot-token-file <file>`. It shares
`discordbot.rs`, `py.rs`, `pyjson.rs` and `log.rs` with the server through `#[path]` modules, so those
four files may use nothing else of the crate. With `--issue-channels` it also files the Discord report
channels as GitHub issues (`issuebot.rs`, `--issues-only` for the `nhl-issues` unit).

## Module layout

There is one module per Python class or file. A **seam** is a module whose struct the router already
calls. Until it is ported, it behaves as Python does with that feature off or not configured.

| Module | Python | State |
|---|---|---|
| `main.rs` | `main()`, `MatchServer` | ported: one-shot commands, wiring, online sampler, `--league-port` listener |
| `cli.rs`, `help.txt` | argparse flags | ported (help text is Python's `--help` at 80 columns) |
| `http.rs` | `BaseHTTPRequestHandler`, `_length`, `_raw_body`, `_chunk_size`, `_too_large` | ported, see "HTTP layer" |
| `handler.rs` | `make_handler` / `_dispatch`, `_user`, `_uploader`, `_server_key`, `_server_post`, `tunnel_lookup`, `main_server_dev` | ported |
| `listings.rs` | `lobbies_raw`, `players_raw`, `online_raw`, `lobby_listing`, `online_listing`, `status_of`, `status_now` | ported |
| `files.rs` | `_static`, `_player_page`, `_rosters`, `_rosters_info`, `_report`, `_desync_trace` | ported |
| `db.rs` | the shared connection + lock | ported (one `Mutex`, never held across `.await`) |
| `accounts.rs` | `Accounts`, `xuid_for` | ported (incl. Discord helpers, `link_main`, admin resets, `refused_names`, XUID collision refusal) |
| `friends.rs` | `Friends` | ported |
| `records.rs` | `Records`, ranks, `name_tag` | ported (incl. `admin_edit`, recount) |
| `presence.rs` | `Presence` | ported (`load` keeps only what the tunnel reads) |
| `chat.rs` | `GlobalChat`, `GameChat` (post-game rooms: `note_games`, `game_post`, `game_after`) | ported |
| `release.rs` | `ReleaseGate`, `parse_version`, tunnelsplit's `PulledGate` (`ReleaseGate::pulled`) | ported |
| `restart.rs` | `RestartWarning` | ported |
| `ratelimit.rs` | `RateLimit` | ported |
| `namefilter.rs` | `namefilter.py` | ported |
| `py.rs`, `pyjson.rs` | Python semantics: `str()`, `int()`, `round()`, float repr, `json.dumps` defaults, `unquote`, `parse_qsl` | helpers |
| `spectate.rs` | `Observers`, `SlotObservers`, `RemoteSpectate`, `RinkFeed`, `clean_batch` | ported (one `Observers` covers both Python classes) |
| `tunnel.rs` | `Tunnel` (UDP), `invite_what`, `_hears` | ported, see "Game tunnel" |
| `tunnelsplit.rs` | `TunnelClient`, `TunnelServer`, `ApiLink`, `_control_handler` | ported, see "Game tunnel" |
| `telemetry.rs` | `telemetry.py` | ported (on by default, as Python) |
| `ticklogs.rs` | `ticklogs.py` | ported |
| `discord_auth.rs` | `DiscordAuth`, `discord_page`, `discord_confirm_page` | ported |
| `discord_pictures.rs` | `DiscordPictures` | ported (a thread) |
| `discordbot.rs` | `discordbot.py` `DiscordBot`, Ed25519 | ported (`ed25519-dalek`'s RFC 8032 check) |
| `discordbot_local.rs` | `LocalBotData` | ported, plus `status()` (see Deviations) |
| `bin/rinkside-bot.rs` | `discordbot.py` `RemoteBotData`, `main` | ported |
| `issuebot.rs` | `discordbot.py` `IssueBot`, `OpenAIJudge`, `RemoteBotData.reporter` | ported (`rinkside-bot` only) |
| `admin.rs` | `AdminList`, `AdminDashboard` | ported |
| `cards.rs` | `PlayerCards` | ported (tiny-skia, ab_glyph, png instead of Pillow) |
| `gmconnected/` | `gmconnected.py`, `Handler._league` | ported: `mod.rs` (service, identity, bodies, tunnel lookups), `routes.rs` (endpoints), `rules.rs` (rosters, players, draft, Team Select), `store.rs` (`Store`, `_Tx`, parsed-league cache), `json.rs` (records as Python holds them) |
| `gmconnected/custom.rs`, `gmconnected/roster.rs`, `gmconnected/template32.rs`, `handler.rs` `gmc_roster` | `gmc_custom.py` (`CustomRosters`), `gmc_roster.py`, the parts of `gmc_template32.py` it uses, `Handler._gmc_roster` | ported, see "GM Connected custom rosters" |
| `gmconnected/delete.rs`, `handler.rs` `gmc_leagues` | `GmConnected.drop_unused`, `_check_unused_later`, `commissioner_leagues`, `delete_league`, `Store.drop_league`, `Handler._gmc_leagues` | ported: `GET /api/gmc/leagues`, `DELETE /api/gmc/leagues/<id>`, the 90-day cleanup at start and daily (`gmc-unused` thread), the `gmc_leagues.advanced` column and its migration (`store.rs`), set by `create` and `tickprocessing/start`. Harness checks `gmc.delete_*` (`gmc.delete_mixed`: each implementation reads the other's advance times and deletes its leagues); unit test of the timer in `delete.rs` |

## Seam contracts

Each seam can be filled without touching other modules. Constructors that return `Option` return `None`
until the module is ported. `main.rs` logs a warning when a configured feature is not ported yet.

- **Tunnel / TunnelClient / TunnelServer**: ported, see "Game tunnel" below.
- **Observers / RinkFeed / Telemetry / TickLogs**: ported, see "Spectating and telemetry" below.
- **DiscordAuth / DiscordPictures / DiscordBot / AdminDashboard / PlayerCards**: ported, see "Discord, admin
  and share cards" below.
- **GmConnected** (`gmconnected/`): ported. The tunnel's seam calls `league_mates(a, b) -> bool` and
  `note_invite(sender, invitee, text) -> Vec<String>` (XUIDs as `i128`, out of range answers false / []); both
  read on the store's own reader connection and never wait for a league request. `status_of` calls
  `in_league(xuid)`. `GmConnected::open(db, template, accounts)` then `restart_for_template()` at startup.

## Discord, admin and share cards

- Every Discord address is built from `--discord-api-base` (default `https://discord.com`), as Python's
  `main()` rewrites its class constants; `rinkside-bot` has no such flag, as `discordbot.py`.
- Blocking work runs under `tokio::task::block_in_place`: Discord's code exchange (`/auth/discord`), the
  confirm (a Discord sign-up hashes a password) and drawing a card. The picture refresh and the bot's
  `setup` (30 s retry) are plain threads.
- Cards: `png(records, name)`, cached 512 by lower-case name under `version(profile)`, 256 Discord
  pictures (`https://cdn.discordapp.com/` only, 4 s, 4 MB, a failed one retried after 10 min), 2 drawn at
  once and 503 "busy; try again in a minute" after a 10 s wait.

Deviations from Python, all deliberate:

- The in-process bot's `/status` answers from the server's own `/api/status`. Python's `LocalBotData` has
  no `status()`, so its in-process `/status` always says "Status unavailable".
- Cards are drawn with tiny-skia and ab_glyph: the same layout, size and content, not Pillow's bytes. Every
  shape is antialiased (Pillow's rounded rectangles aren't), text is unhinted with whole-pixel advances,
  and the name's glow is blurred premultiplied, so it is a little brighter.
- A Discord picture must be a PNG (Discord's `.png` addresses are), at most 4096 px a side. Pillow also
  reads JPEG, WebP and GIF.
- Cards are off when the fonts or the logo can't be read (Python fails each draw with a 500); a missing
  rank picture leaves that rank's card without its badge.
- A signed interaction whose JSON is not an object answers 500 `internal error` in both binaries (the
  Python service drops the connection); a `data` or `options` of the wrong type reads as empty. Only
  Discord can sign, so nobody else reaches these.
- `/api/admin/history?days=nan` is clamped to one hour (Python answers `"days": NaN` and no points).
- `rinkside-bot`: no argparse prefix abbreviations (`--match` for `--match-server`); methods other than POST
  answer 404 JSON (Python: 501 HTML except GET); at most 64 connections at once.
- The issue bot (`issuebot_rig.py --compare` finds no difference from Python 3.12): connection errors and
  unreadable JSON are logged in other words; letters added to Unicode after Python's version count as
  letters; a negative or endless `--issue-interval` is refused at start (Python stops at its first wait);
  a float of 16+ digits in the state file may come back a last digit off (the bot writes 13).

## HTTP layer

`http.rs` is a small HTTP/1.x server on tokio. hyper would answer some malformed requests itself, with
other codes and bodies. These match Python:

- Python's HTML error page for 400/414/431/501/505, sent without a status line when the version wasn't
  parsed yet (HTTP/0.9, as Python does).
- 501 for methods other than GET/POST/DELETE, including HEAD.
- 400 "bad Content-Length" / "bad chunk size", then the connection closes (also when a refusing route's
  drain finds it).
- 413 after draining up to 1 MB.
- 60 s timeout on every read and write.

It differs from Python in these ways:

- An HTTP/1.1 client keeps its connection (keep-alive), and answers say HTTP/1.1. Python answers HTTP/1.0
  and closes after each request. The connection closes when a body wasn't read to its end, after a 413
  or 400 framing error, or when the client asks.
- `Server: nhl-matchserver/1` (Python adds `Python/3.x`).
- `Expect: 100-continue` gets a `100 Continue` (Python ignores it, so curl waits 1 s).
- A 2-word `GET /path` (HTTP/0.9) gets a normal HTTP/1.0 answer; Python sends the body alone.
- `Body::Stream` (the rink's server-sent events): the head without Content-Length, then each piece as
  `Chunks::next` gives it (60 s to write each), then the connection closes. A client hanging up ends
  the stream at once (Python notices at its next write, up to 15 s later).
- The connection's read buffer is 4 KB (a held long-poll or stream keeps it).

## Blocking work and memory

Handlers run on tokio's workers (one a core), where Python gives every request a thread. So:

- **The database lock** (`db.rs`): a `tx` (BEGIN ... COMMIT, its fsyncs: ~6 ms on a VM disk) runs in
  `block_in_place`, and so does a wait for the lock while a `tx` holds it. Before, a few result writes in
  flight parked every worker on the mutex and presence or telemetry posts, which need no database,
  queued behind them: server_posts p50 18 ms against Python's 1.6 (Linux; 10 ms against 2.8 on
  Windows). A wait behind a read (µs, e.g. the sign-in cache every signed-in request checks) stays on
  the worker: handing every contended lock off cost signed_in 13 % of its throughput. The lock and the
  SQLite settings are Python's (one lock for every table, default journal and `synchronous`).
- **scrypt** (`accounts.rs` `hash_password`): at most one hash a core runs, the rest wait. Each is
  16 MB; RustCrypto's (no SIMD) is a little faster than OpenSSL's that Python uses (33 vs 35 ms one at
  a time, 37 vs 43 four at a time, Linux) and byte-identical.
- **glibc** (`main.rs`): the mmap threshold is fixed at 4 MB and the trim threshold at 8 MB. glibc's
  own adjustment raises the mmap threshold to the largest block freed, after which every scrypt buffer
  stayed in its thread's arena: 48 sign-ins at once left 1.7 GB resident (300 MB with
  `MALLOC_ARENA_MAX=2`, as the `nhl-match` unit runs); now about 200 MB either way.
- `MALLOC_ARENA_MAX=2` itself costs this server CPU under many threads (signed_in about 2x the CPU a
  request of the default arenas, about Python's), for less memory. Measurements:
  `documentation/servers/rust-linux.md`, "Performance gaps on Linux".

## Game tunnel

`tunnel.rs` is `class Tunnel` (packet kinds 1-15, the XUID holder rules, limits, sweep, voice) as
`UdpTunnel`. `--role all` binds it at startup and starts it once `App` exists (`App` implements
`tunnel::Lookups`: tickets, friends, GM Connected through `App::gmc`, the release gate). `--role tunnel`
(`tunnelsplit::run_tunnel`) gives it `ApiLink` as its `Lookups`, a `Presence` loaded every 2 s from the
api, `ReleaseGate::pulled()`, and a control HTTP. `--role api` uses `TunnelClient`.

Threads, not tokio, on the UDP side: one thread does a blocking `recv_from` and handles the datagram
right there, so nothing sits between the kernel and the forwarding (no wakeup of another task, no
channel). Each datagram takes the state lock once, writes its answer into two buffers the thread reuses
(the bytes and the endpoints to send them to), lets go of the lock, then sends. DATA and VOICE allocate
nothing per packet; no lock is held across a send or a lookup. Lookups run after the lock is let go:
inline (`--role all`, as Python: a ticket is checked before WELCOME goes out) or on 4 lookup threads
(`--role tunnel`, bounded by `TUNNEL_MAX_PENDING` / `TUNNEL_PENDING_EACH`). The control HTTP is a
thread per connection (HTTP/1.0, closed after the answer, as Python's `BaseHTTPRequestHandler`).

Differences from Python:

- A verified game's XUID is stored when its ticket is checked; Python asks `Accounts.xuid(name)` again
  (once per voice frame). The same number, unless a tunnel process missed a rename's `/renamed`.
- A lookup that fails in `--role all` (a database error) still lets WELCOME go out; Python's exception
  ends the datagram before it.
- A panic in one datagram or lookup is logged and the tunnel goes on (Python's `except Exception`); a
  lock its holder panicked in stays usable.
- VOICE-JOIN under a game id the player's Blaze game can't be sent as (0, negative, past u64) answers
  status 2; Python's `struct.pack` raises and answers nothing. A roster lists at most 255 players.
- Control HTTP: at most 64 connections at once (past it a connection is closed unanswered), request
  head at most 64 KiB, a negative `Content-Length` is 400 "bad body" (Python reads to the end), and
  methods other than GET/POST get a JSON 501 (Python's HTML page).
- `Presence::load` reads a snapshot leniently (a malformed slot or game is skipped; Python fails the
  whole pull and keeps the old copy). `TunnelClient` reads a tunnel state missing a key as empty
  (Python's request 500s).
- `ApiLink` and `TunnelClient` keep connections open between calls (ureq's pool); `TunnelClient`'s
  calls run in `block_in_place` so a slow tunnel doesn't stall other requests on that tokio worker.

## Spectating and telemetry

- `Observers`: a poll thread per Blaze slot (ureq, 5 s timeout, at most 16 MB read), every
  `WATCHERS_POLL` 5 s while `Presence::any_games` (that slot's, with slots); a list older than 20 s is
  dropped; with slots, `can_watch` is false on a draining slot.
- `RinkFeed`: batches are checked by `clean_batch`, encoded once as their whole event and kept 90 per
  game (64 games, idle after 90 s). A stream is a `RinkStream` (`http::Chunks`) on the connection's own
  task: it sleeps on its game's `Notify` until a batch, its due time (the game's spectator delay) or the
  15 s heartbeat; 4 h at most; 200 streams, 8 per viewer address (`_ip`).
- `Telemetry`: JSONL lines are written as `json.dumps(o, separators=(",", ":"))` (`telemetry::compact`),
  byte for byte Python's on Linux. The day's file is kept open (Python opens it per write).
- `TickLogs`: a bad or missing `--node-keys` file stops the server, without echoing the line.

Deviations from Python, all on inputs no sender produces:

- Integers past 64 bits read as floats (serde_json): such a `game`/`ts`/`slot`/`t` is refused, and a
  bare `-0` is stored as `-0.0`. Python keeps them exact.
- A body with NaN/Infinity is invalid JSON: Python reads a rink batch or netstats with them (and drops
  the values); here they are 400. Telemetry lines with them are refused in both.
- Python answers 500 (TypeError) for a telemetry line whose `kind` is a list or object and a rink sample
  whose `players` is a number; both are refused here (rejected / 400).
- `?offset=` of 2^63 or more on `/api/ticklog` is 400 here (Python: 403, or 500 past 2^64).
- Python on Windows writes the JSONL files with CRLF (text mode); here always LF, as Python on Linux.

## GM Connected custom rosters

`GET/POST/DELETE /api/gmc/roster` (`handler.rs` `gmc_roster`, as `_gmc_roster`: the body read first, 404 when
GM Connected is off, uploads limited as `gmcroster`, persona `xuid_for(name)`), `gmconnected/custom.rs`
(`CustomRosters`: the `gmc_custom_rosters` table, the one-entry parsed cache dropped after 600 s idle by the
`gmc-template` thread), `gmconnected/roster.rs` (`read_roster`, `overlay`, `keep_best`, `relabelled`) and
`gmconnected/template32.rs` (what `overlay` uses of `gmc_template32.py`: `exhibition`, `player_record`,
`roster_from_rows`, `roster_of`, `dress`, `lineup`, `lines_ok`, `team_salary`, `check`). Template choice: `template_for(me)` in Team Select's routes, the custom
template and fix `ahlrights` in `create`.

- The roster database is read with the data tools' port of `gmc_template.py` (`rinkside-datatools` as a
  library, without its default `cli` feature: no stock zlib or tempfile here): `load_bytes`, `bio_of`,
  `skater_of`, `goalie_of` (fallible: a missing field is an error, not an exit) and `roster_xbox::check`.
- `nhlng-roster-meta.xml` is found beside the binary, else in the source tree's `tools/content/data` (the package
  ships it beside `rinkside-match`).
- Which league player a roster player is: `Matcher` in `roster.rs`, as `gmc_roster.Matcher` (by id when that
  league player has his name or birth date, else by name; `taken_twin`, `roster_ids`). Players are indices in
  the template's player list where Python keys `taken` on `id(p)`; names and births are read from the records as
  they are at each call, as Python does. `plain` is NFKD (the `unicode-normalization` crate) with what has no
  ASCII form dropped, then lower case and `[a-z0-9]`: Python's `unicodedata` may be of another Unicode version,
  which matters only for characters added since.
- A stored template is the same JSON text as Python's for the same official template and save (harness checks
  `gmc.custom_roster_mixed`, on a real PS3 save and a synthetic one, and `gmc.custom_roster_mixed_names`, the
  real save against a template of its own players under other ids, under each other's ids, renamed or
  namesakes), so either implementation reads the other's rows. Unit tests: `roster_tests.rs`
  (test_gmc_roster.py's OverlayTest and ReadRosterTest).

Deviations, all on files no game writes (an intact wrapper around a damaged database):

- A database that can't be read is always 400 "the roster save could not be read (...)", the reason in Rust's
  words (Python: some of these fail with a 500, `struct.error`, and gives zlib's own message).
- The database may unpack to 256 MB at most (Python has no limit).
- A file with the magic but under 0x2C bytes is "file CRC mismatch" (Python: a 500 under 20 bytes), and one of
  0x28-0x2B bytes with a matching file CRC also, where Python says "section CRC mismatch" (`roster_xbox::check`).
