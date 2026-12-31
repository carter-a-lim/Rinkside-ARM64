# Spectating

Spectating is part of the running game. Nobody starts a separate copy of the game to watch.

- **In the game (contract C8).** The game's online lobby lists matches in progress as live. Joining one makes you a spectator inside your own game. The game and server agents write this part: `online/client/observer*`, the Blaze server and the relay.
- **From the website (contract C10).** Press **Watch** on a live game, and your open game joins it as a spectator by itself, by the same in-game path.
- **On the website.** Each live game shows how many people are watching it and, when an operator runs one, a live 2D rink.

Spectating is live: there is no delay (Blaze sends 0 s). Team Play, Versus, HUT and full 12-player lobbies can be watched (observer spec 6.7). What the spectator sees in the game's menus and HUD is in [spectate-ui.md](spectate-ui.md); the ordered first-run checks for everything are in [spectating-test-plan.md](spectating-test-plan.md).

Nothing here has been run yet. See "Not verified" at the end.

## For viewers

### Watch in the game

1. Start the game the usual way from the RinkSide launcher and go online.
2. Open **Online > Lobby**, then the lobby for the game's mode (Team Play, Versus...).
3. Matches in progress are listed as live. Pick one to watch it.

The Watch button of the website's cards for watchable games says the same thing when pointed at ("Watch it in your game: Online > Lobby > ... lobby, then pick this match.") and show how many people are watching.

### Watch from the website

1. Sign in on the website, with the same account as in the RinkSide launcher.
2. Press **Watch** on a live game. Only games the in-game lobby can show have the button.
3. Your game, open and online, joins the match by itself. Keep the page open and it says how it went:

| The page says | Meaning |
|---|---|
| Your game is joining… | Your game took the request and is joining. |
| Open RinkSide to watch: it will join within a minute. | Your game hasn't checked in lately. Start it from the launcher and go online: it picks the request up if that happens within a minute. |
| Joined: enjoy the match. | You're watching. |
| You're in a match: finish it first. | Your game is playing a match, so it didn't leave it. |
| Couldn't join: go online in your game, then press Watch again. | Your game is open but not online. |
| Couldn't join. | The join failed, or a minute passed with no answer. |

Not signed in, Watch offers sign-in and shows the in-game way instead.

How it works:

1. The website calls `POST /api/spectate {"gameId"}` with your website session. The match server keeps one request per account for 60 s.
2. Your game waits on the match server for it with a long-poll (`GET /api/spectate/pending?wait=25`, with the account token the launcher gave it; `online/client/spectating/spectate_remote.cpp`). The server holds the request up to 25 s and answers the moment a Watch comes, so an open game costs about 2 requests a minute. After a failure the game waits 5 s, doubling up to 2 minutes.
3. It hands a request to the in-game join (`nhl::observer::RequestSpectate`, contract C9) and reports back with `POST /api/spectate/ack`.
4. The website asks `GET /api/spectate/status` every 2 s, for up to a minute.

### Live rink on the website

Press **Live rink** on a game that has one. A rink drawn from above shows:

- the home team in blue;
- the away team in red;
- the puck in black (white in the dark theme).

Above it are the score, period and clock. Only games an operator runs a rink copy for have the button (see below).

## For operators

### Match server (`online/matchserver/matchserver.py`)

| Setting | Environment fallback | What it does |
|---|---|---|
| `--blaze-api http://<host>:<ApiServerPort>/<ApiServerIdentifier>` | `RINKSIDE_BLAZE_API` | The Blaze server's API, e.g. `http://127.0.0.1:8082/nhl14`. |
| `--observer-key-file <file>` | `RINKSIDE_OBSERVER_KEY` | The Blaze server's `ObserverKey`. With this key and `--blaze-api`, the match server reads the watchable games every 5 s (`GET <blaze api>/spectatable`), with their mode and spectators, but only while Blaze's presence report lists a game. The website's Watch needs it. |
| `--rink-key-file <file>` | `RINKSIDE_RINK_KEY` | The key rink copies post with. The live rink is on only with it. |

Routes (the module docstring has the full list):

- `GET /api/lobbies` gives each game `"watchable": true|false` and `"watchers": ["@Observer1", ...]` when the list is on. With a rink key it also gives `"rink": true|false`. The website shows Watch and the in-game how-to line only on watchable games.
- `POST /api/spectate`, `GET /api/spectate/pending`, `POST /api/spectate/ack` and `GET /api/spectate/status`: the website's Watch, above.
  - All four take the account's sign-in token.
  - At most 10 presses per account every 5 minutes (`SPECTATES_PER_ACCOUNT`, `SPECTATE_WINDOW`).
  - `pending?wait=N` is held up to 25 s (`SPECTATE_HOLD`). At most 400 polls are held at once (`SPECTATE_MAX_HELD`); past that the server answers 204 at once and the game waits 5 s before asking again.
  - Requests live in memory, so a restart drops them.
- `POST /api/rink/<gameId>` (header `X-Rink-Key`) takes one batch a second.
  - The server keeps the last 90 batches per game and checks every field.
  - Up to 64 games at once.
- `GET /api/rink/<gameId>/stream` serves server-sent events.
  - One event per batch, sent as soon as it arrives (the batches are a second long).
  - A `: keepalive` comment every 15 s.
  - An `end` event once the game has gone quiet for 90 s.
  - At most 200 streams at once, each on its own server thread.
  - The server encodes each batch once and writes the same bytes to every viewer. Between batches and heartbeats a stream's thread sleeps on its game's wake-up, so an idle viewer costs no CPU.

Behind Caddy, neither route needs an extra setting. Caddy flushes `text/event-stream` responses at once, and by default has no read timeout that would cut a 25 s long-poll.

### Load on a small server

The match server shares a 2-core host with Blaze, the website and the relays, so the spectating paths keep their work small:

| Path | What it costs |
|---|---|
| An open, online game waiting for a Watch | One held request every 25 s, about 2 a minute, instead of 20 with a 3 s poll. A held request is a sleeping thread: no CPU. |
| Signed-in requests (the long-poll, the website) | The sign-in is looked up in the database at most once a minute per token (`AUTH_CACHE_TTL`); otherwise a SHA-256 and a dictionary lookup. Signing out, a password change and a rename drop it at once. |
| `GET /api/lobbies` (every visitor, every 15 s) | Built at most once a second and sent to everyone as the same bytes (`LOBBIES_CACHE_TTL`). A presence, live-score or telemetry post rebuilds it at once. |
| Live rink viewers | One JSON encoding per batch however many watch; a viewer's thread wakes only for its own game's batches and heartbeats, instead of 4 times a second. |
| The spectatable poll | Every 5 s while Blaze lists a game; nothing when no game is on. |
| A website tab | No timers while hidden: the lobby and who's-online refreshes, the Watch status checks and the rink all pause, and resume when the tab is shown. The Watch status checks run only while a request is pending, and stop on a final answer. |

### Blaze server

`ObserverKey` in `zamboni-config.yml`, the same secret as the match server's observer key. The relay host also needs `NHL_DEDICATED_OBSERVER_KEY` set to it (observer spec, section 2).

### The rink feed: `tools/e2e/rink_observer.ps1`

The website's rink comes from copies of the game that the operator runs. Players never see or start them.

Each copy:

- uses the internal observer mode (`NHL_OBSERVER=1` set at launch, below);
- watches one match;
- posts the positions it sees (`online/client/spectating/rink_feed.cpp`).

Run the script on a Windows PC that has the game installed and a GPU. Every copy renders the game; there is no headless observer yet. The copies can't run on the 2-core server that hosts the match server, Blaze and the relays: run them on a separate gaming PC. Only their once-a-second posts reach the server.

`-BlazeApi` must be `https://` or a loopback address. Reach the server's Blaze API through an SSH tunnel: `ssh -N -L 8082:127.0.0.1:8082 <user>@<server>`.

```powershell
$env:RINKSIDE_OBSERVER_KEY = "<ObserverKey>"
$env:RINKSIDE_RINK_KEY = "<rink key>"
powershell -File tools\e2e\rink_observer.ps1 -Game "C:\Games\NHL Legacy\nhllegacy.exe" `
  -MatchServer https://example.org -BlazeApi http://127.0.0.1:8082/nhl14 -BlazeHost 192.0.2.1
```

What the script does:

- Every 15 s it reads `/api/lobbies`.
- For each game being played that has no copy yet, it mints an observer straight from Blaze (`POST <blaze api>/observers`, internal) and starts a copy with the feed on.
- It stops a copy two minutes after its game leaves the list.
- It stops itself and every copy after `-Hours` (default 12).

Each copy binds the game's fixed ports, so one PC runs one copy at a time. To run more, pass `-BindIps "192.0.2.10,192.0.2.11"`: one copy per listed address, each set as that copy's `NHL_ONLINE_IP`.

### Internal observer mode (test rig and rink feed only)

`NHL_OBSERVER=1` set at launch makes a copy of the game a hidden observer of one match. It is not how players watch: they use the in-game lobby. Only the test rig (`otp_match.ps1 -Observer`) and `rink_observer.ps1` set it.

| Variable | Value |
|---|---|
| `NHL_OBSERVER` | `1` |
| `NHL_OBSERVER_TOKEN` | the minted token, `<gameId>:<expiry>:<mac>:<name>` |
| `NHL_OBSERVER_STREAM` | the relay, `<host>:<port>` |
| `NHL_OBSERVER_MODE` | `teamplay`, `versus` or `hut` |
| `NHL_PROFILE_NAME` | the observer name, `@Observer<n>` |
| `NHL_ONLINE`, `NHL_ONLINE_SERVER` | `1` and the Blaze host |
| `NHL_RINK_FEED` | the match server's base URL; turns the rink feed on |
| `NHL_RINK_FEED_KEY` | the rink key |
| `NHL_RINK_FEED_SCALE` | multiplies every coordinate (default 1). Set it to 0.3048 if the game turns out to use feet. |

### The rink batch (contract C6)

```json
{"t": 123456, "hz": 10, "samples": [
  {"puck": [x, y, z], "players": [[side, num, x, y], ...], "score": [home, away], "period": 2, "clock": 754.0}, ...]}
```

- `side` is 0 for home (objects 0-19) and 1 for away (objects 20-39).
- `num` is the index within the team, 0-19. It is not the jersey number.
- A player's `x, y` are world x and z. The puck keeps world x, y (height) and z.
- `score`, `period` and `clock` come from the on-screen scoreboard (`online/client/match/live_score.cpp`). They are `null` until one shows.
  - `period`: 1-3, 4 for OT, 5 for 2OT.
  - `clock`: seconds left.
- `t` is the copy's own sim tick (AD +0xA8), not the relay tick. It only orders batches.

## Not verified (to check on the first run)

- The game's world units are metres, with x along the rink's length. The website draws a 61 x 26 m rink. If the dots crowd the centre or fall off the ice, set `NHL_RINK_FEED_SCALE`.
- Benched players stand outside the boards, so the website leaves them out.
- The rink feed reads guest memory from its own thread, roughly 1,200 `ReadProcessMemory` calls a second. A sample can mix two ticks, which at worst is a display glitch.
- The in-game join can be started from the poller's worker thread (C9 says its API takes any thread), and RequestSpectate's Started means the join began. The website reports Started as "Joined".

## Contract changes

None.
