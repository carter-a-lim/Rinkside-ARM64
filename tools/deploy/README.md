# Online server deployment

One Linux VM runs everything online play needs:

| Service | Ports | What |
| --- | --- | --- |
| `nhl-redirector` | TCP 42124 | Blaze redirector: sends each game that signs in to the active Blaze slot |
| `nhl-blaze@a`, `nhl-blaze@b` | TCP 16767 / 16768, UDP and TCP 17600-27699 | Blaze server (`online/blazeserver`) in two slots: the game's own online mode, matchmaking, the Online Team Play game servers. One slot takes the players; the other is idle, or lets its last matches finish after an update |
| `nhl-match` | TCP 8470 (loopback only behind Caddy, with a domain) | Match server (`online/matchserver`): launcher accounts, stats, roster packs, the website |
| `nhl-tunnel` | UDP 47801 | The match server's UDP side: the game tunnel that carries players' game traffic (no router setup for anyone) and voice |

Traffic is small (about 10 KB/s per match through the tunnel); a 1-CPU VM holds
roughly 100+ matches at once. Pick a region near the players: every packet goes
player -> server -> player.

## Build the package (Windows, from the repo root)

```
powershell -ExecutionPolicy Bypass -File tools\deploy\build_package.ps1 [-RosterPack <file.nhlpack>]
```

Makes `out\server-package\nhl-server.tar.gz`: the Blaze server for linux-arm64 and
linux-x64 (self-contained, no .NET on the VM), the match server, the roster pack
(`tools/content/roster_pack.py`) and `setup.sh`.

The Rust servers (production runs them since 2026-12-02; `documentation/servers/rust-switch.md`):
a Blaze slot package for `nhl-blaze-deploy` and the match server and bot binaries, for the
architecture it runs on (linux-x64 in this `rust:1`; an ARM server needs an arm64 build). Without
Docker, the script also runs on a Linux (or WSL) with rustup and a glibc no newer than the
server's. Deploy them with `nhl-rust on <service>` from `/opt/nhl/rust`, not with `setup.sh`:

```
docker run --rm -v "${PWD}:/work/repo" -w /work/repo rust:1 bash tools/deploy/build_rust_package.sh
```

## Oracle Cloud (Always Free)

1. Sign up at cloud.oracle.com; choose a home region near the players (e.g.
   Canada Southeast (Montreal) or Canada Southeast (Toronto)).
2. **Compute > Instances > Create instance**: image **Canonical Ubuntu 24.04**,
   shape **Ampere VM.Standard.A1.Flex** (1 OCPU, 6 GB is plenty; Always Free).
   Under *Add SSH keys* paste the public key. Keep the public IPv4 address.
   ("Out of capacity": try another availability domain, or again later.)
3. **Networking > Virtual cloud networks > (the VCN) > Security Lists > Default**:
   add ingress rules from `0.0.0.0/0`: TCP 8470, TCP 42124, TCP 16767, TCP 16768,
   UDP 47801, UDP and TCP 17600-27699 (TCP: the relays' spectator streams).
4. Upload and install (the VM's user is `ubuntu`):

```
scp out/server-package/nhl-server.tar.gz ubuntu@<ip>:
ssh ubuntu@<ip> "tar xzf nhl-server.tar.gz && sudo nhl-server/setup.sh"
```

`setup.sh` installs into `/opt/nhl`, opens the VM's own firewall for the four
ports, and starts both services at boot. Re-run it with a new package to update
(accounts and config are kept). Players set the launcher's server to
`http://<ip>:8470`; a release names it in `server.txt` (`package_online.ps1 -Server`).

### A name and HTTPS (recommended)

Point a name at the VM (an A record on a domain you own; avoid dynamic-DNS names such as
DuckDNS: many ISPs' and routers' DNS block or time out on them, which is why players had to
set their PC's DNS to 1.1.1.1 or 8.8.8.8 while the server was `nhllegacy.duckdns.org`), open
TCP 80 and 443 too, and run
`sudo nhl-server/setup.sh <name>`: Caddy then serves the match server on
`https://<name>` with a Let's Encrypt certificate it renews itself, and the
launcher's server is `https://<name>` (the game reaches the Blaze server and the
tunnel by the same name). Moving the server later only means pointing the name
at the new VM. Names after the domain (`setup.sh play.zamboni.gg nhllegacy.duckdns.org`) are
answered too, for launchers still set to an old name. Live: `https://play.zamboni.gg`, also
answering on `https://nhllegacy.duckdns.org` (the server the launcher and
the game connect to); the website players visit is `https://zamboni.gg/rinkside`,
which forwards to it.

Logs: `journalctl -u nhl-blaze@a -f` (or `@b`, the active slot: `cat /opt/nhl/slots/active`,
16767 is a), `journalctl -u nhl-match -f`, `journalctl -u nhl-redirector -f`.
Config: each slot's `/opt/nhl/slots/<slot>/zamboni-config.yml` (news text...); it takes effect
when that slot starts, so change both and run a Blaze update (below) rather than restarting
the active slot, which ends its matches.

## Updating the Blaze server without ending a match (blue/green slots)

Blaze runs in two slots, `/opt/nhl/slots/a` and `/opt/nhl/slots/b`, each with its own config,
result queue, HUT files and copy of the build (`build/`), on the same database.
`/opt/nhl/slots/active` holds the active slot's core port (16767 = a, 16768 = b), and the
redirector (`nhl-redirector`, port 42124) sends every game that signs in there; it reads the
file each time, so nothing restarts to switch. An update goes to the other slot:

```
scp out/server-package/nhl-server.tar.gz root@<name>:
ssh root@<name> "nhl-blaze-deploy nhl-server.tar.gz"
```

`nhl-blaze-deploy` (`blaze_deploy.sh`, installed by `setup.sh`) checks the package like the
staging deploy (size, paths, no links, a `blazeserver-<arch>/blazeserver`), installs it in
the idle slot, starts it and waits until its API answers and it reported "not draining" to the
match server after its drain file was removed (an older report doesn't count). Then it points the redirector at it and creates the old slot's `drain` file: the old
slot starts no new game, keeps every match (and its game server) to the end, and exits 0 when
nothing is left, or after `DrainMaxMinutes` (180). systemd leaves it down
(`Restart=on-failure`). It prints which slot is active and how many games the old one still
has. An unhealthy new slot is stopped again and goes back to its build of before (the failed
one stays in `build.bad` until the next update); players stay where they are.

Two updates in a row are refused while the old slot still drains: wait until
`systemctl is-active nhl-blaze@<slot>` says inactive. **Rollback:** `nhl-blaze-deploy --rollback`
sends sign-ins back to the other slot and its build (the one before). If that slot still
drains, it simply takes games again (its drain file is removed); otherwise it starts first.
The slot rolled away from drains. A rollback that fails its health check leaves that slot as it
was: draining again if it ran, stopped if it didn't.

**Results a drained slot left behind:** a slot waits for its unsent result posts while it
drains, but exits after `DrainMaxMinutes` even with some left (the match server down that long),
and a reboot during a drain stops it for good (only the active slot starts at boot). Those posts
stay in `/opt/nhl/slots/<slot>/result-queue/` until that slot next starts, which is the next
update. `ls /opt/nhl/slots/*/result-queue/` shows them; to send them now, start the slot by hand:
`systemctl start nhl-blaze@<slot>`. Its drain file is still there, so it takes no games, sends
the posts and exits 0. A post sent twice counts once (the match server keeps each post's key).
Not automated: the active slot reads its queue folder only when it starts, so moving the files
there would not send them either.

What players see:
- In a match on the old slot: nothing; the match plays to its end and its result counts.
  The top-right corner says "Update ready: Finish your match, then restart RinkSide."
  (the game asks every minute) and so does the menus' ticker.
- In the menus of the old slot: creating, joining or searching for a game is refused with
  "Client version and server version out of sync, please update your game."
  (online/client/network/version_refusal.cpp; seen for Create Session, the join and search texts are
  untested), under the same notice. When the old slot exits (its last match
  over), the game loses its connection to the online servers. Restarting RinkSide signs in
  to the new slot.
- Starting the game after the switch: the new slot; nothing to notice.
- The website's Watch button leaves out the old slot's games (a watcher's game signs in to
  the new slot and could not join them); a player still on the old slot can watch them
  from the game's own list.

**The first switch from the single `nhl-blaze`** (this `setup.sh` on a server installed
before slots) is the one disruptive step: it copies `/opt/nhl/blaze`'s config (ObserverKey,
database, news), HUT files and certificate (the file `CertPath` names; there is usually none,
and the redirector then serves without SSL as before), then, after every step that can fail,
stops and disables `nhl-blaze`, which ends the matches on it, moves its result queue into
slot a, and starts `nhl-redirector` and `nhl-blaze@a`. A run that fails leaves `nhl-blaze`
and `nhl-match` running; run it again. `/opt/nhl/slots/migrated` marks the switch as done. Warn players first (below). `/opt/nhl/blaze` stays as it was: to go back to
one Blaze, `systemctl disable --now nhl-redirector nhl-blaze@a nhl-blaze@b`, then run the
`setup.sh` of before. Re-running this `setup.sh` later installs no Blaze build where one is
and restarts neither slot nor the redirector: Blaze updates go through `nhl-blaze-deploy`.
The redirector's own build (`/opt/nhl/redirector/build`) changes only by hand (copy a build,
`systemctl restart nhl-redirector`: sign-ins fail for a few seconds, no match ends).

**Firewall:** slot b's core port, TCP 16768, must be open in the cloud firewall (the VM's
own is opened by `setup.sh`). UDP 17600-27699 already is: slot a's game servers use
17700-22699, slot b's 22700-27699. TCP on the same range carries each relay's spectator stream
and players' faceoff checkpoints: open it too (`setup.sh` opens the VM's own). The slots' APIs
(TCP 8082 / 8083) answer on loopback only: from another PC (`tools/e2e/rink_observer.ps1`) use an
SSH tunnel, e.g. `ssh -L 8082:127.0.0.1:8082 <user>@<name>`, and `-BlazeApi http://127.0.0.1:8082/nhl14`.

**Ownership:** `setup.sh` gives the service user `nhl` what is inside `/opt/nhl`, but
`/opt/nhl`, `/opt/nhl/slots` and `slots/active` stay root's and `/opt/nhl/updates` stays the
publishing SSH user's: a compromised service can't replace the launcher updates or move
sign-ins. `/opt/nhl/match` (the accounts database) is readable by `nhl` only, and the units run
with `UMask=0077`.

## Rebuilding club records (one time, after the fix/eashl-lobby-stats Blaze)

Blaze used to put Team Play results between members of two clubs on those clubs' records. Once the
fixed Blaze is deployed, rebuild every club's W-L-OTL and last game from the match server's list of
real club games (a dry run first, then `--apply`, which writes in one transaction):

    sudo python3 rebuild_club_records.py --match-db /opt/nhl/match/matchserver.db
    sudo python3 rebuild_club_records.py --match-db /opt/nhl/match/matchserver.db --apply

Test: `tools/deploy/test/rebuild_club_records.ps1 -Out <dir>` (throwaway Postgres + matchserver.db).

## Updating only the Discord bot

The bot (`/leaderboard`, `/stats`, `/lobbies`) is a service of its own, `nhl-bot`
(`online/matchserver/discordbot.py`): Caddy sends `/api/discord/interactions` to it and
everything else to the match server. A bot change goes out without touching the match
server, the Blaze server or anyone's game:

```
scp online/matchserver/discordbot.py root@<name>:/opt/nhl/match/discordbot.py
ssh root@<name> "systemctl restart nhl-bot && journalctl -u nhl-bot -n 5 --no-pager"
```

On start it registers its commands with Discord (the log says which).

It also files the Discord bugs and suggestions channels as GitHub issues when
`/opt/nhl/issue-channels` (`bug=<channel id>,suggestion=<channel id>`, or `mixed=<channel id>` for one channel with both) and
`/opt/nhl/github-issues.token` exist (plus `/opt/nhl/openai.key` for model judging), as a
service of its own, `nhl-issues` (`discordbot.py --issues-only`); rerun `setup.sh` after adding
them (it writes the unit). Updating it: copy `discordbot.py` as above, then
`systemctl restart nhl-issues`. The Rust `rinkside-bot` does the same with the same flags and
state file, for less memory: with it in `/opt/nhl/rust` (documentation/servers/rust-switch.md),

```
/opt/nhl/rust/nhl-rust on issues     # the drop-in nhl-issues.service.d/rust.conf, then a restart
/opt/nhl/rust/nhl-rust off issues    # back to discordbot.py, which reads on from the same state
```

`setup.sh` keeps the drop-in, with the arguments of that day: after a run that changed them
(another channel, an OpenAI key added), `nhl-rust on issues` again. The bot needs the Message Content intent in the Discord developer
portal. See documentation/servers/matchserver.md, "Report channels to GitHub issues". It reads the
match server's public API and, read-only, its database; a change that needs new data
from the match server needs a match server update too.

## Warning players before a restart

Before a deploy that restarts the servers, warn the games first: every running game
shows "The servers restart in N minutes" in its top-right corner (counting down, once
a minute), and the menus' chat says it once. Either on the admin dashboard's Overview
("Server restart warning"), or on the server:

```
sudo -u nhl python3 /opt/nhl/match/matchserver.py --db /opt/nhl/match/matchserver.db --announce-restart 15
```

`--announce-restart 0` takes it back. The match server starting again (the deploy)
clears it. With a new release published as well, the notice says both: update
RinkSide, and the servers restart in N minutes. Game builds from before the
notice had titles show a restart-only warning under "New update available", newer ones
under "Server restart".

## Restoring a database

`nhl-backup.timer` (installed by `setup.sh`) copies `matchserver.db` and `gmconnected.db` to `/opt/nhl/backups` every day
at 09:20 UTC (`backup_db.py`, installed as `nhl-backup-db`) and keeps the last 7 of each. The copies are on the same
disk: fetch them to another machine as well. `systemctl start nhl-backup` makes one now, for example before a deploy;
`journalctl -u nhl-backup` shows the result (the unit fails when a copy could not be made or is damaged). On a server set
up before 2026-12-21, install it without `setup.sh`: copy the script and the two units it writes, then
`systemctl enable --now nhl-backup.timer`.

GM Connected's leagues from a copy (every league goes back to that day):

```
systemctl stop nhl-match
cd /opt/nhl/match
mkdir -p before && mv gmconnected.db* before/          # with its -wal and -shm files
gunzip -c /opt/nhl/backups/gmconnected-<date>.db.gz > gmconnected.db
chown nhl:nhl gmconnected.db && chmod 600 gmconnected.db
systemctl start nhl-match
```

## Updating the match server alone

`setup.sh` restarts the match server (`nhl-match`), not Blaze or the game tunnel. When only
the match server (or its website) changed, copy the changed `online/matchserver/*.py` files (without tests and rigs) and
`online/matchserver/web/` to `/opt/nhl/match/` and `systemctl restart nhl-match`; matches
go on (the game tunnel is `nhl-tunnel`). Pages in `web/` alone need no restart at all.

## Releasing an update (players update automatically)

Launchers from 0.8.5 on update themselves on every start: they read
`https://<name>/updates/manifest.json`, download the files whose SHA-256 changed
(gzip), and swap them in, the launcher itself and the game program in the
install folder included (`launcher/core/src/updater.rs`). To ship a new version:

```
tools\build\_build_vk_opt.bat                                     (the game, optimized)
powershell -File tools\release\package_online.ps1 -Version 0.8.6 -BasePayload <0.6.0 release>\payload -Server https://<server>
powershell -File tools\deploy\publish_update.ps1 -Version 0.8.6
```

`publish_update.ps1` (and `publish_rosters.ps1`) take the server's SSH target from `-Ssh` or
`$env:NHL_PROD_SSH` and its key from `-Key` or `$env:NHL_PROD_KEY` (neither: the SSH config's); the
repository names no server. It uploads the release to `/opt/nhl/updates/<version>/` and
switches `manifest.json` to it last (the previous version is kept). Files unchanged
since the live version are not uploaded but hard-linked from its folder. The
zip from `package_online.ps1` is only needed for new players.

Windows ARM64 releases use their own channel: `package_online.ps1 -Arm64` stages the
ARM64 payload (no `amd_fidelityfx_vk.dll`, `port_build win-arm64-vk-opt`) as
`out\release\RinkSide-<version>-arm64.zip` and `rinkside-setup-arm64.exe`, and
`publish_update.ps1 -Platform arm64` publishes them to `/opt/nhl/updates/arm64/`
(manifest `/updates/arm64/manifest.json`, zip `/updates/download/RinkSide-arm64.zip`,
setup `/updates/download/rinkside-setup-arm64.exe`). The ARM64 launcher updates from
that channel; the x64 channel is untouched.

### ARM64 releases are automatic

`.github/workflows/release.yml` has an `arm64` job in the same release run as the x64
`release` job. It runs after it (`needs: release`), on the self-hosted ARM64 release
machine (runner label `nhl-release-arm64`). It builds the ARM64 launcher, runs the
launcher tests (`cargo test --release --workspace -q --exclude rinkside-setup`) and the
offline ARM64 update rehearsal (`tools/e2e/arm64_update_rehearsal.ps1`), then
`tools/release/release_arm64.ps1 -Version <version>` builds the ARM64 game
(`out\build\win-arm64-vk-opt`), packages it (`package_online.ps1 -Arm64`), publishes it
to the ARM64 channel (`publish_update.ps1 -Platform arm64`) with the same version as
the x64 release, and attaches `RinkSide-<version>-arm64.zip` and
`rinkside-setup-arm64.exe` to the same GitHub release. Nothing is rebuilt or uploaded
by hand.

The ARM64 runner is the Windows 11 ARM64 build machine (the Snapdragon X Elite
laptop), set up once with:

```
powershell -ExecutionPolicy Bypass -File tools\deploy\setup_runner.ps1 -Arm64 `
    -DevTree <ARM64 development checkout> `
    -BasePayload <earlier release>\payload `
    -Server https://<server> -Ssh <user@host> [-Key <key>]
```

It installs the `actions-runner-win-arm64` package into
`%USERPROFILE%\actions-runner-nhl-arm64`, registers it with label
`nhl-release-arm64`, writes the same `.env` settings as the x64 runner
(`NHL_DEV_TREE`, `NHL_BASE_PAYLOAD`, `NHL_SERVER_URL`, `NHL_PROD_SSH`,
`NHL_PROD_KEY`) and starts it at logon (task "NHL Legacy ARM64 release runner"). The
x64 runner (`nhl-release`) is unchanged and never picks up the ARM64 job.

The machine needs the ARM64 build inputs (documentation/windows-arm64.md, "Release"):
VS2022 with the C++ ARM64 workload (`vcvarsarm64.bat`) and the ARM64 VC redist,
LLVM/clang at `C:\Program Files\LLVM\bin`, CMake and Ninja, the ARM64 Vulkan SDK, Rust
stable with `cargo` on PATH, Git Bash and Python (the rehearsal uses both), and an
ARM64 development checkout (`NHL_DEV_TREE`) whose `generated\` and `third_party\` are
current for the release commit: `third_party\rexglue-sdk` at the pin + patches, built
and installed for ARM64 (`out\build\win-arm64-ffx`, `out\install\win-arm64-ffx`), and
`generated\` from the ARM64 SDK's `rexglue.exe codegen nhllegacy_manifest.toml`. The
runner's checkout keeps `out\` between runs (`clean: false`), so the first run is a
cold game build (~25+ min) and later runs are incremental; allow about 5 GB free on
C: for the first run.
