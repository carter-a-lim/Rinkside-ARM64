# Match server (online/matchserver)

The match server is RinkSide's web/API side of "online": accounts, sign-in, game tickets, ranked results and ratings,
friends, presence, global chat, the leaderboard website, the admin dashboard, Discord sign-in and bot, spectating
(Watch) plumbing, and the UDP game tunnel with voice. It is Python 3.10+ standard library only (Pillow is optional,
for profile share pictures). It lives in `online/matchserver/` (main file `matchserver.py`, ~4500 lines) and talks to
the Blaze server (`online/blazeserver`, see [blaze.md](blaze.md)) over HTTP with a shared server key. The GM Connected
league service (`gmconnected.py`) is mounted into the same HTTP server but is documented separately in
[../online/gm-connected.md](../online/gm-connected.md).

Related: [blaze.md](blaze.md), [zamboni.md](zamboni.md), [../online/client-online.md](../online/client-online.md),
[../online/spectating.md](../online/spectating.md), [../launcher-and-release.md](../launcher-and-release.md),
[../workflows/deploy-and-operations.md](../workflows/deploy-and-operations.md),
[../workflows/testing-and-rigs.md](../workflows/testing-and-rigs.md), [../architecture.md](../architecture.md).

## Where is ...

| Concept or task | File and symbol |
|---|---|
| Whole HTTP API (one big if/elif chain) | `matchserver.py`, `make_handler` -> `Handler._dispatch` |
| Protocol notes for every route (docstring) | top of `matchserver.py` (module docstring) |
| Accounts, sessions, passwords, rename, roles, verified badge, game tickets | `matchserver.py`, class `Accounts` |
| Rate limiting (sliding window) | `RateLimit` (instances in `Accounts`, `make_handler`, `DiscordAuth`, `GlobalChat`) |
| Username rules and swearing filter | `namefilter.py`: `USERNAME_RE`, `name_problem`, `bad_word` |
| Match results, Elo, records, clubs, leaderboards | `Records` (`server_result`, `server_forfeit`, `_count_locked`, `_recount_locked`, `server_club_game`) |
| XUID derivation (FNV-1a of lowercased name) | `xuid_for`; per-account `Accounts.xuid` (uses `id_name`) |
| Friends | `Friends` (`request`, `remove`, `listing`, `user_for_xuid`, `are_friends`) |
| UDP game tunnel (packets, voice, invites) | `Tunnel` thread; packet doc in the comment block above `TUNNEL_MAGIC` |
| Presence, lobby rooms, live games, scoreboards | `Presence` |
| Global chat | `GlobalChat` |
| "Update ready" gate (version check, 426) | `ReleaseGate`, `parse_version` |
| Restart warning countdown | `RestartWarning` (`<db>.restart` file) |
| Discord OAuth sign-in / link / reset | `DiscordAuth`; pages `discord_page`, `discord_confirm_page` |
| Discord picture refresh | `DiscordPictures` thread |
| Discord slash-command bot | `discordbot.py`: `DiscordBot`, `RemoteBotData`; in-process data `LocalBotData` |
| Admin dashboard | `AdminDashboard`, `AdminList`; page `web/admin.html` |
| Profile share cards (OG images) | `PlayerCards` (Pillow) and `Handler._player_page`, `_player_card` |
| Website (static + SPA) | `web/index.html`, `Handler._static` |
| Split deployment (`--role api` / `--role tunnel`) | `tunnelsplit.py`: `TunnelServer`, `ApiLink`, `TunnelClient`, `PulledGate` |
| Spectator list polling, Watch requests, 2D rink feed | `spectate.py`: `Observers`, `SlotObservers`, `RemoteSpectate`, `RinkFeed` |
| Telemetry (relay/Blaze lines, netstats, live quality, goals) | `telemetry.py`: `Telemetry` |
| Relay tick log upload from game hosts | `ticklogs.py`: `TickLogs`, `parse_keys`, `mac` |
| CLI flags, process wiring | `matchserver.py`: `main`, `MatchServer.__init__` / `start` / `stop` |
| Database schema | created in `Accounts.__init__`, `Friends.__init__`, `Records.__init__`, `AdminDashboard.__init__` (see "Database schema") |
| Deployment (systemd, Caddy, ports) | `tools/deploy/setup.sh`, `tools/deploy/staging/compose.yml` (see "Deployment") |
| Tests | `online/matchserver/test_*.py` (stdlib `unittest`) |
| Black-box conformance checks and benchmark (Python or a port) | `online/rust/crates/match-harness` ([testing-and-rigs.md](../workflows/testing-and-rigs.md#match-server-harness)); hidden flags under "Hidden test knobs" |
| Folder readme (operator notes) | `online/matchserver/README.md` |

## Process model and roles

`MatchServer` (class in `matchserver.py`) builds everything and `main()` parses flags. `--role` picks the shape:

- `all` (default): one process runs HTTP (default port 8470, `ThreadingHTTPServer` subclass `HttpServer`, request queue 256),
  the UDP `Tunnel` thread (default UDP 47801), and all background threads.
- `api`: no UDP in this process. `MatchServer.tunnel` is a `tunnelsplit.TunnelClient` that reads the tunnel
  process(es) at `--tunnel-url` (comma-separated). Used in production and staging.
- `tunnel`: only the UDP side plus a small control HTTP (`--control`, default `127.0.0.1:47802`), no database
  (`tunnelsplit.TunnelServer`). Looks tickets/friends/league mates up in the api process over HTTP (`--api-url`).
  Both split roles require `--server-key` or `--server-key-file`.

Threads started by `MatchServer.start`: `tunnel` (role != api), `observers` (spectatable poll, only if enabled),
`discord-pictures` (only with a bot token), `discord-bot` (one-shot `DiscordBot.setup`), `http`, optional
`league-http` (GM Connected port, `--league-port`), `online-samples` (admin sampler, every `SAMPLE_EVERY` = 60 s), plus
a one-shot `name-check` thread at startup that logs accounts whose username breaks today's rules
(`Accounts.refused_names`).

State kept only in memory (lost on restart): sessions cache, "seen recently" (online), `Presence`, `GlobalChat`,
Discord flows, spectate requests, rink batches, `server_posts` idempotency answers, share-card caches,
telemetry games/netstat summaries (raw lines are also on disk), the tunnel's address table and voice state.

## Command-line flags (`main`)

| Flag | Meaning |
|---|---|
| `--db` (default `matchserver.db`) | SQLite file. Reports, telemetry, tick logs and `gmconnected.db` default to folders next to it |
| `--host` (default `0.0.0.0`), `--http-port` (8470), `--tunnel-port` (47801, UDP) | listen addresses |
| `--role all\|api\|tunnel` | see above |
| `--control HOST:PORT` (default `127.0.0.1:47802`) | `--role tunnel`: control HTTP for the api process |
| `--tunnel-url` (default `http://127.0.0.1:47802`) | `--role api`: tunnel control addresses, comma-separated |
| `--api-url` | `--role tunnel`: api process URL (default `http://127.0.0.1:<--http-port>`) |
| `--server-key` / `--server-key-file` | shared secret for every `X-Server-Key` route (Blaze's `MatchServerKey`) |
| `--rosters` | roster pack served at `/rosters/latest.*` |
| `--updates` | launcher update folder; turns on `ReleaseGate` (game ticket needs newest launcher) |
| `--public-url` | public https base: Discord redirect (`<url>/auth/discord`), share cards, bot links |
| `--discord-client-id`, `--discord-secret-file` | Discord OAuth (sign in/link); enabled only with all three of id, secret and an http(s) public URL (`DiscordAuth.enabled`) |
| `--discord-bot-token-file`, `--discord-public-key` | keeps linked pictures fresh (`DiscordPictures`) and runs slash commands; public key is learned from the token when omitted |
| `--no-discord-bot` | the bot runs as its own service (`discordbot.py`); this process does not register commands |
| `--admins-file` | Discord ids allowed into `/admin` (one per line, `#` comments, re-read on mtime change); no file = no admins |
| `--require-hwid` | refuse a sign-in or game ticket without the launcher's `X-RinkSide-Hwid` (403 "Update RinkSide to sign in"); off by default, turn on once players have a launcher that sends it ([../online/moderation.md](../online/moderation.md)) |
| `--gmc-template` | GM Connected league template; league service off without it |
| `--league-port` | also serve HTTP on this port (GM Connected asks port 80; production uses Caddy instead) |
| `--staging-url-file` | staging address handed to dev accounts by `/api/staging` |
| `--main-server-url` | on a staging server: main server whose dev sessions may sign in at `/api/auth/main` |
| `--telemetry-dir` (default `telemetry/` next to db; `off` disables), `--telemetry-days` (30) | telemetry JSONL folder and retention |
| `--upload-guard on\|off` (default on) | reports/desync/netstats accept the game ticket and are limited per account per hour |
| `--node-keys`, `--ticklog-dir`, `--ticklog-days` (14), `--ticklog-max-gb` (5) | enable `POST /api/ticklog/<uuid>` and size its store |
| `--blaze-api` (env `RINKSIDE_BLAZE_API`) | Blaze API `http://<host>:<ApiServerPort>/<ApiServerIdentifier>`; `a=<url>,b=<url>` for blue/green slots (`spectate.blaze_apis`) |
| `--observer-key-file` (env `RINKSIDE_OBSERVER_KEY`) | Blaze `ObserverKey`; with `--blaze-api` enables watcher lists / Watch and the lobby player card's EASHL line |
| `--rink-key-file` (env `RINKSIDE_RINK_KEY`) | key observer copies post the live rink with; rink feed off without it |
| `-v` | debug logging |
| One-shot admin commands (print and exit) | `--set-role USER ROLE` (`dev`, `donator`, `none`), `--set-verified USER on\|off`, `--reset-password USER` (prints a temporary password, ends all sessions), `--ips USER` (the account's logged addresses and the other accounts seen on each), `--announce-restart MINUTES` (0 cancels; writes `<db>.restart` that the running server reads) |

### Hidden test knobs (black-box harness only)

Not in `--help` (`argparse.SUPPRESS`) and never used in production. They exist so the black-box harness
(`online/rust/crates/match-harness`, see [../workflows/testing-and-rigs.md](../workflows/testing-and-rigs.md#match-server-harness))
can check from outside what the unit tests patch inside. A port of the match server must accept them with the same effect.

| Flag | Effect |
|---|---|
| `--test-tuning` | `PASSWORD_COST` 2^4 (scrypt; hashes made with it verify only under it, so a test database never meets production), `PLAYERS_REBUILD_MIN` 0 and `ONLINE_CACHE_TTL` 0 (a write shows on `/api/players` and `/api/online` at once). Logs a `WARNING` line at start. Applies to the one-shot admin commands too (`--reset-password` hashes) |
| `--discord-api-base URL` | Discord calls go to `URL` instead of `https://discord.com`: `DiscordAuth.AUTHORIZE` = `URL/oauth2/authorize`, `TOKEN_URL` = `URL/api/oauth2/token`, `ME_URL` = `URL/api/users/@me`, `DiscordPictures.API` = `URL/api/v10/users/`, `DiscordBot.API` = `URL/api/v10`. Logs a `WARNING` line |

## Constants worth knowing (matchserver.py)

| Constant | Value / meaning |
|---|---|
| `MODES` | `("versus", "ranked_versus")`; `RANKED_MODES = ("ranked_versus",)` |
| `START_RATING`, `ELO_K` | 1000.0, 32.0 |
| `PLACEMENT_GAMES` | 5 ranked games before a rank / leaderboard spot (`UNRANKED` until then) |
| `RANK_THRESHOLDS` / `rank_for_rating` | Rookie < 900, Prospect 900, Starter 1100, All-Star 1300, Hall of Fame 1500 |
| `ROLES`, `NAME_TAGS`, `name_tag` | roles `dev`, `donator` replace the rank tag; tag = text colour + glow for the in-game gamertag |
| `EARLY_DISCONNECT_GRACE` | 30 s: a leaver before this voids the match, after it forfeits (the agreed score or 0-1, see Records) |
| `RENAME_COOLDOWN` | 7 days between username changes; old name held that long |
| `MIN_PASSWORD`, `TOKEN_TTL`, `PASSWORD_COST` | 8 chars, 30 days, scrypt n=2^14 (tests lower it) |
| `TICKET_TTL_GAME` | game ticket valid 3 days |
| `LOGIN_FAILS_PER_IP/USER`, `LOGIN_WINDOW`, `REGISTERS_PER_IP`, `REGISTER_WINDOW` | 20 / 10 failed sign-ins per 15 min; 5 sign-ups per hour per address |
| `ONLINE_TTL` / `PRESENCE_TTL` / `LIVE_SCORE_TTL` | 120 s signed-in-request = online; 30 s Blaze presence; 60 s scoreboard |
| `FORFEIT_SCORE_TTL` | 120 s: scoreboards this old still give a forfeit its score (kept this long; the quitter's game stops sending when they leave, and Blaze waits 30 s) |
| `LOBBIES_CACHE_TTL`, `PLAYERS_CACHE_TTL`, `PLAYERS_REBUILD_MIN`, `ONLINE_CACHE_TTL` | response caches: 1 s, 5 s, 1 s, 2 s |
| `LOBBIES_INPUTS` | posts that invalidate the `/api/lobbies` cache: presence, live, telemetry |
| `MAX_REPORT`, `MAX_REPORTS`, `MAX_DESYNC_TRACES`, `MAX_NETSTATS`, `UPLOADS_PER_HOUR` | 4 MB, 200 logs kept, 1000 traces kept, 64 KB, per-hour caps `{reports 10, desync 20, netstats 120}` |
| `MAX_PRESENCE` | 1 MB: a Blaze presence report grows with everybody online (60 players and 12 matches are ~4 KB, the limit of the other JSON bodies) |
| `TELEMETRY_POSTS_PER_MIN` | 600 per sender address |
| `SPECTATES_PER_ACCOUNT`, `SPECTATE_WINDOW` | 10 Watch presses per 300 s per account |
| `MAX_SERVER_POSTS` | 10000 remembered idempotent answers |
| `MAX_FRIENDS` | 100 |
| `MAX_LEAGUE_BODY` | 16 MB (GM Connected upload) |
| `DISCORD_FLOW_TTL` | 10 min for a Discord flow; `DISCORD_RESET_TTL` 15 min |

## Authentication kinds used in the route table

| Tag | Meaning |
|---|---|
| none | public |
| token | `Authorization: Bearer <token>`; `Handler._user` -> `Accounts.authenticate` (30 days, cached 60 s per token in memory) |
| server key | `X-Server-Key` equals `--server-key`, compared with `hmac.compare_digest` (403 "bad server key"; also 403 when no key configured) |
| ticket-or-token | `Handler._uploader`: bearer token, or (with `--upload-guard`) the game ticket in `X-RinkSide-Ticket`; counted per account per hour (`UPLOADS_PER_HOUR`). With `--upload-guard off`, reports/desync take a bearer token only and are not counted; netstats stay counted |
| admin | token plus the account's linked Discord id is in `--admins-file` (403 "admins only") |
| dev | token plus `role == "dev"` |
| rink key | `X-Rink-Key` equals the rink key |
| node MAC | `X-Node` + `X-Node-Mac` (HMAC with the node key) |

Any non-GET request bumps the `/api/players` rebuild counter; a POST to one of `LOBBIES_INPUTS` bumps the lobbies cache counter instead.
Unknown routes -> 404 `{"error": "not found"}`; `ApiError(status, message)` is the error type everywhere, rendered as `{"error": message}`; any
other exception -> 500 `internal error`. Bodies refused before being read are drained (`Handler._drain`, up to `MAX_DRAIN` 1 MB) so the client
sees the reply; oversized bodies get 413 (`_too_large`). A body that can't be framed (a malformed or negative `Content-Length`, a chunk-size
line that is not hex, over 64 KB or unterminated) gets 400 and the connection closes, also on a route that refused it first. Chunked bodies
are collected in a list and joined once. Every socket read and write has a 60 s timeout (`Handler.timeout`; the tunnel's control handler
too), so a stalled client lets go of its thread. `Handler._ip` trusts `X-Forwarded-For` (last entry) only from loopback.

## HTTP routes

Path order below follows `_dispatch`. Prefix match rules are noted; first match wins.

| Method | Path | Auth | What it does |
|---|---|---|---|
| POST | `/api/activity` | token | Game's offline activity: `{"mode","in_match"}` -> `{}`. Known mode names only (or empty), boolean match flag; identity comes from the token. Refresh every 20 s; expires after 45 s. |
| any | `/nhl16_hm/...` | game ticket (via `X-RinkSide-Ticket`, see gmconnected) | GM Connected league service, only when `--gmc-template` given; `Handler._league` -> `gmconnected.GmConnected.handle`. The caller is identified from the headers (`identify_request`) before the body is read: 401 `not signed in` without reading up to `MAX_LEAGUE_BODY`. The persona is `Accounts.xuid` of the ticket's account (built from `id_name`, so a rename keeps it). Upgrade note: before 2026-11-23 the persona came from the current username, so a renamed player's league rows are under `xuid_for(username)`; before deploying this, rewrite `gmc_members` and `gmc_invites` personas from `xuid_for(username)` to `xuid_for(id_name)` for every user whose two differ (keep the `id_name` row where both exist). See [gm-connected.md](../online/gm-connected.md) |
| POST | `/api/register` | none (5/h per IP) | `{"username","password"}` -> `{"token","username"}`; username via `namefilter.name_problem`; `rinkside` reserved; 409 `username is taken` also when the name's XUID is another account's (checked before the password is hashed) |
| POST | `/api/login` | none (rate limited) | -> `{"token","username","id_name"}`; failed attempts limited per IP and per user. Register, login, `/api/discord/poll` and `/api/auth/main` pass `Moderation.admit` (handler `_admit`): 403 with the ban's reason and end when the account or its machine is banned (the new session is ended again); register also checks the machine first (`check_machine`) |
| GET | `/api/release?version=&platform=` | optional token | -> `{"latest","notice","title","restart_at"}`; `ReleaseGate.required`, `RestartWarning.notice`; "Update ready" when player's Blaze slot is draining or their game is outdated |
| POST | `/api/game-ticket` | token | `{"version","platform"}` -> `{"ticket"}`; 426 when `ReleaseGate.check` fails; 403 when the account or its machine is banned (`Moderation.admit`, records `X-RinkSide-Hwid`); stores version/platform on the ticket |
| POST | `/api/server/peer-probe` | server key | `{"a","b"}` (XUIDs) -> `{"ok": true, "direct_ms", "server_ms": [a, b]}` or `{"ok": false, "why"}`: the tunnel has the two games ping each other's direct socket (kinds 17/18, `Tunnel.peer_probe`, waits up to `PROBE_WAIT` 3 s); `direct_ms` is the slower side's best round trip (-1: either got no answer), `server_ms` each game's round trip to the tunnel. Blaze's `PeerWhenFaster` asks it for a matched pair, both outside North America (`PeerOnlyOutsideNorthAmerica`); `--role api` asks the tunnel processes (`TunnelClient.peer_probe`, control `POST /peer-probe`) |
| GET | `/api/server/verify?xuid=&ip=` | server key | -> `{"verified","username"}`: is a verified tunnel game of that XUID online from that IP (Blaze sign-in); `tunnel.verify` (outdated release = unverified) |
| GET | `/api/server/name?xuid=` | server key | -> `{"username"}` (null: no account): the account a XUID belongs to (`Friends.user_for_xuid`, XUIDs are `xuid_for(name)`); Blaze `KnownUsers` names an offline GM Connected member it never saw sign in |
| POST | `/api/logout` | token | ends this session |
| POST | `/api/password` | token | `{"password","new_password"[,"reset"]}` -> `{"token"}`; ends every other session and game ticket. `reset` = key from a Discord "reset" sign-in (`DiscordAuth.take_reset`), skips current password |
| GET | `/api/me` | token | `{"user_id","username","discord","has_password","id_name","next_rename","admin"}`; also pokes `DiscordPictures` |
| GET | `/api/auth/dev` | dev | 204 for dev, 403 others, 401 signed out (Caddy `forward_auth` for staging `/updates/`) |
| GET | `/api/staging` | dev | `{"url"}` from `--staging-url-file`; 404 without |
| POST | `/api/auth/main` | main-server token in body | only when `--main-server-url`; `main_server_dev` asks the main server `/api/auth/dev` and `/api/me`, `Accounts.link_main` makes/renames the staging dev account -> `{"token","username"}`; 401/403 passed on, 502 unreachable |
| POST | `/api/account/username` | token | rename (`Accounts.rename`); tells tunnel (`renamed`) and `Friends.forget_names` |
| POST | `/api/discord/interactions` | Ed25519 signature | slash commands (`DiscordBot.handle`); the route always exists, but without the in-process bot's public key (`--discord-public-key`, or learned with the bot token) every request is 401; in production Caddy sends it to `nhl-bot` instead |
| GET | `/api/discord/app` | none | -> `{"client_id"}`: the Discord application id, for the game's Rich Presence (`online/client/social/discord_presence.cpp`); 404 when Discord sign-in is not configured |
| POST | `/api/discord/start` | token only for `mode:"link"` | `{"mode":"login"|"link"|"reset"}` -> `{"url","poll","code"}`; 30 starts / 15 min per IP; 503 if Discord not configured |
| POST | `/api/discord/poll` | poll key | -> `pending` / `signed_in` (+ token, username, discord info, name info, and `reset` key for reset mode) / `linked`; flow is consumed once finished |
| POST | `/api/discord/unlink` | token | 409 when the account has no password |
| GET | `/auth/discord?code=&state=` | none (state) | Discord's redirect: exchanges the code, shows the confirm page, sets `rs_discord` cookie (SameSite=Strict, HttpOnly, path `/auth/discord`) |
| POST | `/auth/discord` | state + cookie | form `state=&answer=yes|no`; only now is the account signed in/made/linked |
| GET | `/api/modes` | none | `{"modes": [...]}` |
| GET | `/api/matches/<id>` | none | match record (`Records.match_info`) |
| GET | `/api/leaderboard?mode=&limit=` | none | default mode `ranked_versus`; limit 1-200; placed players only for ranked |
| GET | `/api/leaderboard?period=all\|month\|week` | none | Rust server only: ranked games settled since the 1st or Monday 00:00 UTC, by the rating gained (`change`), placed or not; 400 for another period or an unranked mode |
| GET | `/api/leaders` | none | Rust server only: `{"leaders": {name: {place, period, board}}}`, the best place of everyone in the first three of a board (see Leaders) |
| GET | `/api/eashl/players?period=&board=` | none | Rust server only: one EASHL player board (`ClubPlayerPointsLB` ...) of a period, its rows, `min_games`, and every board's name; 503 while Blaze has not answered |
| GET | `/api/eashl` | none | EASHL clubs by points + latest 12 club games |
| GET | `/api/hut/clubs`, `/auctions`, `/packs`, `/club/<player>`, `/games/<player>` | none | Rust server only (`hut_site.rs`): the HUT teams with their online record (no Single Player games; ranked by the lower end of the 95% Wilson interval of the win rate, `seasons.rs` `score`), the open auctions, the packs in the store, one player's cards and lineup, their newest 500 online games (`site.rs` `club_games` out of `reports_hut`, cup games and games against friends too; the score decides, but a player who left early lost to the one who stayed, and a tie nobody left alone has `result` ""), as Blaze's `/<id>/hut/...` answers them; kept 15 s (clubs) or 4 s and dropped at once after a change made here; `ETag`/304; 404 for a player without a team, 503 without Blaze. No coins and no user ids in any of them |
| POST | `/api/hut/me`, `/bid`, `/open`, `/keep`, `/quote`, `/sell`, `/quick`, `/rename` | token | Rust server only: the signed-in player's team, coins, bids and room; a bid or buy-out; a pack; New Items to the collection; what a card may be listed at and its quick sell price; a listing; a quick sale; the team's name and abbreviation (the usernames' word filter holds). The club is the account's own (its XUID), whatever the body says. 409 `{"error"}` with the reason to show, 429 over 20 in 10 s, 504 when Blaze took the request but never answered (every one of them is safe to repeat) |
| GET | `/hut`, `/hut/auctions`, `/hut/packs`, `/hut/team/<player>` | none | `web/hut.html`: the page itself picks what to show |
| POST | `/api/server/club-game` | server key | finished EASHL club game; idempotent via `Idempotency-Key` (`_server_post`) |
| GET | `/api/players` | none | every account with rating, record, placement, live `status`; cached (`players_raw`) |
| GET | `/api/results` | none | Rust server only (`results.rs`): `{"results": [...]}`, the newest 25 finished games of each mode (`ranked_versus`, `versus`, `eashl` club games, `hut` from Blaze's `/hut/games`, `gmc`), newest first: `mode`, `home` / `away` (`team`, `player`, `cpu`), scores, `overtime`, `created`. A mode whose source has no answer is left out |
| GET | `/api/summary` | none | players, counted games, last 8 games, `online` (tunnel games), `players_online` |
| GET | `/api/status` | none | counts only, for the bot's `/status`: uptime, Blaze up/reporting, matches, tunnel games, `latency` (telemetry), release, `restart_at` |
| POST | `/api/live` | token | player's game scoreboard (`Presence.live`, `Telemetry.board`), with the player's own `side` (`home`/`away`) and `position` (`C`/`RW`/`LW`/`RD`/`LD`/`G`), both optional; used by `online/client/match/live_score.cpp` |
| GET | `/api/lobbies` | none | rooms, games (score, `sides`, quality, events, `watchable`, `watchers`, `rink`), queues, players; cached 1 s (`lobbies_raw`, `lobby_listing`). `sides` = `{"away": [...], "home": [...]}`: the game's players by the side their own scoreboard push reports (`Presence.sides_of`, only pushes of the same two teams as the game's score), and anyone left by the lineup in Blaze's report (`seats`: name -> `side`, `position`); absent while nobody's side is known. Each player there also has the `position` their game sent, if it did. The website and launcher list a game's players under their team by it |
| POST | `/api/spectate` | token | website Watch: `{"gameId"}` -> `{"status":"sent"|"no_client","id"}`; 404 if not watchable; 10 per 5 min per account |
| GET | `/api/spectate/pending?wait=N` | token (the game's) | long-poll, held up to `min(N, SPECTATE_HOLD=25)` s; `{"id","gameId","mode"}` once, else 204 |
| POST | `/api/spectate/ack` | token | `{"id","result"}`, result in `joined|busy|not_online|failed`; 404 for unknown request |
| GET | `/api/spectate/status` | token | `{"id","gameId","state","client"}` (`RemoteSpectate.status`) |
| POST | `/api/rink/<gameId>` | rink key | observer copy's 2D rink batch (<= 64 KB); only when rink enabled; -> `{"samples"}` |
| GET | `/api/rink/<gameId>/stream` | none | server-sent events (`RinkFeed.stream`), delayed by the game's spectator delay; 404 no rink, 503 over 200 streams |
| GET | `/api/online` | optional token | who is online (cached 2 s); a valid token marks the caller online (RinkSide/launcher poll) |
| GET | `/api/players/<name>` | none | profile (`Records.player`): rank, placement, role, `tag`, avatar, verified, `card_bg` (the equipped player card background), last 20 ranked games |
| GET | `/api/players/<name>/history` | none | rating after each counted ranked game |
| GET | `/api/players/<name>/last-ranked` | none | latest ranked game summary (rank before/after, `promoted`, `to_next`); 404 when none |
| GET | `/api/players/<name>/otp` | none | Team Play line (every finished team game, Club Rules on or off) for the in-game lobby player card: `{games, wins, losses, otl, points, goals, assists, level, level_xp, level_next, xp, last_game, last_xp_*}` from Blaze (goals and assists: the EASHL scorer banner; level fields: the player level, blaze.md "EASHL player level", passed on only when Blaze sends them) (`OtpLines`, cached `OTP_TTL` 60 s; `?fresh=1`, the post-match level card: at most `OTP_FRESH_TTL` 3 s old); 404 unknown player, 503 without `--blaze-api`/key or when no Blaze slot answers |
| GET | `/api/players/<name>/vs/<opponent>` | none | head-to-head ranked record |
| GET/POST | `/api/name-colors` | token | Rust server only: the colors for the player's name (see Name colors): GET -> `{equipped, colors: [{id, name, color, glow, how, unlocked}]}`; POST `{"id"}` picks one -> `{"equipped": id}`; 403 when locked, 400 for an unknown one |
| GET/POST | `/api/card-backgrounds` | token | player card backgrounds (`CARD_BACKGROUNDS`, the game's `kBackgrounds` ids and challenges): GET -> `{equipped, line, backgrounds: [{id, stat, need, progress, unlocked}]}` (`stat` a total of the player's EASHL line from `OtpLines` or `"level"`, its player level, `"granted"` by hand, `"random"` redeemed (progress 1 once held), `""` everyone's; `line` false when the line can't be read: only those two count then); POST `{"id"}` equips: 400 unknown, 503 a challenge one while the line can't be read, 403 locked, else `{equipped}` (`users.card_bg`). A `"secret"` one is left out of GET until unlocked. GET also has `redeem: {games, every, earned, used, available, next_in, left}` (random ones, below); `?fresh=1` (the launcher) reads the EASHL line at most 3 s old |
| POST | `/api/card-backgrounds/redeem` | token | a random background for every `REDEEM_EVERY` (5) EASHL games of the player's career, games from before this feature included: picks one of the `"random"` ones they don't hold, keeps it as a `scorer_cards` grant and counts it in `card_redeems`, in one transaction -> `{"unlocked": id, "redeem": {...}}`; 409 `play N more EASHL games for the next one` or `you have every random banner already`; 503 when the line can't be read (nothing is spent). One an admin grants isn't counted; one an admin revokes stays used and can be drawn again (`card_bg.rs`: `redeem_state`, `not_held`; `Accounts.redeem_card`). Harness: `moderation.card_redeem` |
| POST | `/api/card-backgrounds/secret` | token | `{"code"}`: a secret code (`CARD_SECRETS`; the game's Konami code, `UUDDLRLRBA`) unlocks its background for good as a `scorer_cards` grant -> `{"unlocked": id}`; 404 `nothing here` for any other code |
| GET/POST | `/api/friends` | token | GET list (`friends` with online/status/avatar, `incoming`, `outgoing`, `avatars`); POST `{"username"}` -> `requested` or `friends` |
| DELETE | `/api/friends/<name>` | token | removes friend or request either way |
| GET | `/api/chat?after=N` | token | menus' chat lines after id N (`GlobalChat.after`); with `&game=<Blaze game id>` that game's post-game room (`GameChat.after`: 404 unknown, 403 not one of its players) |
| POST | `/api/chat` | token | `{"text"}` (control characters stripped, cut to `GlobalChat.MAX_TEXT` 96 chars; 5 lines per 5 s, `GlobalChat.accept`) -> `{"id"}`; `{"text","game"}` posts to that game's post-game room; 403 "You are muted in chat until ..." under a chat mute or ban |
| GET/POST/DELETE | `/api/gmc/roster` | token (POST: ticket-or-token, 10 an hour) | the account's GM Connected custom roster: GET `{"roster": info or null}`; POST a roster save <= 8 MB (`?name=`) -> `{"roster"}` or 400 with why; DELETE -> `{}` (docs/online/gm-connected.md 1.4a) |
| GET | `/api/gmc/leagues` | token | the GM Connected leagues the account is the commissioner of: `{"leagues": [{id, name, members, season, created, advanced, deletes_at}], "unused_days": 90}` (gm-connected.md 1.4b) |
| DELETE | `/api/gmc/leagues/<id>` | token | deletes that league: its commissioner only (403), 404 when there is none |
| POST | `/api/reports` | ticket-or-token | game log text <= 4 MB saved in `reports/` (newest 200) -> `{"report"}` |
| POST | `/api/desync` | ticket-or-token | Team Play sync trace (must start with `NHLDSY`) saved in `reports/desync/` (newest 1000) -> `{"trace"}` |
| POST | `/api/netstats` | ticket-or-token | JSON object <= 64 KB of numbers (`Telemetry.netstats`; a value past 2^53 in size is dropped, `game` must be 1..2^64-1); only if telemetry on; always rate limited (120/h) even with guard off |
| POST | `/api/server/telemetry` | server key | JSON lines <= 256 KB (`Telemetry.ingest`) -> `{"accepted","rejected"}`; 600 posts/min per IP |
| POST | `/api/ticklog/<uuid>?offset=N` | node MAC | `TickLogs.append`; only with `--node-keys`; <= 64 KB; 400/403/409/413/507 per `ticklogs.py` |
| GET | `/api/server/telemetry` | server key | recent games' tick stats and quality, robust netstat summary, digests (`Telemetry.admin`) |
| POST | `/api/server/results` | server key | `{"match_id","mode","host","guest","host_score","guest_score"}` -> `{"status"}`; idempotent |
| POST | `/api/server/tunnel` | server key | tunnel process lookup `{"op",...}` (ops below); 400 "bad lookup" |
| POST | `/api/server/presence` | server key | Blaze report `{"players","rooms","games","draining","slot"}` (slot also `X-Blaze-Slot`) -> `{"players","outdated","chat_muted","banned"}` (the last two: lower-case names under a chat mute or ban, for Blaze's game chat and sign-out, `Moderation`); also posts new-release / restart lines to the chat |
| POST | `/api/server/forfeit` | server key | `{"match_id","mode","quitter","opponent","elapsed","no_forfeit"}` -> `{"status":"voided"|"forfeit"|...}`; idempotent |
| GET | `/player/<name>` | none | the website page with that player's link-preview meta tags (`_player_page`); 404 status if unknown |
| GET | `/og/player/<name>.png` | none | 1200x630 share picture (`PlayerCards.png`); 404 without Pillow; at most 2 drawn at once, 503 when a draw waits over 10 s |
| GET | `/rosters/latest.json` | none | `{"name","sha256","size"}` of the `--rosters` pack (name read from `NHLRPAK1` header); hashed once per pack (cached by mtime and size) |
| GET | `/rosters/latest.nhlpack` | none | the roster pack bytes (Rust: read from disk 64 KB at a time while sending, never held in memory) |
| any | `/api/admin/...` | admin | only when admin dashboard exists; `AdminDashboard.route` (below); `GET ips/<name>` = `Accounts.ip_report` |
| GET | `/admin` | none (page itself calls admin API) | `web/admin.html` |
| GET | any non-`/api/` path | none | static file from `web/` (`index.html` for `/`) |

`Idempotency-Key` on `results`, `forfeit` and `club-game`: `_server_post` caches the first answer in memory under `(path, key)`; a repeat gets
that answer and changes nothing. Without a key the call just runs. Record methods also return `"already recorded"` for a known match id.

### Tunnel lookup ops (`POST /api/server/tunnel`, `tunnel_lookup`)

| op | args | answer |
|---|---|---|
| `ticket` | `ticket` | `{"user": {id, username, version, platform, xuid} or null}` |
| `friends` | `user_id` | `{"friends": [{username, xuid}]}` |
| `user_for_xuid` | `xuid` | `{"user": {id, username} or null}` |
| `are_friends` | `a`, `b` (user ids) | `{"friends": bool}` |
| `league_mates` | `a`, `b` (xuids) | `{"mates": bool}` (GM Connected) |
| `note_invite` | `sender`, `invitee`, `text` | `{"leagues": [...]}` (GM Connected) |
| `presence` | none | `{"presence": Presence.snapshot(), "releases": {windows, linux}}` |

### Admin API (`AdminDashboard.route`, under `/api/admin/`)

| Method | Path | What |
|---|---|---|
| GET | `me` | `{"admin": true, "username"}` |
| GET | `overview` | totals, per-day games (30 d), modes (7 d), live games, queues, `restart_at`, `now` |
| GET | `history?days=` | online samples (1 h to 90 days, <= ~720 points) and peaks |
| GET | `matches?status=&mode=&player=&limit=&offset=` | match list incl. `forfeit_by`, Elo changes |
| POST | `matches/<id>` | `{"action":"score","host_score","guest_score"}` or `{"action":"void"}`; then `Records._recount_locked` recomputes all ratings; logged |
| GET | `club-games` | latest EASHL club games |
| GET | `players?q=&sort=rating|joined|games&only=sanctioned&limit=` | accounts with role, Discord name, verified, online (`game`/`launcher`), `sanctions` `{"ban","chat","voice"}` in force; `only=sanctioned` lists only those with one |
| GET | `players/<name>/moderation` | `{"username","active":{"ban","chat","voice"},"history","linked":[{"username","score","banned"}],"hardware_parts","hardware_seen"}` (`Moderation.player`) |
| POST | `players/<name>/ban` | `{"minutes": n or 0/null (no end), "reason", "hwid": bool (default true)}` -> `{"username","until","linked"}`: ends its sessions and game tickets; with `hwid` also bans every account on the same machine; logged |
| POST | `players/<name>/unban` | -> `{"username","linked"}`: lifts the ban and the bans that followed from it; 400 when not banned; logged |
| POST | `players/<name>/mute` | `{"chat": bool, "voice": bool, "minutes", "reason"}` -> `{"username","chat","voice","until"}`; logged |
| POST | `players/<name>/unmute` | `{"chat": bool, "voice": bool}`; 400 when not muted; logged |
| POST | `players/<name>/role` | `{"role": "dev"|"donator"|""}` |
| POST | `players/<name>/verified` | `{"verified": bool}` |
| GET | `roles` | `{"roles": [{"name","color","glow","players","builtin"}]}` (`Accounts.roles`) |
| POST | `roles` | `{"old", "name", "color", "glow"}` (colours 0xRRGGBB ints, `glow` null for none; `old` empty adds, else edits and may rename, its players keep it) -> `{"name", "roles"}`; name 1-20 of letters, digits, space, `_`, `-`, unique ignoring case; logged |
| POST | `roles/delete` | `{"name"}` -> `{"removed_from", "roles"}`: takes the role from its players; logged |
| POST | `players/<name>/username` | `{"username"}` -> `{"username", "old"}`: an admin's edit, `Accounts.rename(..., by_admin=True)` (Rust `rename_as`): the name rules and taken checks of a player's rename, no cooldown, the player's own cooldown unchanged, the old name held for `RENAME_COOLDOWN` as usual; updates the tunnel and friends name caches; asks each Blaze to sign the old name out (`OtpLines.sign_out`, below); logged |
| POST | `players/<name>/grant-card`, `revoke-card` | `{"card"}` -> `{"username", "scorer_cards"}`: a scorer card background grant (`scorer_cards` table; ids in `SCORER_CARDS`, the game's `kBackgrounds` past Classic); logged. `GET scorer-cards` lists the ids. A grant unlocks that background for `/api/card-backgrounds` whatever its challenge; a revoke of the equipped one puts back Classic (`users.card_bg`) |
| POST | `players/<name>/reset-username` | -> `{"username", "old"}`: `Accounts.admin_reset_username` renames to `Player` + 6 digits, clears the rename cooldown, keeps `id_name` (XUID, saves, friends) and holds the old name for good from everyone (`name_history.by_admin`); updates the tunnel and friends name caches; logged |
| POST | `players/<name>/reset-avatar` | -> `{"username"}`: `Accounts.admin_reset_avatar` clears `discord_avatar` and stores it in `avatar_blocked`; `link_discord` / `refresh_discord` keep that same picture off (a new Discord picture shows); unlinking clears the block; 400 when there's no picture; logged |
| POST | `restart` | `{"minutes"}` (0 cancels) -> `{"restart_at"}`; `RestartWarning.set` |
| GET | `log` | newest admin actions (`admin_log`) |

## matchserver.py, by class

### Accounts
Owns the SQLite connection (`_db`, one `threading.Lock`, `check_same_thread=False`; `Friends`, `Records`, `AdminDashboard` share it).
Schema is created and migrated here (see below). Key methods: `register`, `login` (always scrypt-hashes, even for unknown users, to hide which exist),
`logout`, `change_password` (ends sessions and tickets; `reset=True` after Discord reset), `rename`, `name_info`, `resolve` (current name, else the
last holder of an old name: old profile links keep working), `set_role`, `set_verified`, `verified_names`, `avatars`, `new_game_ticket`,
`ticket_info` / `user_for_ticket`, `authenticate` (cache `_auth_cache`; records `_seen` for online presence), `seen_recently`, Discord helpers
(`link_discord`, `unlink_discord`, `register_discord`, `user_for_discord`, `discord_due`, `refresh_discord`), `link_main` (staging), `admin_reset_password`, `admin_reset_username`, `admin_reset_avatar`,
`refused_names`.

Gotchas:
- The game XUID is built from `id_name` (the name the account signed up with), not the current username (`Accounts.xuid`, `xuid_for`); renames never change XUID so saves/clubs/friends stay.
- Renaming only capitals is free; otherwise cooldown 7 days and the old name stays reserved for `RENAME_COOLDOWN` (`_name_held_locked`).
- The XUID is only 32 bits of hash, so two names can share one. `_xuids` (XUID -> account id, built at start, filled on every insert) makes `register`, `register_discord`, `link_main` and `rename` refuse a name whose XUID is another account's (`_xuid_taken_locked`, 409 `username is taken`). Accounts that already share an XUID are logged at start (`accounts A and B share the XUID ...`); the older one keeps it in `_xuids`, and nothing settles them automatically.
- `register` checks the name (taken, held, XUID) before the scrypt hash; `change_password` hashes before taking the lock; `_new_session` deletes expired sessions.
- `RateLimit.wait` never creates an entry (only `add` does), so probing with new keys costs no memory.
- Discord-made accounts have `pw_set = 0` and an unusable random hash until a password is set.
- `rinkside` is reserved (server's chat lines).

### Friends
Table `friends(user_id, friend_id, accepted, created)`: accepted friendship = two rows; request = one `accepted=0` row; asking back accepts. `user_for_xuid` rebuilds a
XUID map from all users (cached 5 s; `forget_names` after a rename).

### Leaders (Rust server only: `matchserver/src/leaders.rs`)
The first three of each board and period (Ranked Versus, the seven EASHL player boards; all-time, this month, this week)
have a glowing name: gold, silver or bronze for their best place (`COLORS`), over the rank's and the staff's colours. A zero, or
a rating not gained in the period, leads nothing. The EASHL boards come from Blaze's `/boards` (`--blaze-api`, the observer key),
fetched in the background when something asks and kept 5 minutes; without them the ranked leaders still show. `Leaders::profile`
puts the colour in a profile's `tag` (names on the ice and in chat, share picture) and lists the places in `leader`;
`/api/online` has `leaders: {name: {color, glow}}` for the game's menus, online or not, when there are any.

### Name colors (Rust server only: `matchserver/src/name_color.rs`)
A player picks the color of their name on the launcher's or the F1 menu's Profile page (`users.name_color`), of the ones they
unlocked: `rank`, their current rank's, which changes when the rank does (the other ranks are listed, always locked), `gold` /
`silver` / `bronze` only while they hold that place on a board, `role` while they have a role. `auto`, the default, is the
leaderboard place's, else the role's, else the rank's. A pick that is locked now counts as `auto`, stays stored and comes back
when it's unlocked again. The profile's `tag` is the result, so the ice, chat, Blaze's ranked labels and the share picture follow it;
`name_color` names the pick. A leader who picked a rank's or role's color is left out of `/api/online`'s `leaders`
(the menus only color leaders).

### Records
Matches, stats and clubs in the accounts DB. `server_result` inserts a match as `reported` then `_apply_locked` marks it `confirmed`; only `ranked_versus` runs `_count_locked`
(Elo with `ELO_K`, draws 0.5; stores `*_elo_change`/`*_elo_after`). `server_forfeit` voids (before `EARLY_DISCONNECT_GRACE` or `no_forfeit`) or records the opponent's win with `forfeit_by`: at the score `Presence.forfeit_score` gives, else 1-0. `forfeit_score` needs both players' scoreboards from the last `FORFEIT_SCORE_TTL`, of the same two teams, each with its own `side` and the sides differing; it takes each team's lower count of the two and returns it only when the opponent (who stayed) leads, so the scores always agree with the winner.
`admin_edit` + `_recount_locked` replays every confirmed ranked match in settle order. Reads: `leaderboard`, `players`, `player`, `rating_history`, `head_to_head`, `last_ranked`, `summary`, `eashl`.
Migration: `PRAGMA user_version` 1 rebuilds records so they count ranked games only (`_rebuild_records_locked`). EASHL club game: `server_club_game` (no tie, scores 0-99, club ids positive);
club points are 2 per win, 1 per overtime loss. Match statuses used: `playing`, `reported`, `confirmed`, `disputed`, `voided` (`MATCH_STATUSES`); only the Blaze server reports results, players cannot.

### Tunnel (UDP game tunnel, voice, invites)
A thread owning a UDP socket. Each game registers (HELLO) and gets a virtual address `10.66.x.y` (`_address_for`, stable per XUID); DATA packets are forwarded by virtual address.
Packet kinds (full layouts in the comment block above `TUNNEL_MAGIC`; magic `NHLT`, u8 kind, 3 zero bytes):

| Kind | Name | Purpose |
|---|---|---|
| 1 / 2 | HELLO / WELCOME | register, optional game ticket (64 ASCII bytes at offset 20) proves the account; reply carries the virtual address |
| 3 | KEEPALIVE | keeps registration |
| 4 | DATA | forwarded game traffic (dest addr, ports, payload); only from a verified endpoint |
| 5 / 6 | FRIENDS? / FRIENDS | friend list with online flags (an unverified endpoint gets an empty list at once, no lookup) |
| 7 / 8 / 9 | INVITE / INVITE (in) / INVITE-ACK | status 0 delivered, 1 not in game, 2 not friends; room mates and GM Connected mates may also invite; `invite_what` turns presence into "a Versus game" |
| 10 / 11 | VOICE | Opus payload 1..400 bytes; fan-out to other players of the same Blaze game, rate-limited by tokens (20 burst, 60/s); `_hears` honours voice-off (flag bit 1) and side-only voice (bit 2, EASHL); dropped from an account in `Tunnel.voice_muted` (admin voice mute or ban), which the roster shows with voice off |
| 12 / 13 | VOICE-JOIN / VOICE-ROSTER | status 0 joined, 1 unverified, 2 not in game, 3 left, 4 match not being played |
| 14 / 15 | MESSAGE | message to a friend / league mate (GM Connected invite text noted via `GmConnected.note_invite`) |
| 16 | DIRECT-HELLO | from a game's second (direct) socket every 2 s: kept in `Tunnel._direct` for the virtual address its XUID's verified endpoint holds, only when both come from one IP; answered with where it is seen from. Swept after `TUNNEL_IDLE_TTL`; probed only within `DIRECT_TTL` (10 s) |
| 17 / 18 | PROBE-START / PROBE-REPORT | `peer_probe` sends 17 (token, peer vip, peer direct ip:port) to both games' tunnel endpoints at once; each answers 18 (token, direct ms, server ms) after pinging the other for 1.5 s. Games then ping and send game data to each other directly (19 PING, 20 PONG, 21 DIRECT-DATA, never through the tunnel; `online/client/network/direct_path.cpp`) |

Constants: `TUNNEL_IDLE_TTL` 60 s, `TUNNEL_ONLINE_TTL` 30 s, `VOICE_TTL` 6 s, `MAX_DATAGRAM` 2048 (a 1264-byte game datagram plus the 16-byte header fits). A verified endpoint (`_verified`) requires a ticket whose account XUID equals the HELLO XUID.
`gate` (`ReleaseGate`) makes `verify` refuse outdated releases (Blaze sign-in then fails). In `--role tunnel`, lookups run on a 4-thread pool (`later`) so a slow api never stalls forwarding.

Who holds an XUID (`_endpoint_of`, used by `verify`, `online` and invite/message delivery):
- A HELLO from a new endpoint sets `_xuid_of[endpoint]`, but takes `_endpoint_of[xuid]` only when no verified endpoint holds it. A verified holder is displaced only in `_verify_ticket`, by an endpoint whose ticket proves the account; the displaced endpoint loses `_xuid_of` and stays unverified (no ping-pong between two copies of one account: the newest verified wins).
- A known endpoint's HELLO with another XUID than it registered with re-registers (its old XUID's mapping and its verification go).
- Unverified endpoints: kinds 7 and 14 get status 2 at once and kind 5 an empty list, with no lookup; kind 4 is dropped.

Limits: at most `TUNNEL_PER_IP` (32) live registrations per source address, and `TUNNEL_PROBES` (64) addresses tried for a new game; past either the HELLO gets no WELCOME (the game plays direct) and a warning is logged at most once a minute. Every `TUNNEL_IDLE_TTL` the first datagram sweeps out endpoints quiet that long (`_sweep`). In `--role tunnel` at most `TUNNEL_MAX_PENDING` (256) lookups wait in all and `TUNNEL_PENDING_EACH` (4) per endpoint; past that the datagram is dropped and the game resends. The voice stale sweep runs at most once a second.

### Presence
Offline activity from `/api/activity` supplements absent or `In menus` Blaze status in `Presence.get`.
It shows `Menus: <mode>`, `Playing <mode>`, or `Playing Offline Match` when a scoreboard is detected without a known mode.
An empty mode outside a match reports `In menus`. Online queue/lobby/match status always takes priority.
Reports expire after `ACTIVITY_TTL` (45 s) if the game closes or crashes. They do not create online games, scores or invites.
The launcher, friends list and website receive the resolved status through the existing APIs; no launcher UI update is needed.
Repeat the HTTP E2E check from the repository root with
`$env:RINKSIDE_ACTIVITY_ARTIFACT='out/offline-activity-e2e.json'; python -m unittest discover -s online/matchserver -p test_matchserver.py -k test_offline_activity -v`.
The JSON artifact records checked modes and scenarios. This verifies API behavior separately from asset detection.
A local Play Now gameplay check on 2026-11-28, with online play and Discord disabled, observed
`In menus` -> `Menus: Play Now` -> `Playing Play Now` through `/api/online`; evidence is in
`out/offline-activity-game.json` and `out/bench/offline-activity-20261128-133321/` (local artifacts).

In-memory report of the Blaze server (per slot, merged for readers; slot dropped after `PRESENCE_TTL` of silence): player statuses ("In menus", "Queue: <mode>", "Lobby: <mode>", "Playing <mode>"),
lobby rooms, games (id, mode, players, `playing`, `minutes`, `capacity`, `clubs`), and per-player scoreboards (and sides) from `/api/live`. Queries: `get`, `games`, `rooms`, `queues`, `game_players`, `game_playing`, `game_of`,
`room_mates`, `draining`, `slot_draining`, `blaze`, `any_games`, `snapshot` / `load` (the tunnel process copies it). Status text is built by `online/blazeserver/Presence.cs`.

### GlobalChat
Menus chat for signed-in players outside games; last 100 lines in memory, not logged (the Rust match server posts each line to its Discord webhook when set: `documentation/servers/discord-webhook.md`), `announce` posts as `RinkSide`.
`GameChat`: post-game rooms, one per Blaze game id, fed by the presence pushes (`note_games`: every name Blaze listed in
the game adds up); a room lives while the game is listed and `KEEP` (15 min) after, 50 lines, at most 2000 rooms, in
memory only. The game leaves its Blaze game when it reports the result, so its chat moves here for the post-game screens
(`online/client/social/chat.cpp`). The Rust match server has it too (`chat.rs`: `note_games`, `game_post`, `game_after`; its lines never go to
the webhook); conformance check `moderation.game_chat`.

### ReleaseGate, RestartWarning
`ReleaseGate(folder)` reads `<updates>/manifest.json` (Windows) or `<updates>/linux/manifest.json` and caches by mtime; no folder = no check. Old launchers sending no version are treated as <= `UNVERSIONED`.
`announcement()` yields a chat line once per new Windows release. `RestartWarning` stores a Unix time in `<db>.restart` (written by `--announce-restart` or the admin dashboard, cleared when a match server starts);
`text`/`notice` give the in-game corner message for up to `SHOWN_AFTER` (15 min) past the time.

### Discord: DiscordAuth, DiscordPictures, bot glue
`DiscordAuth` implements OAuth (`identify` scope) with a confirm step: the browser shows a short code (`ABC-123`) that the launcher/website also shows; only the browser that Discord redirected back (cookie) can confirm.
Modes: `login` (creates an account if the Discord id is unlinked, `register_discord`), `link`, `reset` (forgot password: must already be linked, returns a `reset` key valid 15 min). `fetch_profile` is the network call (tests replace it).
`DiscordPictures` thread refreshes name/picture of linked accounts via the bot token (one lookup per second; on open of RinkSide if older than 6 h; everyone daily); disables itself on 401.
`LocalBotData` adapts `Records`/`Accounts`/`Presence` for the in-process bot.

### AdminList, AdminDashboard
`AdminList` reads Discord ids from a file (re-read when mtime changes). `AdminDashboard` owns tables `online_samples` (sampled every 60 s, kept 90 days) and `admin_log`.

### PlayerCards
Draws the 1200x630 profile image with Pillow (fonts `web/fonts/Archivo-*.ttf`, rank art `web/ranks/<rank>.png`, logo `web/rinkside.png`). Cached up to 512 cards keyed by a version hash (`PlayerCards.version`) that is also placed in the `og:image` URL; Discord avatars (only `https://cdn.discordapp.com/`) cached 256.

### HTTP handler helpers
`_static` (ETag/304; `.html` is `no-cache`, others one hour), `_player_page` (rewrites meta tags in `index.html`), `_report`, `_desync_trace`, `_rosters`/`_rosters_info`, `_rink_stream`, `_discord_page` (no-store, frame denial, cookie handling).
Caches in `make_handler`: `lobbies_raw`, `players_raw`, `online_raw`. `status_of` resolves a player's display status (Blaze status, else "In menus" for a tunnel game, else "In launcher", plus "Playing GM Connected").

## tunnelsplit.py
Splits the UDP side so deploying the API never drops matches. Doc at the top of the file.
- `TunnelServer` (`--role tunnel`): `Tunnel` with `ApiLink` standing in for `Friends`/`Accounts`/GM Connected, `PulledGate` for releases, a local `Presence` loaded from the api every `PULL_EVERY` (2 s), and a control HTTP (`_control_handler`) with `X-Server-Key`: `GET /state` (`users`, `xuids`, `count`, `outdated`), `GET /verify?xuid=&ip=`, `POST /renamed`.
- `ApiLink`: calls `POST <api>/api/server/tunnel` with the ops above; remembers username -> XUID (renamed accounts).
- `TunnelClient` (`--role api`): `online_users`, `online_count`, `online`, `outdated_users`, `verify`, `renamed`; merges several tunnels, state cached `STATE_TTL` 1 s; a silent tunnel counts for `TUNNEL_ONLINE_TTL`.
- With the api down, forwarding continues for verified games; only new tickets, friends and invites fail (a game started meanwhile forwards once its ticket is checked); voice continues until the presence copy ages out.
- `TunnelClient._state` stamps its cache after the fetch, so a tunnel that timed out is cached for `STATE_TTL` like one that answered.
- Gotcha: `tunnelsplit` imports `matchserver` by name; `main()` registers `sys.modules["matchserver"]` so `__main__` is not duplicated.

## spectate.py
See also [../online/spectating.md](../online/spectating.md). Contents:
- `Observers`: polls Blaze `GET <blaze api>/spectatable` (header `X-Observer-Key`) every `WATCHERS_POLL` 5 s, only while Presence lists a game (`active`); entries expire after `WATCHERS_TTL` 20 s. `watchable`, `can_watch`, `watchers`, `delay`.
- `OtpLines`: `GET <blaze api>/players/<name>/otp` (header `X-Observer-Key`, 3 s), each slot in turn until one answers (they share the database); answers and 404s kept `OTP_TTL` 60 s, at most `OTP_MAX_CACHED` 4096 names. Serves `/api/players/<name>/otp`.
- `SlotObservers`: one `Observers` per Blaze slot; a draining slot's games are not offered (`can_watch`). `blaze_apis` parses `--blaze-api` (`a=<url>,b=<url>`).
- `RemoteSpectate`: website Watch to the account's running game. `request` stores one pending request per account (TTL `SPECTATE_TTL` 180 s), `pending` is the game's long-poll (cap `SPECTATE_MAX_HELD` 400 held), `ack`, `status`. A recent poll marks the game "open" (`CLIENT_TTL` 15 s). Results: `SPECTATE_RESULTS`.
- `clean_batch` / `RinkFeed`: validates and stores observer copies' rink batches (`RINK_KEEP` 90 batches per game, `RINK_MAX_GAMES` 64, idle 90 s), streams them as SSE with the game's delay, heartbeat 15 s, stream limit 4 h, 200 streams, 8 per viewer address (`RINK_STREAMS_EACH`).
Client-side counterparts: `online/client/spectating/spectate_remote.cpp`, `online/client/spectating/rink_feed.cpp`.

## telemetry.py
`Telemetry` validates lines against the contract (`valid`: `v==1`, `src` in `relay|blaze`, ids, only whitelisted fields in `FIELDS`/`EVENTS`; no addresses, ports or names; contract in `documentation/archive/netcode-plan-detail.md`), appends accepted lines to `telemetry-YYYY-MM-DD.jsonl` (UTC, pruned by `--telemetry-days`), and keeps recent games in memory.
- `quality(game)` / `recent_quality()`: per-player grade (`grade`: good/fair/poor from RTT, jitter, loss), used on `/api/lobbies` and `/api/status`.
- `board` / `events`: goals derived from scoreboard pushes (`/api/live`): a goal when exactly one side's score rises.
- `netstats` (`/api/netstats`): per-account numbers whitelisted by `NETSTAT_FIELDS` (incl. probe-build `l1b_*`, `r3_*`, digest chain fields), appended to `netstats-*.jsonl`; `admin()` summarises with `robust_summary` (per-account median, drops accounts beyond 3 IQR) and lists digests (`DIGEST_FIELDS`) unaveraged.
- Limits: `MAX_BODY` 256 KB, `MAX_GAMES` 500 (kept `GAME_TTL` 1 h), `QUALITY_TTL` 60 s, `TICK_HZ` 30 (loss denominator).

## ticklogs.py
Receives relay tick logs shipped by `rinkside-node` (see [../servers/blaze.md](blaze.md) for node keys). `parse_keys` reads Blaze's `NodeKeysFile` lines `<node id> <64 hex>`. `mac(key, uuid, offset, body)` = hex HMAC-SHA256 of `"rinkside-ticklog-v1" | uuid | offset (8 bytes big endian) | body`. `TickLogs.append(node, mac, uuid, offset, body)` appends to `<dir>/<uuid>.jsonl`:
400 bad uuid/offset, 403 bad MAC, 413 chunk (> 64 KB) or file (> 64 MB), 409 offset past end (answer carries `size`), 507 store full (`--ticklog-max-gb`, oldest files deleted first); an offset below the file size acknowledges bytes already stored. Files older than `--ticklog-days` are pruned hourly. The folder's size is kept as a running count (`_total`, counted again after each prune), so the folder is listed only when a write may pass the cap.

## namefilter.py
`USERNAME_RE`: 3-15 chars of `A-Za-z0-9_`, at least one letter, `_` not at ends or doubled (`fullmatch` it). `name_problem(name)` returns `None` or the player-facing message. `bad_word` normalises look-alikes (digits, `v/u`, `ph/f`, padding, repeats, reversed for `REVERSED`), checks `STRONG` anywhere, and `SHORT` words only after blanking the harmless words in `ALLOWED`/`_STRONG_ALLOWED` and respecting `_pieces` boundaries (`_`, capital after small letter). Used by `register`, `rename`, `register_discord`, `refused_names`. Tests: `test_namefilter.py`.

## discordbot.py
Standalone Discord bot (also imported by `matchserver.py`). Discord POSTs each slash command to `/api/discord/interactions`; `DiscordBot.handle` verifies the Ed25519 signature (`ed25519_verify`, pure-Python RFC 8032, timestamp within `MAX_AGE` 5 min) and answers with an embed. Commands (`BOT_COMMANDS`): `/leaderboard` (top 5), `/lobbies`, `/stats [player]` (own account via linked Discord id), `/status` (reused `STATUS_TTL` 20 s; degraded when match server > `SLOW_MS` or RTT/loss poor). `setup()` learns the public key (if not given) and registers commands via the Discord API with the bot token; if it fails, it is retried every 30 s (`SETUP_RETRY_SECONDS`) until it succeeds. The bot's HTTP handler has a 15 s socket timeout, and a negative or non-numeric `Content-Length` gets 400.
Run standalone (service `nhl-bot`): `python3 discordbot.py --match-server http://127.0.0.1:8470 --db matchserver.db --port 8475 --public-url <site> --discord-client-id <id> --discord-bot-token-file <file>`. `RemoteBotData` reads the match server's public API (2.5 s timeout) and opens the DB read-only for `name_for_discord`. `LocalBotData` (in `matchserver.py`) is the in-process variant.

### Report channels to GitHub issues (`IssueBot`)
In production it runs as its own service, `nhl-issues` (`--issues-only`: no slash commands, no HTTP port), apart from `nhl-bot`. Logs: `journalctl -u nhl-issues -f`.
Two implementations with the same flags, state file, issue text and log lines: `discordbot.py` (what the unit runs) and the Rust `rinkside-bot` (`online/rust/crates/matchserver/src/issuebot.rs`), which `nhl-rust on issues` puts in with a drop-in and `nhl-rust off issues` takes out ([rust-switch.md](rust-switch.md)). Either reads on from the other's `issuebot.json`. A change to one goes into the other too, and the rig's `--compare` checks it.
With `--issue-channels bug=<channel id>,suggestion=<channel id>` (or `mixed=<channel id>` for one channel with both: each message is sorted by the model's `kind`, else by `guess_kind`, a problem word such as crash/stuck/doesn't makes it a bug, a wish word such as add/would be nice a suggestion; production uses `mixed=` on #bugs-and-suggestions) and `--github-token-file` (a token with Issues read/write on `--github-repo`, default `rinkside15/Rinkside`), a thread polls those Discord channels every `--issue-interval` s (60) over the REST API with the bot token (no gateway connection) and files reports as issues labelled `bug` or `enhancement` plus `discord` (made on start). Discord side: the application needs the **Message Content** intent (developer portal, Bot) and View Channel + Read Message History in both channels; without the intent messages come back empty and the bot logs a warning and files nothing.

What a message becomes (`IssueBot.handle`), in order:
- Ignored: bots, webhooks, system messages, no text and no attachment.
- A **reply** to a message that is on an issue: a comment there (needs `REPLY_WORDS` 3 meaningful words or an attachment; "same", "+1" are dropped).
- The same person's next message in that channel within `FOLLOW_UP_S` (5 min): a comment on their last issue, unless it is long (12+ words) and unlike that issue (a new report).
- Chatter: fewer than `REPORT_WORDS` (5) meaningful words (2 with an attachment): ignored.
- Matches an **open** `discord` issue of the same kind (bug vs suggestion never mix): cosine word similarity, IDF-weighted over the open issues (`report_words`: lower case, rough stemming, stop words incl. game/bug/issue), at least `MATCH_SCORE` 0.25 (against the first report alone or with what comments added, the better) with `MATCH_SHARED` 3 shared words: a comment there, saying why (score and shared words) so a bad merge is easy to spot.
- Else a new issue: title from the first meaningful line (80 chars), the text quoted, attachments as links (Discord's expire), reporter name, link to the message, a `<!-- discord-message: id -->` marker.
- Every issue and comment carries the reporter's details (`IssueBot._details`, from `RemoteBotData.reporter` via `--db`, read-only): Discord name and id, post time (UTC), RinkSide username (linked Discord, with a profile link), release and platform of their newest game ticket, their newest 3 "Report a problem" logs in `reports/` (`<time>-<username>.log`), and a `journalctl -u nhl-match ... | grep -i <username>` line from an hour before the post. An unlinked Discord says so (ask them for their username); no uploaded log says to ask for one. Word matching ignores this section.

**OpenAI judging** (`OpenAIJudge`, optional): with `--openai-key-file`, the last two steps are decided by `--openai-model` (default `gpt-5.4-nano`, `reasoning_effort: none`, strict JSON schema `OpenAIJudge.SCHEMA` so `kind` is never left out, max 80 output tokens; a question asking for something the game lacks counts as a suggestion): is it a report, which listed issue is the same problem, and a clean title. It sees only messages that passed the chatter filter and no reply/follow-up rule took, with the `AI_CANDIDATES` 8 best word-matching open issues of that kind (`AI_SNIPPET` 240 chars each) and how many files are attached; about 230 tokens a call. At most `--openai-daily` (200) calls a UTC day, counted in the state file (`ai`: day, calls, tokens); past that, or on any OpenAI error or a made-up issue number, word similarity decides. Its comments say "the same bug (<model>)".

Text is made safe for GitHub (`_gh_safe`: `@name`, `#123`, `GH-123`, HTML entities and `github.com` addresses get a zero-width space, so no one is pinged and no issue linked). A ticket's version and platform come from the client, so only `[0-9A-Za-z.+-]{1,32}` and `windows`/`linux`/`macos` are shown, else `?` (`_release`). A redirect to another scheme, host or port gets no token, and one from https to http is not followed (`_Redirects`). Edits and deletions in Discord are not followed. Closed issues are never matched, so a report of a fixed bug opens a new issue.

State in `--issue-state` (production `/opt/nhl/match/issuebot.json`): each channel's last message read, message -> issue (newest 4000 kept), words added by comments, per-message retry counts. Saved after every GitHub change, so a restart neither refiles nor forgets. First start (no state) begins at the newest message; `--issue-backfill N` also files each channel's last N (max 100). A GitHub error leaves the channel at that message for the next round (in order); after `TRY_LIMIT` 3 tries the message is skipped. 429s (Discord or GitHub) are waited out. `--issue-dry-run` logs what it would do and writes nothing (handy with `--issue-backfill` to see how real messages would group).

E2E rig: `py online/matchserver/issuebot_rig.py` runs the real bot against stand-in Discord, GitHub and OpenAI APIs (`--discord-api`, `--github-api`, `--openai-api`), about 30 s, four scenarios side by side (`--only`):
- `reports`: first start, follow-up, reply, similar report, a different crash kept apart, chatter/bot/empty ignored, suggestion vs bug, a GitHub 500 retried, a Discord 429, ping escaping, restart; OpenAI is down, so word similarity decides.
- `odd`: a full state file, 130 open issues, equal scores, text in many scripts and separators, 320 seeded random messages, 620 of chatter at once, failing APIs (refused, rate limited, dropped, redirected, empty or broken answers), and text or tickets that try to ping, link or mark up.
- `judge`: every kind of answer a model can give, then the daily limit.
- `start`: flags, exit codes, backfill, dry run, the bot beside the slash commands.

It writes `<out>/report.md` (every issue and comment, then the checks) and `result.json`. `--bot <exe>` runs `rinkside-bot` instead of `discordbot.py`, `--then python|<exe>` swaps the bot at the restart, and `--compare <an earlier --out>` needs all it did to be identical (POST bodies, state file, request headers, log lines, exit codes; `compare.txt`). Checking the Rust port:

    py -3.12 online/matchserver/issuebot_rig.py --out out/issuebot-rig/python
    py -3.12 online/matchserver/issuebot_rig.py --out out/issuebot-rig/rust --compare out/issuebot-rig/python --bot <rinkside-bot exe>

Use Python 3.12 or later for that, as production does: its `sum()` rounds differently from 3.11's, which picks another of two issues with the same words. `--openai-key-file <file> --out out/issuebot-rig-live` runs `reports` with the real model (~9 calls, ~2,100 tokens).

## web/ files
Static files served by `Handler._static` (path traversal blocked by checking `WEB_ROOT`). No build step.

| File | Purpose |
|---|---|
| `web/index.html` | single-page website (~1600 lines of inline CSS/JS): hero with live count and the accounts and games so far; sections `#online` (ranks, online and in-game counts, no names), `#lobbies` (games, Watch button, 2D rink via `EventSource` on `/api/rink/<id>/stream`, `#results` of every mode, cards to the three leaderboards), `#start`, `#discord`; `#versus` (the ranked board by period, `#boardPeriod`) and `#eashl` (the player boards, `#prosPeriod`, `#prosBoard`, then `#clubs`) are shown alone (`showPage`, `data-page`); sign-in/account/friends cards; profile view at `/player/<name>` (client-side route). Calls `/api/online`, `/api/lobbies`, `/api/results`, `/api/summary`, `/api/hut/clubs`, `/api/leaderboard`, `/api/eashl`, `/api/players/<name>[/history|/vs/..]`, `/api/me`, `/api/login`, `/api/friends`, `/api/discord/*`, `/api/account/username`, `/api/password`, `/api/spectate`, `/api/spectate/status`. Session in `localStorage` key `rs-session`; theme key `rs-theme`. Meta tags are rewritten per player by `_player_page` |
| `web/admin.html` | admin dashboard (tabs Overview, Matches, Players, Log); calls `/api/admin/*` (me, overview, history, matches, club-games, players, role, verified, reset-username, reset-avatar, moderation, ban, unban, mute, unmute, restart, log); Players tab has Reset Username / Picture buttons (confirm first), a Status column (Banned / Chat muted / Voice muted), a "Banned or muted" filter and a Moderate dialog |
| `web/hut.html`, `hut.js`, `hut-cards.js`, `hut.css` | the HUT tab: (browsers keep the scripts an hour: raise the `?v=` in hut.html with every change to one; zamboni.gg's proxy replaces `location.pathname` in them by the address without `/rinkside`, so hut.js reads `location.href`) leaderboard, auction house, packs and a player's team with its games (results, and the record against each opponent). A signed-in player's own team (name, abbreviation, logo, coins, collection, selling, renaming) is at the top; one without a team sees only what is public. `hut-cards.js` names and draws a card from the card database's `cards.json` (read from its own site; a card it lacks is drawn from the server's rating and name) and sorts best first. The page asks again every 5 s (auctions), 8 s (a team) or 20 s, and right after everything the player does |
| `web/packs/*.webp` | the store's pack pictures out of the game (`tools/content/hut_pack_art.py`): a wrapper by the pack's `ArtId` with one of ten players over it, as the store screen puts them together |
| `web/favicon.png`, `logo.svg`, `rinkside.png`, `og-image.png` (default share picture), `l.png`, `r.png` | brand and icon images |
| `web/ranks/*.png` | rank badges (`rookie`, `prospect`, `starter`, `all-star`, `hall-of-fame`), also used by the share card and bot thumbnails |
| `web/fonts/Archivo-{Medium,Bold,ExtraBold}.ttf`, `OFL.txt` | fonts for `PlayerCards` (SIL OFL) |

## Database schema (SQLite, `--db`)

| Table | Created in | Columns (summary) |
|---|---|---|
| `users` | `Accounts` | `id`, `username` (UNIQUE NOCASE), `pw_salt`, `pw_hash` (scrypt), `created`, `role`, `verified`, `discord_id` (unique when set), `discord_name`, `discord_avatar`, `discord_checked`, `avatar_blocked` (picture an admin took down), `card_bg` (equipped card background, default `classic`; grants are `scorer_cards`), `name_color` (picked name color, default `auto`), `pw_set`, `id_name` (unique when set), `renamed_at`, `main_id` (unique when set; staging) |
| `card_redeems` | `Accounts` | `id`, `user_id`, `card`, `redeemed` (one row per random card background redeemed; index on user) |
| `sessions` | `Accounts` | `token_hash` (sha256), `user_id`, `expires` |
| `game_tickets` | `Accounts` | `ticket_hash`, `user_id`, `expires`, `version`, `platform` |
| `name_history` | `Accounts` | `user_id`, `name`, `changed`, `by_admin` (an admin reset: name held for good) (index on name) |
| `friends` | `Friends` | `user_id`, `friend_id`, `accepted`, `created` |
| `matches` | `Records` | `id` (UUID text), `mode`, `host_id`, `guest_id`, `created`, `status`, `host_score`, `guest_score`, `reported_at`, `resolved_at`, `host/guest_elo_change`, `host/guest_elo_after`, `forfeit_by` |
| `stats` | `Records` | `user_id`, `rating`, `games`, `wins`, `losses`, `draws`, `goals_for`, `goals_against`, `ranked_games` |
| `eashl_clubs`, `eashl_games` | `Records` | club record (wins, losses, otl, goals) and finished club games |
| `online_samples` | `AdminDashboard` | `t`, `online`, `in_game`, `games`, `searching` |
| `admin_log` | `AdminDashboard` | `id`, `t`, `admin`, `action`, `target`, `detail` |
| `sanctions` | `Moderation` | `id`, `user_id`, `kind` (`ban`/`chat`/`voice`), `hwid`, `reason`, `created`, `until` (NULL: until lifted), `admin`, `linked_to`, `lifted`, `lifted_by` (index on user, kind) |
| `hwids` | `Moderation` | `user_id`, `kind` (`tpm`/`smb`/`dsk`/`mac`), `hash`, `first_seen`, `last_seen` (key user, kind, hash; index on kind, hash) |

Migrations are in-place `ALTER TABLE ... ADD COLUMN` guarded by `PRAGMA table_info`; `PRAGMA user_version` is 1 after the ranked-only records rebuild. Passwords, session tokens and tickets are stored only as hashes.
Files next to the DB: `<db>.restart` (restart warning), `reports/` (logs, `reports/desync/`), `telemetry/`, `ticklogs/`, `gmconnected.db`.

## Rust port (`online/rust/crates/matchserver`)
Production runs it (`nhl-match`, `nhl-bot`, `nhl-tunnel`) since 2026-12-02 ([rust-switch.md](rust-switch.md)); staging
and a rollback run `matchserver.py`. A change to one needs the same change in the other.
Binary `rinkside-match` (`cargo build --release -p rinkside-match` in `online/rust`). It is meant to
replace `matchserver.py` in its systemd unit with nothing else changed. It takes the same flags and
one-shot commands, the same routes, answers and error messages, and the same database: it opens a Python
server's DB as is (with SQLite's foreign keys off, as Python's `sqlite3` leaves them, so a database edited by hand
takes the same writes), and existing scrypt passwords, sessions and game tickets keep working (harness check
`db.written_by_the_other_impl`, both ways). Module map,
seam contracts and its HTTP differences (keep-alive, HTTP/1.1 answers): the crate's `README.md`.

- Ported:
  - accounts (sessions, tickets, renames, roles, verified, Discord helpers, staging link, admin resets,
    XUID collision refusal), friends, records and Elo, presence, global chat, release gate, restart warning
  - rate limits and the namefilter
  - offline activity (`POST /api/activity`, `Presence::activity`, `get` falls back to it; harness check
    `records.offline_activity`, which waits out the 45 s expiry)
  - every route of `_dispatch` the features below don't own, with the three response caches
  - the static files and player page, reports and sync traces, the roster pack
  - the UDP tunnel (`--role all`, kinds 1-15, voice, limits) and `tunnelsplit` (`--role tunnel` with its
    control HTTP, `ApiLink`, the presence pull and pulled release gate; `--role api` merging tunnels).
    A Rust tunnel works with a Python api and the reverse (harness check `mixed.tunnel_and_api_other_impl`).
    Threading and the few differences from Python: the crate README's "Game tunnel".
  - spectating (Blaze watcher lists per slot, website Watch, the live rink's server-sent events),
    telemetry (on by default; the JSONL files byte for byte Python's on Linux) and tick logs. Deviations,
    all on inputs no sender produces, are listed in the crate's `README.md`.
  - the admin dashboard: `AdminList`, the online sampler and every `/api/admin/` route
  - Discord sign-in with the confirm step, the picture refresh, and the bot in-process
  - the share cards (PNG drawn with tiny-skia and ab_glyph, not Pillow) and the player page's og:image tags
  - `discordbot.py` as the second binary `rinkside-bot`, with its flags: the `nhl-bot` and `nhl-issues` units
    only swap the executable
- Deviations (the README's "Discord, admin and share cards"): the in-process bot's `/status` works
  (Python's always says "Status unavailable": `LocalBotData` has no `status()`); cards match Python's
  layout, not its bytes; a Discord picture must be a PNG.
  - GM Connected (`/nhl16_hm/`, `--league-port`, `--gmc-template`): every route, the same
    `gmconnected.db` (either implementation opens the other's), and the tunnel lookups `league_mates` /
    `note_invite`, custom rosters (`/api/gmc/roster`; `nhlng-roster-meta.xml` beside the binary) and league
    deletion (`/api/gmc/leagues`, the 90-day cleanup; `gmconnected/delete.rs`). Its own
    JSON record type keeps a parsed league smaller than serde_json would; see
    [../online/gm-connected.md](../online/gm-connected.md) "Rust port"

## Deployment
(Details in [../workflows/deploy-and-operations.md](../workflows/deploy-and-operations.md).)
- Production (`tools/deploy/setup.sh`, runs as user `nhl` under `/opt/nhl`): systemd units `nhl-match` (`matchserver.py --role api --db /opt/nhl/match/matchserver.db --rosters ... --server-key-file /opt/nhl/server.key --updates /opt/nhl/updates` plus Discord, admin, staging, watch args; `MALLOC_ARENA_MAX=2`), `nhl-tunnel` (`--role tunnel`; setup leaves a running one alone so matches survive, restart it by hand when `tunnelsplit.py` or `Tunnel` changes), `nhl-bot` (`discordbot.py`, port 8475, when a domain and bot token exist), plus Blaze slots (`nhl-blaze@a/b`) and `nhl-redirector`.
- Secrets live in files under `/opt/nhl` (`server.key`, `discord.secret`, `discord-bot.token`, `observer.key`; mode 600) and are passed by `--...-file` flags. `admins.txt` lists admin Discord ids. `staging.url` holds the staging address.
- Ports: TCP 8470 (HTTP behind Caddy), UDP 47801 (tunnel), control port 47802 (loopback only), 8475 (bot, loopback).
- Caddy (generated by `setup.sh`): domain -> `/updates/*` file server, `/download*` redirects, `/api/discord/interactions` -> bot (when present), everything else -> `127.0.0.1:8470` (with compression except the rink event stream; this catch-all route also sets `X-RinkSide-Conn`, replacing any value the client sent). When a domain is set, `nhl-match` runs with `--host 127.0.0.1`. Plain `:80` `/nhl16_hm/*` -> `127.0.0.1:8470` with `X-RinkSide-Conn` for GM Connected, other port 80 hosts 404.
- Staging (`tools/deploy/staging/compose.yml`): services `match` (`--role api`, `--main-server-url`, Blaze slots a/b `--blaze-api`, `--observer-key-file`) and `tunnel` (`--role tunnel --control 0.0.0.0:47802 --api-url http://match:8470`); staging address `rinksidestaging.customrl.dev`. A deploy recreates `match` only; the tunnel runs the release `./tunnel-release` links to.
- Local run: `python online/matchserver/matchserver.py --db matchserver.db --http-port 8470`; Pillow optional (`python3-pil` is installed by setup.sh).
- Tests: `python -m unittest discover -s online/matchserver -v` (`test_matchserver.py`, `test_split.py`, `test_slots.py`, `test_spectate.py`, `test_telemetry.py`, `test_ticklogs.py`, `test_namefilter.py`, plus gmconnected tests).

## Gotchas
- Results come only from the Blaze server (server key); there is no player-facing result route. Casual `versus` games are history only; only `ranked_versus` moves rating/records.
- `/api/players` is cached and rebuilt after any write (floor `PLAYERS_REBUILD_MIN`); `/api/lobbies` is cached 1 s; `/api/online` 2 s.
- `server_posts` idempotency is in memory: after a restart a retried post gets `"already recorded"` from the records instead of the first answer.
- Presence, chat, Discord flows and spectate requests are lost on restart; players are online in menus only by recent signed-in requests (`ONLINE_TTL` 120 s).
- `Handler._dispatch` is one long if/elif chain: route order matters (for example `/api/players/<...>` prefix after `/api/players`, `/api/server/telemetry` GET vs POST are separate branches, `/api/rink/...` only matches when the rink is enabled, `/api/netstats`/`/api/ticklog` only when telemetry/tick logs are on, `/api/friends` only when friends exist).
- `Accounts` has one lock shared by every table (`Friends`, `Records`, `AdminDashboard` reuse it), so a slow query blocks all of them.

## IP log

`ip_log` (one row per account, kind and address: `first_seen`, `last_seen`, `times`) records where accounts are seen from, for
telling accounts apart (alts, ban evasion). `Accounts.note_ip` writes it, at most once per `IP_LOG_EVERY` (600 s) per row:
`web` = every signed-in request (`_user`, the address from `X-Forwarded-For` behind the local proxy), `game` = a game's
tunnel address when its ticket is checked (`ticket_info(ticket, ip)`; a `--role tunnel` process sends `ip` with the `ticket`
lookup). Read it with `--ips USER` or `GET /api/admin/ips/<name>`. Separate from `hwids`: addresses are shared (CGNAT,
households) so they never feed hardware-ban linking. Covered by the privacy policy (`web/privacy.html`). Ported to the Rust server (production): `crates/matchserver/src/accounts.rs` `note_ip` / `ip_report`.

## Live renames and scorer card grants

A rename (the player's own, an admin's edit or reset) is followed without a restart: the match server posts
`/<id>/players/<old name>/sign-out` to every Blaze API (`--blaze-api`, observer key) in the background, Blaze closes that
session unless the player is in a game or a search, and the game's next sign-in gets the new name (Blaze takes the
verified account name). The game itself re-reads its name from `/api/me` every minute (`online/client/profile/account.cpp`), so its chat,
voice, vote kick and rating card follow; the console profile's gamertag stays until a restart. Python only signs out on the
player's own rename. The profile (`/api/players/<name>`) lists granted scorer cards as `scorer_cards`.

## Roles

Gamertag roles live in the `roles` table (`name` COLLATE NOCASE, `color`, `glow`, `created`); `users.role` holds the name.
`BUILTIN_ROLES` (`dev`, `donator`) are seeded at start with their original colours; they can be recoloured but not renamed
or deleted (`dev` also gates `/api/auth/dev` on the staging server). Admins add and edit the rest on the admin page's Roles
tab (`admin roles`). A profile's `tag` (`Records.player`) is the role's colour and glow, else the rank's (`NAME_TAGS`); the
Blaze server copies it into the game's name tags (`RankedPlayerDisplay`), so a change shows in game at the next fetch, with
no game release. `--set-role` accepts any role in the table.
