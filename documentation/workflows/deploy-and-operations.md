# Deploy and operations

How RinkSide's online services are installed, updated, rolled back and watched, on production (one Linux VM, systemd) and on staging (a VPS, Docker Compose), plus the GitHub Actions that build, test and release. Everything lives under `tools/deploy/` (production scripts, `staging/` for staging, `test/` for container tests), `tools/` (`release.ps1`, `stage.ps1`, `deploy_staging.ps1`) and `.github/workflows/`. The servers being deployed are documented in `documentation/servers/blaze.md`, `documentation/servers/zamboni.md` and `documentation/servers/matchserver.md`; the launcher and release packaging in `documentation/launcher-and-release.md`; local rigs and tests in `documentation/workflows/testing-and-rigs.md`.

Paths and names below use placeholders: `<server>` is the production domain, `<IP>` a VM address, `<staging domain>` the staging subdomain (`rinksidestaging.customrl.dev`). The production SSH target and its layout are in the operator's private notes, not in the repo. Production is read-only for agents unless the user says otherwise.

## Where is ...

| Concept or task | File and symbol |
|---|---|
| Production installer (all systemd units, Caddy, firewall, DB, configs) | `tools/deploy/setup.sh` (installed layout in section 1) |
| Blue/green Blaze deploy and rollback | `tools/deploy/blaze_deploy.sh` (installed as `/usr/local/sbin/nhl-blaze-deploy`) |
| Build the server tarball | `tools/deploy/build_package.ps1` |
| Build the Rust server packages (Blaze slot package, match server and bot) | `tools/deploy/build_rust_package.sh`; the switch: `documentation/servers/rust-switch.md` |
| Publish a launcher/game release as an update | `tools/deploy/publish_update.ps1` (+ `tools/deploy/link_kept.sh` on the server) |
| Publish roster pack and picture packs | `tools/deploy/publish_rosters.ps1` (+ `tools/deploy/art_install.sh` on the server) |
| Full release (build game + launcher, package, publish, GitHub release) | `tools/release/release.ps1`, `.github/workflows/release.yml` |
| Release machine (self-hosted runner) setup | `tools/deploy/setup_runner.ps1` |
| Staging release (dev accounts only) | `tools/release/stage.ps1` |
| Staging server install | `tools/deploy/staging/install.sh`; compose in `tools/deploy/staging/compose.yml` |
| Staging deploy command on the VPS | `tools/deploy/staging/deploy.sh` (`/usr/local/sbin/rinkside-staging-deploy`) |
| Staging deploy from CI / by hand | `.github/workflows/deploy-staging.yml` / `tools/deploy/deploy_staging.ps1` |
| Run the servers on a Windows PC | `tools/deploy/run_local_server.ps1` |
| CI checks | `.github/workflows/ci.yml`, `.github/workflows/ci-linux.yml` |
| Container tests of the deploy scripts | `tools/deploy/test/slots.sh`, `tools/deploy/test/staging.sh`, `tools/deploy/test/stubs/`, `tools/deploy/test/fault/cp`, `tools/deploy/test/host/ln` |
| Warn players before a restart | `matchserver.py --announce-restart N` (section 9.1) |
| Production ports | section 1.2; `setup.sh` `open_port` calls |
| Logs | section 9.2 |
| Existing prose docs | `tools/deploy/README.md`, `tools/deploy/staging/README.md` |

## 1. Production layout (installed by setup.sh)

One Linux VM (Ubuntu 22.04+, x64 or ARM; `setup.sh` picks the runtime id from `uname -m`: `linux-arm64` or `linux-x64`). Everything is under `/opt/nhl`, run by the system user `nhl` (home `/opt/nhl`, shell nologin).

### 1.1 Folders and files

| Path | What |
|---|---|
| `/opt/nhl/slots/a`, `/opt/nhl/slots/b` | The two Blaze slots (blue/green). Each: `build/` (self-contained `blazeserver`), `zamboni-config.yml`, `game-server-provider-config.yml`, `result-queue/`, HUT files, `logs/`, and the transient `drain` file |
| `/opt/nhl/slots/active` | One line: the active slot's core port (`16767` = a, `16768` = b). The redirector reads it on every sign-in, so switching restarts nothing |
| `/opt/nhl/slots/migrated` | Marker: the one-time switch from the single `nhl-blaze` has run |
| `/opt/nhl/slots/.deploy.lock` | `flock` file `blaze_deploy.sh` holds so two deploys cannot overlap |
| `/opt/nhl/redirector/` | The redirector: its own `build/blazeserver` copy and `zamboni-config.yml` (`RedirectorOnly: true`, `RedirectTargetFile: /opt/nhl/slots/active`, plus `CoreServerIp`/`ListenIp`/`CertPath`/`CertPassword` copied from slot a) |
| `/opt/nhl/match/` | The match server: `matchserver.py` and its modules, `web/`, `matchserver.db`, `latest.nhlpack` (roster pack), `gmc-template.json.gz` (GM Connected template, optional), `discordbot.py` |
| `/opt/nhl/updates/` | Launcher updates Caddy serves at `https://<server>/updates/`: `manifest.json`, `<version>/` folders, `download/`, `art/`, `linux/`. Owned by the SSH user so `publish_update.ps1` can upload and prune |
| `/opt/nhl/server.key` | Shared secret: Blaze -> match server result posts, and the tunnel's control/API calls (`MatchServerKey`, `--server-key-file`, `X-Server-Key` header). Created once, mode 600 |
| `/opt/nhl/db.key` | PostgreSQL password of role `nhl` (database `rinkside`, Hockey Ultimate Team clubs) |
| `/opt/nhl/discord.secret` | Discord application client secret ("Sign in with Discord"); optional, mode 600 |
| `/opt/nhl/discord-bot.token` | Discord bot token (keeps linked players' pictures current; enables the `nhl-bot` service when a domain is given); optional |
| `/opt/nhl/issue-channels` | One line `bug=<channel id>,suggestion=<channel id>` or `mixed=<channel id>`: the Discord report channels `nhl-bot` files as GitHub issues (with the next file); optional |
| `/opt/nhl/github-issues.token` | GitHub token with Issues read/write on `rinkside15/Rinkside`, for the report channels; optional, mode 600 |
| `/opt/nhl/openai.key` | OpenAI API key: a small model judges the report channels' reports and duplicates (`--openai-key-file`, max 200 calls a day); optional, mode 600 |
| `/opt/nhl/admins.txt` | Discord ids allowed into `https://<server>/admin`, one per line; re-read on change, empty = nobody. Created with a comment line if missing |
| `/opt/nhl/staging.url` | One line: the staging address handed to dev accounts (`--staging-url-file`). Created with the staging default on first run; edit to move staging |
| `/opt/nhl/observer.key` | Blaze's `ObserverKey`; when present the match server is started with `--blaze-api a=...,b=...` and `--observer-key-file` (spectating, `documentation/online/spectating.md`) |
| `/opt/nhl/blaze/` | The pre-slot single Blaze; left in place after migration (to go back to one Blaze) |
| `/swapfile` | 1 GB swap created on small VMs when none exists |
| `/etc/systemd/system/*.service` | Units below |
| `/etc/caddy/Caddyfile` | Written by `setup.sh` only when a domain is given |
| `/etc/systemd/journald.conf.d/rinkside.conf` | `SystemMaxUse=1G` (the journal had grown past 3 GB) |
| `/usr/local/sbin/nhl-blaze-deploy` | Installed copy of `blaze_deploy.sh` |

Key and token files are chowned `nhl` and set to mode 600 by `setup.sh` (new keys and secret-bearing configs are created under `umask 077`, so they are never readable by others even if a later step fails). Ownership: `nhl` owns everything inside `/opt/nhl` except `updates/` (the publishing SSH user's), but `/opt/nhl` itself, `/opt/nhl/slots` and `slots/active` are `root` (755 / 644), so a compromised service cannot swap the update folder Caddy serves, plant links where `nhl-blaze-deploy` writes, or redirect sign-ins. `/opt/nhl/match` (accounts database, reports, GM Connected database) is mode 700.

### 1.2 Services and ports

| Service | Ports | Role |
|---|---|---|
| `nhl-redirector` | TCP 42124 | Blaze redirector; answers every sign-in with the core port in `slots/active`. `Restart=always` |
| `nhl-blaze@a` / `nhl-blaze@b` | TCP 16767 / 16768 (core); API 8082 / 8083 (match server reads it on loopback); relay callback 3939 / 3941; game-server provider control 3737 / 3738 (these six loopback only); UDP and TCP 17600-17649 (a) / 17650-17699 (b) for Online Team Play game servers (TCP: each relay's spectator stream and players' faceoff checkpoints) | Blaze server (`online/blazeserver`), one slot active, the other idle or draining. `Restart=on-failure` so a drained slot (exit 0) stays down |
| `nhl-match` | TCP 8470 (with a domain: loopback only, `--host 127.0.0.1`, everything comes through Caddy) | Match server `--role api`: accounts, stats, rosters, website, admin |
| `nhl-tunnel` | UDP 47801 (control port 47802, loopback) | Match server `--role tunnel`: game tunnel and voice. Run apart so restarting `nhl-match` never drops a match |
| `nhl-bot` | TCP 8475 (Caddy routes `/api/discord/interactions` to it) | `discordbot.py`; only installed with a domain and a bot token |
| `postgresql` | 5432 loopback | Hockey Ultimate Team (database `rinkside`, role `nhl`) |
| `caddy` | TCP 80, 443 | HTTPS, update files, downloads; only with a domain |

Cloud firewall (not managed by the repo): allow TCP 8470 (or 80/443 with a domain), 42124, 16767, 16768, UDP 47801, UDP and TCP 17600-27699. Slot b's TCP 16768 is the easy one to forget.

### 1.3 Unit files written by setup.sh

Written fresh on every run (hand edits to units are overwritten). Every unit also has `UMask=0077` and `NoNewPrivileges=yes`.

- `nhl-blaze@.service`: `User=nhl`, `WorkingDirectory=/opt/nhl/slots/%i`, `ExecStart=/opt/nhl/slots/%i/build/blazeserver`, `Environment=DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1`, `StandardInput=null`, `Restart=on-failure`, `RestartSec=3`, After `postgresql.service`.
- `nhl-redirector.service`: same shape, `WorkingDirectory=/opt/nhl/redirector`, `ExecStart=/opt/nhl/redirector/build/blazeserver`, `Restart=always`.
- `nhl-tunnel.service`: `python3 /opt/nhl/match/matchserver.py --role tunnel --server-key-file /opt/nhl/server.key`, `LimitNOFILE=65536` (as `nhl-match`: idle sockets are held up to a 60 s timeout), `Restart=always`.
- `nhl-match.service`: `Environment=MALLOC_ARENA_MAX=2` (less memory kept after big GM Connected uploads), `matchserver.py --role api --db /opt/nhl/match/matchserver.db --rosters /opt/nhl/match/latest.nhlpack --server-key-file /opt/nhl/server.key --updates /opt/nhl/updates` followed by the optional fragments below. `LimitNOFILE=65536`, `Restart=always`.
- `nhl-bot.service` (only with domain + bot token): `discordbot.py --match-server http://127.0.0.1:8470 --db /opt/nhl/match/matchserver.db --port 8475 --public-url https://<domain> --discord-client-id <id> --discord-bot-token-file /opt/nhl/discord-bot.token`; After `nhl-match`.
- `nhl-issues.service` (when `/opt/nhl/discord-bot.token`, `/opt/nhl/issue-channels` and `/opt/nhl/github-issues.token` exist): `discordbot.py --issues-only --db ... --discord-bot-token-file ... --issue-channels <file's line> --github-token-file /opt/nhl/github-issues.token --issue-state /opt/nhl/match/issuebot.json` (+ `--openai-key-file /opt/nhl/openai.key` when it exists); the Discord report channels to GitHub issues, apart from the slash commands. `nhl-rust on issues` runs it on `rinkside-bot` instead (drop-in `nhl-issues.service.d/rust.conf`), `nhl-rust off issues` goes back. Logs: `journalctl -u nhl-issues -f`.

Match server argument fragments (`$discord_args$gmc$staging$watch$listen`), each decided at `setup.sh` run time:

| Fragment | When |
|---|---|
| `--gmc-template /opt/nhl/match/gmc-template.json.gz` | the package brought a template (else GM Connected is off) |
| `--public-url https://<domain> --discord-client-id <id> --discord-secret-file /opt/nhl/discord.secret` | a domain argument was given |
| `--discord-bot-token-file /opt/nhl/discord-bot.token` | always (the file may not exist) |
| `--admins-file /opt/nhl/admins.txt` | always |
| `--no-discord-bot` | domain + bot token present (the bot is then the `nhl-bot` service) |
| `--staging-url-file /opt/nhl/staging.url` | always |
| `--blaze-api a=http://127.0.0.1:8082/nhl14,b=http://127.0.0.1:8083/nhl14 --observer-key-file /opt/nhl/observer.key` | `/opt/nhl/observer.key` exists |
| `--host 127.0.0.1` | a domain argument was given |

Because fragments are baked into the unit, adding `observer.key`, a bot token or a template later needs a `setup.sh` re-run (which restarts `nhl-match`) to take effect.

### 1.4 Slot configs written by setup.sh

`slot_config <slot> <core port> <API port> <relay callback port> <provider port> <relay from> <to>` runs on every `setup.sh` and forces keys with `setkey` (replace, or append when missing):

| Key | Slot a | Slot b |
|---|---|---|
| `Slot` | `a` | `b` |
| `CoreServerPort` | 16767 | 16768 |
| `ApiServerPort` | `'8082'` | `'8083'` |
| `CoreServerZProtocolPort` | 3939 | 3941 |
| `HostRedirectorInstance` | false | false |
| `DrainFile` | `/opt/nhl/slots/a/drain` | `/opt/nhl/slots/b/drain` |
| `GameServerProviders.this.ZProtocolPort` (and `game-server-provider-config.yml` `ZProtocolPort`) | 3737 | 3738 |
| `PortRangeStart` / `PortRangeEnd` (provider config) | 17600 / 17800 | 17800 / 18000 |

Slot a's first-time `zamboni-config.yml`: `CoreServerIp: auto`, `LogLevel: Info`, `ZamboniTopology: PeerHosted`, `StartLocalGameServerProvider: true`, `MatchServerUrl: http://127.0.0.1:8470`, `MatchServerKey: <server.key>`, `NewsTitle: RinkSide`, `RequireVerifiedPlayers: true`, `NewsText`, and `DatabaseConnectionString` (Postgres, password from `db.key`). First-time `game-server-provider-config.yml`: `MatchmakingServers: [127.0.0.1]`, `PublicIp: auto`, `ZProtocolPort`, `PortRangeStart/End`. Slot b starts from a copy of slot a's yml files. Older configs are patched (`StartLocalGameServerProvider: false` -> true, `PublicIp: 127.0.0.1` -> auto). The keys are read by `online/blazeserver/Slots.cs` and the zamboni config classes (see `documentation/servers/blaze.md`). Config changes take effect only when that slot starts: edit both slots, then deploy, rather than restart the active slot.

### 1.5 Caddy (only with a domain)

`setup.sh <domain>` installs Caddy if missing, writes the new config to `/etc/caddy/Caddyfile.new` and checks it with `caddy validate` (on failure it exits before anything is stopped, Caddy keeps its config), keeps the old file as `Caddyfile.bak`, moves the new one in place, then `systemctl reload caddy` (restart only if Caddy is not active; a failed reload leaves the running Caddy on its old config):

- Site `<domain>`: `/download` redirects (a Linux, non-Android user agent goes to `/updates/download/rinkside-setup-linux`, everything else to `/updates/download/RinkSide-Setup.exe`; `/download/windows`, `/download/linux`, `/download.zip` redirect likewise, the last to `RinkSide.zip`). Security headers (HSTS, nosniff, X-Frame-Options DENY, Referrer-Policy). `handle /updates/*`: `file_server` rooted at `/opt/nhl` with `precompressed gzip`, `Content-Disposition attachment` for `/updates/download/*`, and an explicit octet-stream type for the extensionless Linux setup. When the bot is on, `handle /api/discord/interactions` goes to `127.0.0.1:8475`. Everything else: `reverse_proxy 127.0.0.1:8470` with `header_up X-RinkSide-Conn {http.request.remote}` (as on port 80: a client-sent value is replaced, and GM Connected never falls back to knowing a ticketless request's player by its address alone) and `encode zstd gzip` limited to html/css/js/json/svg (not the rink's event stream).
- Site `:80` (GM Connected): the game asks for leagues over plain HTTP on port 80 with an empty Host. `handle /nhl16_hm/*` is proxied to `127.0.0.1:8470` with `header_up X-RinkSide-Conn {http.request.remote}` (the game sends its ticket on a connection's first request only; the match server keys later requests by that connection); anything else gets 404.

### 1.6 Firewall

`open_port` (iptables, saved with `netfilter-persistent` if present) opens TCP 42124, 16767, 16768, UDP 47801, UDP and TCP 17600:27699, TCP 8470 without a domain and TCP 80/443 with one. Ports 3737, 3738, 3939, 3941 and the slots' APIs 8082, 8083 are DROPped for non-loopback interfaces (reach an API from another PC through an SSH tunnel). Rules are only ever added: an ACCEPT for 8470 from an earlier run stays, but with a domain the match server then listens on loopback only.

### 1.7 setup.sh step order and behaviour

Usage: `sudo ./setup.sh [domain]` from the unpacked package. Re-runnable.

1. Root and CPU checks; installs `python3` and `python3-pil` (the profile-link preview picture; the site works without it).
2. Creates user `nhl` and folders. Detects the legacy single Blaze (`/opt/nhl/blaze/zamboni-config.yml` present and no `slots/migrated`) and, if so, copies its yml/txt files into slot a and the certificate file named by `CertPath` (default `gosredirector_mod.pfx`) into the redirector folder.
3. `install_build` puts the package's `blazeserver-<rid>` into `slots/a/build` and `redirector/build` only where none exists (Blaze updates go through `nhl-blaze-deploy`). Installs `blaze_deploy.sh` as `/usr/local/sbin/nhl-blaze-deploy`. Copies the package's `matchserver/` over `/opt/nhl/match/` (this updates the match server and its `web/`). `latest.nhlpack` is taken only on a first install (`publish_rosters.ps1` keeps the live one current).
4. Creates `server.key`, slot configs, swap, PostgreSQL (role and database), `db.key`, slot b, the redirector config, `slots/active` (default 16767).
5. Writes the Blaze and redirector units, builds the match server argument fragments, writes the tunnel, match and bot units, opens the firewall, writes Caddy (with a domain), sets the journal limit (restarting `systemd-journald` only when that file changed).
6. Only now stops anything: stops `nhl-match`; if the legacy `nhl-blaze` unit is enabled or active, `disable --now` it (ends matches on it, once); moves the legacy `result-queue` into slot a; touches `slots/migrated`.
7. `daemon-reload`; `enable --now nhl-tunnel` (does not restart a running tunnel: restart it by hand when `tunnelsplit.py` or the Tunnel in `matchserver.py` changes, which drops matches through it), `nhl-match`, `nhl-redirector`, the active slot (a running one keeps its matches); restarts `nhl-bot` if installed. Prints status and the launcher address.

A failed run leaves the services of before running; run it again. A re-run restarts `nhl-match` (brief website/API gap, no match ends) but neither Blaze slot nor the redirector nor the tunnel. The redirector's build (`/opt/nhl/redirector/build`) changes only by hand (copy a build, `systemctl restart nhl-redirector`: sign-ins fail for a few seconds, no match ends).

## 2. build_package.ps1: the server tarball

`powershell -ExecutionPolicy Bypass -File tools\deploy\build_package.ps1 [-RosterPack <file>] [-GmcTemplate <file>] [-OutDir out\server-package]`. Defaults: roster pack `out\matchserver\latest.nhlpack`, GM Connected template `out\gmc-template.json.gz` (made with `tools/content/gmc_template.py`), output `out\server-package`.

Produces `out\server-package\nhl-server.tar.gz` containing `nhl-server/`:
- `blazeserver-linux-arm64/`, `blazeserver-linux-x64/`: `dotnet publish online\blazeserver\BlazeServer.csproj -c Release -r <rid> --self-contained true -p:PublishSingleFile=true -p:InvariantGlobalization=true` (the VM needs no .NET).
- `matchserver/`: every module of `online/matchserver/` except its tests (`test_*`) and rigs (`*_rig.py`), plus `web/` and `gmc-template.json.gz`, and (for GM Connected custom rosters) `tools/content/gmc_template.py`, `tools/content/gmc_template32.py`, `tools/content/roster_xbox.py`, `tools/content/data/nhlng-roster-meta.xml` beside them (the staging workflow copies the same four). The script then loads the modules from the package alone and stops when one is missing.
- `latest.nhlpack` (warns and omits if missing), `setup.sh`, `blaze_deploy.sh`, `backup_db.py` (rewritten with LF endings: Linux cannot run a CRLF script).

BlazeServer needs the sibling repos `BlazeSDK`, `ZamboniCommonComponents`, `ZProtocol` next to the checkout (`online/blazeserver/README.md`; pinned commits in `.github/workflows/ci.yml`).

## 3. Deploying production components

All as root on the server unless noted. Upload with `scp out/server-package/nhl-server.tar.gz <ssh target>:`.

| Component | Command / action | Effect on live matches |
|---|---|---|
| Whole package, first install | `tar xzf nhl-server.tar.gz && sudo nhl-server/setup.sh <server>` | none first time; migrating from the single Blaze ends its matches once |
| Match server + website | re-run `setup.sh`, or copy `online/matchserver/matchserver.py` and `web/` to `/opt/nhl/match/` and `systemctl restart nhl-match` | matches go on (the tunnel is separate). Pages in `web/` alone need no restart |
| Blaze server | `nhl-blaze-deploy nhl-server.tar.gz` (section 4) | never ends a match |
| Discord bot only | `scp online/matchserver/discordbot.py <target>:/opt/nhl/match/discordbot.py`, then `systemctl restart nhl-bot` | none; it registers its commands on start. It reads the match server's public API and, read-only, its database, so a change needing new match server data needs a match server update too |
| Tunnel code (`tunnelsplit.py`, Tunnel in `matchserver.py`) | `systemctl restart nhl-tunnel` by hand | drops matches through the tunnel: warn first |
| Redirector build | copy a build to `/opt/nhl/redirector/build`, `systemctl restart nhl-redirector` | sign-ins fail for seconds; no match ends |
| Roster pack / pictures | `publish_rosters.ps1` (section 6.3) | none; launchers pick up on next game / in background |
| Launcher + game release | `publish_update.ps1` / `tools/release/release.ps1` (section 6) | none |
| Slot config (news text etc.) | edit both `slots/<slot>/zamboni-config.yml`, then run a Blaze deploy | do not restart the active slot (ends its matches) |

Always warn players first for anything that restarts a live service (section 9.1).

## 4. blaze_deploy.sh: blue/green Blaze deploy and rollback

Installed as `nhl-blaze-deploy`. Usage: `nhl-blaze-deploy <nhl-server.tar.gz>` or `nhl-blaze-deploy --rollback` (no argument, `-h` or `--help` prints the header comment). Root only. Environment overrides for tests: `NHL_ROOT` (default `/opt/nhl`), `NHL_MATCH_URL` (default `http://127.0.0.1:8470`).

Helpers: `port_of <slot>` (a=16767, b=16768), `api_of <slot>` (a=8082, b=8083), `running <slot>` (`systemctl is-active nhl-blaze@<slot>`), `drain <slot dir>` (removes `drain`, then creates it with `set -C`, so never through a link the service account put in its slot folder; left root's, Blaze only checks it exists), `report <slot>` (POSTs `{"op":"presence"}` with `X-Server-Key`, given to curl on stdin (`-H @-`) so the key is never on a command line, to `<match>/api/server/tunnel` and prints `"<age s> <games> <draining>"` or `none`; this is the slot's last presence report to the match server).

Flow:
1. Takes `flock -n` on `slots/.deploy.lock` (else "another deploy is running"). Requires both slots' configs to exist. Reads `slots/active` to find `old` (active) and `new` (idle).
2. Package mode: refuses if the idle slot is still running (still draining; wait for exit or use `--rollback`). Checks the tarball: at most 300 MB, no absolute or `..` paths, only plain files and directories (a `tar -tvzf` line not starting with `-` or `d` is refused), contains `blazeserver-<rid>/blazeserver`. Stops the idle slot (it may be crash-restarting), swaps the build whole: `build.new` -> `build`, previous `build` -> `build.old`, keeping the slot's `build/logs`. Chowns to `nhl`.
3. Rollback mode: requires `<new>/build/blazeserver`; the idle slot's build is the one before.
4. Starts the slot (`reset-failed`, `start`), or, if it still runs (draining), removes its `drain` file so it takes games again. Waits up to 90 s for health: its API answers `http://127.0.0.1:<api>/<ApiServerIdentifier or nhl14>/status`, its presence report at the match server is newer than the drain-file removal (age < now - since - 2 s) and says not draining, and the unit is running. An older report proves nothing.
5. Unhealthy: prints the last 30 journal lines; a slot that was running (a rollback to a draining slot) gets its `drain` file back, otherwise it is stopped; in package mode its build goes to `build.bad` and `build.old` is restored (so `--rollback` never starts the failed build). Exit 1, players stay on the old slot.
6. Healthy: removes `build.old`; atomically writes the new core port to `slots/active` (tmp file + `mv`); creates `slots/<old>/drain` (owner root, via `drain`); `systemctl enable` the new slot and `disable` the old one (only the active slot starts at boot). Prints the active slot, how many games the old one still holds, and `Undo: nhl-blaze-deploy --rollback`.

Drain: the old slot (Blaze reads `DrainFile`; see `documentation/servers/blaze.md`) starts no new game, keeps every match and game server to the end, exits 0 when none is left or after `DrainMaxMinutes` (180). systemd leaves it down. Two deploys in a row are refused while the old slot still drains: wait until `systemctl is-active nhl-blaze@<slot>` says inactive.

What players see: in a match on the old slot nothing, plus an "Update ready: Finish your match, then restart RinkSide." notice (the game asks every minute); in menus of the old slot, creating/joining/searching a game is refused with "Client version and server version out of sync, please update your game." (`online/client/network/version_refusal.cpp`; seen for Create Session, the join and search texts are untested per the README); when the old slot exits the game loses its online connection and a restart signs in to the new slot. The website's Watch button leaves out the old slot's games.

Leftover result posts: a drained slot waits for unsent result posts, but exits after `DrainMaxMinutes`, and a reboot during a drain stops it for good. Unsent posts remain in `/opt/nhl/slots/<slot>/result-queue/` until that slot next starts. Check with `ls /opt/nhl/slots/*/result-queue/`; to send them now run `systemctl start nhl-blaze@<slot>` (its drain file is still there, so it takes no games, sends the posts and exits 0). A post sent twice counts once (the match server keeps each post's key). Not automated: the active slot reads its queue folder only at start.

The first switch from the single `nhl-blaze` is the one disruptive step (1.7 steps 2 and 6); warn players first.

## 5. Staging (tools/deploy/staging and the staging workflow)

Staging runs on a VPS under Docker Compose behind that machine's system Caddy, separate from production. Layout on the VPS (`dir=/srv/rinkside-staging`):

| Path | What |
|---|---|
| `compose.yml` | copy of `tools/deploy/staging/compose.yml` (project name `rinkside-staging`) |
| `.env` | `DB_PASSWORD`, `STAGING_DOMAIN`; optional `MAIN_SERVER_URL` (main server whose dev sessions sign in here via `/api/auth/main`; empty = off). Mode 600 |
| `config/server.key`, `config/observer.key` | secrets (server key; Blaze ObserverKey) |
| `data/slots/a`, `data/slots/b`, `data/slots/active` | slot working dirs (configs, drain file, logs) and the active-port file |
| `data/redirector`, `data/match` (`matchserver.db`), `data/pg` | redirector config, match data, Postgres data |
| `releases/<YYYYmmdd-HHMMSS>/` | unpacked packages (`blaze/`, `match/`) |
| `current`, `slot-a`, `slot-b`, `redirector-release`, `tunnel-release` | symlinks to releases the containers mount read-only |
| `updates/` | launcher update files (dev accounts only) |

### 5.1 compose.yml

Services: `db` (`postgres:16-alpine`, user `nhl`, database `rinkside`); `blaze-a` and `blaze-b` (anchor `x-blaze`: image `mcr.microsoft.com/dotnet/runtime-deps:8.0`, uid 10001, working dir `/work` = `data/slots/<slot>`, binary `/app/blaze/blazeserver` from `./slot-<x>/blaze:ro`, `restart: on-failure`, depends on `db` and `match`); `redirector` (same image, `restart: unless-stopped`, `./redirector-release/blaze`, `./data/slots` mounted at `/slots:ro`, TCP 42124); `match` (`python:3.12-slim`, `matchserver.py --role api --db /data/matchserver.db --server-key-file /config/server.key --public-url https://${STAGING_DOMAIN} --main-server-url ${MAIN_SERVER_URL:-} --tunnel-url http://tunnel:47802 --blaze-api a=http://blaze-a:8082/nhl14,b=http://blaze-b:8083/nhl14 --observer-key-file /config/observer.key`, `MALLOC_ARENA_MAX=2`, published only on `127.0.0.1:8470` for Caddy); `tunnel` (`--role tunnel --control 0.0.0.0:47802 --api-url http://match:8470`, UDP 47801, runs `./tunnel-release`). Every service logs through anchor `x-logging` (`json-file`, `max-size: 20m`, `max-file: 3`); a service takes it when it is next created (the redirector and tunnel only when recreated by hand).

Published ports: TCP 42124; TCP 16767 and 16768; UDP+TCP 17600-17609 (slot a relays; the TCP side carries each relay's spectator stream) and 17610-17619 (slot b); UDP 47801; HTTPS 443 via Caddy. The VPS host firewall must allow them. Staging provider ranges are narrower than production's (10 ports per slot).

### 5.2 install.sh

`./install.sh <staging domain> <deploy public key file>` as root from a copy of the folder (`scp -r tools/deploy/staging <vps>:/tmp/rinkside-staging-setup`). Re-runnable; keeps secrets, data and configs. Requires Docker and a system Caddy with one file per site. It:
- creates folders, installs `compose.yml` and `/usr/local/sbin/rinkside-staging-deploy`;
- creates `.env`, `config/server.key`, `config/observer.key` once, under `umask 077` (slot a's first `zamboni-config.yml`, which holds the server key and database password, too);
- creates Blaze configs (`MatchServerUrl: http://match:8470`, DB host `db`, `NewsTitle: RinkSide staging`, port range 17600-17619, `ObserverKey` appended when missing) and applies the same `slot_config` keys as production but with `DrainFile /work/drain` and ranges 17600-17610 / 17610-17620; takes over a single-Blaze `data/blaze` into slot a if present (copies its `*.yml`, moves its `result-queue`);
- writes `data/redirector/zamboni-config.yml` (`CoreServerIp: auto`, `RedirectorOnly: true`, `RedirectTargetFile: /slots/active`);
- creates user `rinkside-deploy` whose `authorized_keys` line is `command="sudo /usr/local/sbin/rinkside-staging-deploy",restrict <key>`, plus a sudoers drop-in allowing only that command;
- writes `/etc/caddy/rinkside-staging.caddy` and appends one `import` line to the Caddyfile (backup `Caddyfile.bak-rinkside-staging-<time>`); validates with `caddy validate` and restores on failure; reloads Caddy;
- `docker compose pull -q db blaze-a match tunnel`, then starts what it can: with an existing `current` release it creates missing `slot-a`/`redirector-release`/`tunnel-release` links, runs `up -d --remove-orphans db blaze-a redirector match` and `up -d --no-recreate tunnel`; otherwise only `up -d --remove-orphans db`.

Staging Caddy site: HSTS, nosniff and X-Frame-Options headers (no Referrer-Policy); `/updates/*` uses `forward_auth 127.0.0.1:8470 { uri /api/auth/dev; header_up X-RinkSide-Conn {http.request.remote} }` (the launcher's Bearer token must belong to a staging account with role `dev`; others get 401/403), then `file_server` from `/srv/rinkside-staging` with gzip precompressed; everything else is `reverse_proxy 127.0.0.1:8470` with the same `encode` rules as production and `header_up X-RinkSide-Conn {http.request.remote}` on every request, as production's site (staging has no `:80` site and no `/download` redirects). The DNS record must be DNS-only (not Cloudflare-proxied): Blaze and UDP traffic do not pass through Cloudflare's proxy. Grant the dev role: `docker compose exec match python3 /app/match/matchserver.py --db /data/matchserver.db --set-role <name> dev`.

How devs find staging: production's `/opt/nhl/staging.url` feeds the match server's `/api/staging` (dev accounts only) and the launcher shows a "Use the staging server" switch. Switching uses `/api/auth/main` on staging, which asks the main server whether the session belongs to a dev.

### 5.3 deploy.sh (rinkside-staging-deploy)

Reads a `.tar.gz` from stdin (max 300 MB via `head -c`) holding `blaze/` (self-contained linux-x64 build) and `match/` (`online/matchserver`). `STAGING_DIR` overrides the folder (tests). Steps:
1. Finds the active and idle slot from `data/slots/active`; refuses if `blaze-<idle>` still runs (still draining).
2. Safety checks as `blaze_deploy.sh`: unsafe paths, links/special files; requires an executable `blaze/blazeserver` and `match/matchserver.py`; extracts to `releases/<id>`; `chmod -R a+rX,go-w` (containers run as uid 10001).
3. Under an `ERR` trap that calls `rollback`: relinks `current` and `slot-<idle>` to the new release (atomic via `ln -sfn` + `mv -T`); creates `redirector-release` and `tunnel-release` only if absent (never recreated by a deploy); removes the idle slot's `drain` file; `docker compose up -d --force-recreate match blaze-<idle>`; `up -d --no-recreate redirector tunnel`.
4. Health (60 tries, 1 s apart, run inside the `match` container): the idle slot API `/nhl14/status` answers and the match server's `presence` for the idle slot has age < 15 s and not draining. Unhealthy: `rollback` (stop idle slot, relink previous, recreate `match`), exit 1.
5. Switch: writes `data/slots/active`, touches `data/slots/<old>/drain`. Prunes releases: keeps the three newest and every release still linked. Prints `deployed <id>`.

Updating the staging redirector or tunnel: `ln -sfn "$(readlink current)" tunnel-release && docker compose up -d --force-recreate tunnel` (the tunnel recreate drops matches through it). Installing the slot layout over a single-Blaze staging removes the old container (`--remove-orphans`) and ends its matches.

### 5.4 deploy-staging.yml and tools/deploy/deploy_staging.ps1

`.github/workflows/deploy-staging.yml` ("Deploy staging"): triggers on pushes to branch `staging` touching `online/blazeserver/**`, `online/zamboni/**`, `online/matchserver/**` or the workflow itself, and on `workflow_dispatch`. Concurrency group `deploy-staging`, no cancel. On `ubuntu-latest`: checks out the repo (as `nhl-legacy-recomp`) and the sibling repos `BlazeSDK` (a pinned commit, branch nhl14legacy-compatability), `ZamboniCommonComponents` and `ZProtocol` at pinned commits; .NET 8; publishes Blaze linux-x64; copies `online/matchserver` to `match`, removes `__pycache__`, tars `blaze match`; writes the SSH key from secret `STAGING_DEPLOY_KEY` and `known_hosts` from `STAGING_KNOWN_HOSTS`, and runs `ssh -i ~/.ssh/deploy -o IdentitiesOnly=yes rinkside-deploy@$STAGING_HOST < staging.tar.gz`. The forced command means the key can only run the deploy; Compose, user, mounts and ports stay on the VPS. Secrets: `STAGING_DEPLOY_KEY`, `STAGING_KNOWN_HOSTS`, `STAGING_HOST`.

`tools/deploy/deploy_staging.ps1 [-Ssh vps] [-PackOnly]` does the same by hand: `dotnet publish`, packs with an inline Python `tarfile` script (Windows `tar` drops the execute bit `deploy.sh` checks; `match/` is `git ls-files` of `online/matchserver/` including untracked non-ignored files, converted to LF; `.gitignore` keeps runtime files such as `*.db`, `.env`, `*.key`, `reports/` and `admins.txt` out of it), writes `out\staging\staging.tar.gz`, and pipes it with `cmd /c "ssh <target> /usr/local/sbin/rinkside-staging-deploy < pkg"` (cmd's redirect, since PowerShell 5.1 re-encodes binary pipes). Keep it in step with the workflow. `-PackOnly` stops after packing.

### 5.5 Staging launcher releases (tools/release/stage.ps1)

`powershell -File tools\release\stage.ps1 -Version 0.9.0 [-Ssh vps] [-Key <file>]`: sets `NHL_SERVER_URL` to `$env:NHL_STAGING_URL` or `https://rinksidestaging.customrl.dev` for `tools\release\release.ps1 -NoPublish` and puts the old value back afterwards (`finally`; run from an open prompt it would otherwise stay for a later production release), then `tools\deploy\publish_update.ps1 -Root /srv/rinkside-staging/updates -Ssh <target>`. Production is not touched.

## 6. Publishing releases and rosters

### 6.1 publish_update.ps1

`publish_update.ps1 -Version X.Y.Z [-Stage <dir>] [-Zip <file>] [-Setup <file>] [-Ssh user@host] [-Key <file>] [-Platform windows|linux] [-Root /opt/nhl/updates]`. Defaults: Stage `out\release\RinkSide-<Version>` (`-linux` suffix for Linux); `-Ssh` and `-Key` default to `$env:NHL_PROD_SSH` and `$env:NHL_PROD_KEY` (no target in the repository); with neither `-Ssh` nor `NHL_PROD_SSH` the script throws. No key (or `-Key ""`) uses the SSH config's key, as for the staging alias.
1. Reads the live `manifest.json` over SSH; if its version folder exists, remembers each file's SHA-256.
2. Walks the stage folder (skips `server.txt`, each player's own setting), hashes every file, builds `manifest.json` (`version`, `published`, `files[{path,sha256,size}]`, `install` map: `payload/nhllegacy.exe` -> `nhllegacy.exe`, plus `rexruntime.dll`, `amd_fidelityfx_vk.dll`, `tunables_schema.tsv`). Changed files get a `.gz` copy (Caddy serves precompressed). Unchanged files go into `kept.txt` and are hard-linked on the server by `link_kept.sh`. Throws if the launcher (`RinkSide.exe`, or `rinkside` for Linux) is not at the top of the stage.
3. Uploads a tar, unpacks to `<Version>.new`, runs `link_kept.sh`, moves the version folder in (a folder of the same version, a republish, is renamed to `<Version>.old` first and removed after the switch, so it is missing only between two renames), replaces `manifest.json` last (the switch; launchers read it, `launcher/core/src/updater.rs`), and prunes old version folders (keeps the newest other one; only folders starting with a digit count, so `download`, `art`, `linux` are safe).
4. `-Zip` goes to `<Root>/download/RinkSide.zip` (Linux: `RinkSide-linux.tar.gz`); `-Setup` to `download/RinkSide-Setup.exe` (Linux: `rinkside-setup-linux`, mode 644). Atomic via a `.new` rename.
Linux releases go to `<Root>/linux/`. Any failing step throws; the manifest changes only after the version folder is in place.

### 6.2 link_kept.sh and art_install.sh (run on the server)

`link_kept.sh <live folder> <new folder> <list>`: hard-links each listed path (and its `.gz`) from the live release.
`art_install.sh <served folder> <uploaded folder>`: installs picture packs into `/opt/nhl/updates/art` so a syncing launcher never gets a 404: deletes `.nhlpack`/`.nhlpack.gz` chunk files that neither the served nor the uploaded index files list (chunks the new indexes stop listing stay until the next publish), moves new chunks in, deletes `option-*.json` the publish no longer has, switches the index `*.json` last (rename via `.new`).

### 6.3 publish_rosters.ps1

`publish_rosters.ps1 -Game <game folder> [-Name "Puck Peak 2026-27"] [-Ssh] [-Key] [-NoExpansion] [-NoJerseys2627]`. `-Ssh`/`-Key` default to `NHL_PROD_SSH`/`NHL_PROD_KEY` as in `publish_update.ps1` (throws with no target). Use the [December 30 staging inputs](../game/echl.md#december-30-release). The publisher includes the 401-team roster, menus and matching art by default. Pass `-NoExpansion` to package the staging content without the overlay.

Builds `out\rosters\latest.nhlpack` (`tools/content/roster_pack.py`) and picture packs (`tools/content/art_pack.py`, with `--option jerseys2627=out\jerseys2627` when that folder exists; without it and without `-NoJerseys2627` the script throws, because the server would lose the option). Uploads only chunks the server lacks (chunk names carry their SHA-256), pictures first, then `art_install.sh` switches the indexes; then installs `latest.nhlpack` to `/opt/nhl/match/latest.nhlpack` (`sudo install -o nhl`). No service restart: launchers fetch rosters before their next game.

### 6.4 tools/release/release.ps1, release.yml, setup_runner.ps1

`tools/release/release.ps1 -Version X.Y.Z [-NoPublish]` (version must match `\d+\.\d+\.\d+`). Env: `NHL_DEV_TREE` (checkout with `generated\` and `third_party\`; they are linked into the checkout as junctions), `NHL_BASE_PAYLOAD` (an earlier release's `payload\`, must contain `manifest.toml`), `NHL_SERVER_URL` (required, the address players use), `NHL_PROD_SSH` (required unless `-NoPublish`; checked before the build) and optionally `NHL_PROD_KEY` (both read by `publish_update.ps1`). Steps: link inputs; build the optimized game via `tools\build\_build_vk_opt.bat` (configure on first use; success detected by `BUILD_EXIT=0` in the output); build the Rust launcher, setup and installer with `launcher\build.ps1`; delete every entry in `out\release` not named `RinkSide-<Version>*` (only the newest release is kept on the PC); `tools\release\package_online.ps1 -Version -OptBuild -DevBuild -BasePayload -Server -Rust`; then `publish_update.ps1 -Zip out\release\RinkSide-<v>.zip -Setup out\release\RinkSide-Setup.exe`. Packaging itself is in `documentation/launcher-and-release.md`.

`.github/workflows/release.yml` ("Release"): triggers on tags `v*` or manual dispatch with input `version`. Concurrency `release`, no cancel. Job `release` runs on a self-hosted Windows runner labelled `nhl-release` (240 min), checks out with `clean: false` (incremental builds), derives the version (tag minus `v`, or the input; both reach the step as environment variables, never pasted into the script text, and anything but `\d+\.\d+\.\d+` stops the job; later steps read it as `$env:VERSION`), runs `tools\release\release.ps1`, then creates the GitHub release `v<version>` with `RinkSide-Setup.exe` and `RinkSide-<v>.zip` (or `gh release upload --clobber` when it exists). Job `linux` (ubuntu-22.04) builds the Linux launcher and setup with `launcher/build-linux.sh`, tars `online/rust/target/linux` as `rinkside-linux.tar.gz`, waits up to 4 hours for the Windows job to create the release (aborting if that job concluded non-success), and uploads it. Publishing the Linux release to the update server is separate (`tools/release/package_linux.ps1`, `publish_update.ps1 -Platform linux`).

`tools/deploy/setup_runner.ps1 -BasePayload <payload dir> -Server <url> -Ssh <user@host> [-Key <file>] [-DevTree] [-Dir]`: installs the latest `actions/runner` into `~\actions-runner-nhl`, registers it with the repository from the `origin` remote (needs `gh` signed in with admin rights) with label `nhl-release`, writes `.env` (`NHL_DEV_TREE`, `NHL_BASE_PAYLOAD`, `NHL_SERVER_URL`, `NHL_PROD_SSH`, `NHL_PROD_KEY`; a runner set up before needs the last two added by hand), and registers a scheduled task "NHL Legacy release runner" that starts it at logon in the user's session (it publishes with that user's SSH key).

## 7. Local server on a PC (run_local_server.ps1)

`powershell -File tools\deploy\run_local_server.ps1 [-RosterPack <file>] [-OpenFirewall]`. Data in `out\server-local\{blaze,match}`. Builds Blaze (Debug, `online\blazeserver\bin\Debug\net8.0\blazeserver.exe`) if missing, needs Python 3.10+, generates `server.key`, writes a minimal `blaze\zamboni-config.yml` (`StartLocalGameServerProvider: false`; no slots, no separate redirector), optionally opens the Windows firewall (TCP 8470, 42124, 16767; UDP 47801), and starts the match server and Blaze each in its own window. It is the single-process layout, not the production slot layout; for slot tests use `tools/deploy/test/slots.sh`.

## 8. CI

### 8.1 ci.yml ("CI")

Triggers: push and pull request on `master` and `staging`; concurrency cancels in-progress PR runs. The game itself is not built in CI (recompiled code and SDK build are not in git).
- `matchserver` (ubuntu): `python -m unittest discover -s online/matchserver -v`; `py_compile` of `tools/content/roster_xbox.py roster_default.py roster_pack.py gen_import_trace.py ui_patch.py xpr2.py art_x360.py art_pack.py`; `bash -n tools/deploy/setup.sh` (syntax only); in `tools/`: `python -m unittest test_bench_pair test_rig_report test_spectate_texts test_digest_compare test_probe_ticks`.
- `windows-tools` (windows): .NET 8 and `tools/tests/test_ranked_player_display.ps1` with the Roslyn `csc.exe` found by `vswhere`. `test_favorite_schedule.ps1` is not in CI (needs a header from the SDK checkout).
- `blazeserver` (ubuntu): checks out the repo to `nhl-legacy-recomp/` and siblings `BlazeSDK`, `ZamboniCommonComponents`, `ZProtocol` at pinned commits, then `dotnet publish` linux-x64 and linux-arm64 as the package does. Bump the pins in `ci.yml` and `deploy-staging.yml` together.

### 8.2 ci-linux.yml ("CI Linux")

Runs only on pushes/PRs to master/staging that touch `launcher/**` or the workflow itself, or by hand (about 17 minutes). ubuntu-22.04 (oldest supported system); installs webkit/gtk build libraries, Rust stable and `tauri-cli` (newest 2.x, cached by version), caches cargo, runs `bash launcher/build-linux.sh`, uploads `launcher/target/linux/` as artifact `rinkside-linux` only on master pushes, retained 1 day, `continue-on-error` (artifact storage once filled up). Releases do not use these artifacts.

### 8.3 Summary

| Event | Runs |
|---|---|
| push or PR to master/staging | `ci.yml` (+ `ci-linux.yml` if `online/rust` changed) |
| push to staging touching blazeserver/zamboni/matchserver | `deploy-staging.yml` |
| tag `v*` or manual dispatch | `release.yml` |
| GitHub release published by hand, or manual dispatch on its tag | `release-macos.yml` (only when `MAC_BUILD_ENABLED` is set; see [macos-release.md](../macos-release.md)) |

## 9. Runbooks

### 9.1 Warn players before a restart

Before anything that restarts live services, announce it. Every running game shows "The servers restart in N minutes" (top right, counts down once a minute) and the menus' chat says it once. Use the admin dashboard Overview ("Server restart warning"), or on the server:

`sudo -u nhl python3 /opt/nhl/match/matchserver.py --db /opt/nhl/match/matchserver.db --announce-restart 15`

`--announce-restart 0` cancels. The match server starting again clears it. With a new release published too, the notice says both (update RinkSide, and the servers restart in N minutes). Game builds from before the notice had titles show a restart-only warning under "New update available", newer ones under "Server restart".

### 9.2 Logs

| What | Command |
|---|---|
| Blaze slot | `journalctl -u nhl-blaze@a -f` (or `@b`; active slot: `cat /opt/nhl/slots/active`, 16767 = a) |
| Match server | `journalctl -u nhl-match -f` |
| Tunnel | `journalctl -u nhl-tunnel -f` |
| Redirector | `journalctl -u nhl-redirector -f` |
| Discord bot | `journalctl -u nhl-bot -f` (`-n 5 --no-pager` after a restart; it logs its command registration) |
| Status | `systemctl status nhl-tunnel nhl-match nhl-redirector nhl-blaze@<slot>` |
| Slot's own log files | `/opt/nhl/slots/<slot>/build/logs` (carried across deploys by `blaze_deploy.sh`) |
| Staging | `cd /srv/rinkside-staging && docker compose logs --tail 50 blaze-a blaze-b redirector match` (also `tunnel`, `db`) |

The journal is capped at 1 GB.

### 9.3 Roll back a Blaze deploy

`nhl-blaze-deploy --rollback`: sends sign-ins back to the other slot and its previous build. If that slot still drains it simply takes games again; otherwise it starts first. The slot rolled away from drains. A failed health check leaves that slot as it was (draining again if it ran, stopped if not). Staging has no manual rollback command: a failed deploy rolls back by itself (links and `match`); to go back after a healthy one, deploy the older package again (once the drained slot has exited).

### 9.4 Which slot is active, how many games remain

`cat /opt/nhl/slots/active`; `systemctl is-active nhl-blaze@a nhl-blaze@b`; the presence report (`op: presence` at `/api/server/tunnel`, needs the server key) shows per-slot age, games and draining; `ls /opt/nhl/slots/*/result-queue/` for unsent results.

### 9.5 A deploy was refused

- "slot X still drains": wait for `systemctl is-active nhl-blaze@X` = inactive, or use `--rollback`.
- "unsafe paths", "links or special files", "over 300 MB", "not a server package": rebuild the package with `build_package.ps1`; do not extract by hand.
- "another deploy is running": the lock on `slots/.deploy.lock`.
- "slot X is not healthy": read the printed journal lines (API or presence at the match server not answering within 90 s); the failed build is in `slots/X/build.bad` until the next update.

### 9.6 Safe deployment checklist

1. Run `python -m unittest discover -s online/matchserver` (what CI runs) and `bash -n` on changed scripts.
2. Announce a restart (9.1) if anything live restarts.
3. Prefer `nhl-blaze-deploy` for Blaze and a lone `systemctl restart nhl-match` for the match server; avoid restarting `nhl-tunnel`, the active Blaze slot or the redirector.
4. After deploying: `systemctl status`, `journalctl ... -n 50`, curl `https://<server>` and check the page.
5. Staging first: push to `staging` (auto-deploys) or run `tools\deploy\deploy_staging.ps1`.

## 10. Container tests of the deploy scripts

`tools/deploy/test/slots.sh` (Git Bash with Docker Desktop: `bash tools/deploy/test/slots.sh`; `REBUILD=1` rebuilds, `KEEP=1` keeps containers) runs `setup.sh` and `blaze_deploy.sh` in a throwaway `python:3.12-slim` container with `stubs/` (a `systemctl` that runs each unit's `ExecStart`, plus `curl`, `psql`, `apt-get`, `iptables`, `journalctl`, `sudo`, `swapon`, `docker`) and Postgres beside it, using the real linux-x64 Blaze build and match server and a stand-in game client (`tools/tests/test_slot_client.cs`). It covers: `setup.sh` dying partway through the first switch (`fault/cp`), migration from the single Blaze and an idempotent re-run, slot switching, refusal while draining, rollback, refusals for unsafe paths/links, failed health checks, failed rollback, HUT table reload, drained-slot result posts, and the staging `deploy.sh` with a stub `docker`. Output goes to `tools/deploy/test/out/slots/results.log`. `tools/deploy/test/staging.sh` runs the staging layout on local Docker (project `rinkside-staging`, host ports 42124/16767/16768) after `slots.sh` (it reuses that run's Blaze build and client): install config on a single-Blaze folder, then three deploys (into b; into a while b holds a game; refused while b drains), with output in `tools/deploy/test/out/staging/results.log` (it sets `STAGING_DIR` to `out/staging/srv`). `test/host/ln` makes `ln -sfn` work as a junction on Windows. These tests are not run by CI.

## 11. Gotchas

- `setup.sh` bakes optional features into `nhl-match.service` when it runs: add `observer.key`, a bot token, a template or a domain, then re-run it.
- `setup.sh` never installs a Blaze build into an existing slot and never restarts Blaze, the redirector or the tunnel; only `nhl-blaze-deploy` updates Blaze.
- The Discord application client id is hard-coded in `setup.sh` (`discord_client_id`).
- `build_package.ps1` copies an explicit module list; new `matchserver` imports must be added. The staging package uses the whole `online/matchserver` folder.
- Scripts must have LF endings on the server; `build_package.ps1` normalises `setup.sh` and `blaze_deploy.sh`; `deploy_staging.ps1` normalises matchserver files.
- Staging DNS must be DNS-only; staging has fewer relay ports (10 per slot) than production (50 per slot).
- The relay range carries TCP as well as UDP ("each relay's spectator stream" and players' faceoff checkpoints, a `TcpListener` in `online/zamboni/ZamboniDedicated/ObserverStream.cs`): staging's `compose.yml` publishes both and production's `setup.sh` opens both; the cloud firewall needs both too.
- `stage.ps1` and `release.ps1` delete `out\updates` (the upload's staging copy) after publishing.
- `publish_*.ps1`, `release.ps1` and `setup_runner.ps1` hold no production address: the SSH target comes from `-Ssh` or `NHL_PROD_SSH`, the key from `-Key` or `NHL_PROD_KEY`, the players' server from `NHL_SERVER_URL` / `-Server`.
- `setup.sh` changes take effect only when it next runs on the server (production is not changed from the repository).
- Never run these scripts against production without the user's go-ahead.
