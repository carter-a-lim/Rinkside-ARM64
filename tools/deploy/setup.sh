#!/usr/bin/env bash
# Installs / updates the NHL Legacy online server on a Linux VM (Ubuntu 22.04+,
# x64 or ARM), from the package tools/deploy/build_package.ps1 makes. Run as root
# from the unpacked package:   sudo ./setup.sh [domain [old-domain ...]]
#
# With a domain (e.g. play.example.org, pointing at this machine; ports 80
# and 443 open), Caddy serves the match server over HTTPS on it with a Let's
# Encrypt certificate it renews itself; launchers then use https://<domain>.
# It also serves launcher updates from /opt/nhl/updates (published by
# tools/deploy/publish_update.ps1) at https://<domain>/updates/.
# Names after the domain are served the same way (each with its own certificate), for
# launchers still set to a name the server had before (play.zamboni.gg replaced
# nhllegacy.duckdns.org: sudo ./setup.sh play.zamboni.gg nhllegacy.duckdns.org).
#
# Installs into /opt/nhl:
#   slots/a, slots/b  the Blaze server (online/blazeserver, self-contained build in build/):
#            the game's own online mode, in two slots (blue/green, README.md): one takes
#            the players, the other is idle or lets its last matches finish after an
#            update. Each has its own folder (config, result queue, HUT files) and core port
#            (TCP 16767 / 16768); their Online Team Play game servers use UDP 17600-17999.
#            slots/active names the active slot's core port.
#   redirector/  the Blaze redirector (TCP 42124): sends every sign-in to the active slot
#   match/   the match server (online/matchserver): launcher accounts, stats,
#            roster packs on TCP 8470 (nhl-match), and its UDP side, the game
#            tunnel and voice on UDP 47801 (nhl-tunnel)
# as the systemd services nhl-blaze@a / nhl-blaze@b, nhl-redirector, nhl-match and
# nhl-tunnel (start at boot), run by the system user "nhl". Re-running updates the match
# server and keeps the data (accounts database, config, shared key). It installs a Blaze
# build only where there is none: Blaze updates go through nhl-blaze-deploy
# (blaze_deploy.sh), which never ends a match. It leaves a running nhl-tunnel alone, so
# matches through it go on: restart it by hand when its code (tunnelsplit.py, the Tunnel in
# matchserver.py) changes.
# The single nhl-blaze of before (/opt/nhl/blaze) becomes slot a on the first run: its
# config, HUT files, certificate and result queue are taken over and it is stopped, which ends
# the matches on it (once). Its files stay, so the setup.sh of before still works with them.
# Nothing is stopped until every step that can fail has run: a failed run leaves the services
# of before running, and running it again finishes the switch.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
domain="${1:-}"
# The site's names for Caddy: the domain, then any old names still answered on.
site="$domain"
for old in "${@:2}"; do site="$site, $old"; done
[ "$(id -u)" -eq 0 ] || { echo "run as root (sudo ./setup.sh)"; exit 1; }

case "$(uname -m)" in
  aarch64|arm64) rid=linux-arm64 ;;
  x86_64|amd64)  rid=linux-x64 ;;
  *) echo "unsupported CPU: $(uname -m)"; exit 1 ;;
esac
command -v python3 >/dev/null || { apt-get update && apt-get install -y python3; }
# Pillow draws the picture a shared profile link previews with (the site works without it).
python3 -c "import PIL" 2>/dev/null || { apt-get update -qq && apt-get install -y python3-pil; }

id nhl >/dev/null 2>&1 || useradd --system --home-dir /opt/nhl --shell /usr/sbin/nologin nhl
sa=/opt/nhl/slots/a
mkdir -p /opt/nhl/match $sa /opt/nhl/slots/b /opt/nhl/redirector
legacy=/opt/nhl/blaze
# Written once the whole switch has run (below); until then every run copies again.
migrated=/opt/nhl/slots/migrated
migrate=""
if [ ! -f $migrated ] && [ -f $legacy/zamboni-config.yml ]; then migrate=1; fi
if [ -n "$migrate" ]; then
  echo "Copying the Blaze server of $legacy into slot a"
  for f in $legacy/*.yml $legacy/*.txt; do if [ -f "$f" ]; then cp -p "$f" $sa/; fi; done
  # The redirector's certificate: the file CertPath names, relative to the Blaze folder
  # (Program.cs). Without one the redirector serves without SSL, as it did before.
  cert="$(sed -n 's/^CertPath: *//p' $legacy/zamboni-config.yml | tr -d "\"'\r")"
  cert="${cert:-gosredirector_mod.pfx}"
  if [ "${cert#/}" = "$cert" ] && [ -f "$legacy/$cert" ]; then
    mkdir -p "$(dirname "/opt/nhl/redirector/$cert")"
    cp -p "$legacy/$cert" "/opt/nhl/redirector/$cert"
  fi
fi
install_build() {  # <folder>: the package's Blaze build into <folder>/build, unless one is there
  [ -x "$1/build/blazeserver" ] && return
  mkdir -p "$1/build"
  cp -r "$here/blazeserver-$rid/." "$1/build/"
  chmod +x "$1/build/blazeserver"
}
install_build $sa
install_build /opt/nhl/redirector
install -m 755 "$here/blaze_deploy.sh" /usr/local/sbin/nhl-blaze-deploy
install -m 755 "$here/backup_db.py" /usr/local/sbin/nhl-backup-db
mkdir -p /opt/nhl/backups
cp -r "$here/matchserver/." /opt/nhl/match/
# Only a first install takes the package's roster pack: tools/deploy/publish_rosters.ps1
# keeps the live one current, and a server update must not roll it back.
[ -f "$here/latest.nhlpack" ] && [ ! -f /opt/nhl/match/latest.nhlpack ] && cp "$here/latest.nhlpack" /opt/nhl/match/latest.nhlpack

# The key the Blaze server reports finished games to the match server with. Secrets and the
# configs holding them are made unreadable to others from the start (umask 077), not only by
# the chmod further down, which a failed step would skip.
[ -f /opt/nhl/server.key ] || (umask 077; python3 -c "import secrets; print(secrets.token_hex(24))" > /opt/nhl/server.key)
key="$(cat /opt/nhl/server.key)"
if [ ! -f $sa/zamboni-config.yml ]; then
  (umask 077; cat > $sa/zamboni-config.yml <<EOF
CoreServerIp: auto
LogLevel: Info
ZamboniTopology: PeerHosted
StartLocalGameServerProvider: true
MatchServerUrl: http://127.0.0.1:8470
MatchServerKey: $key
NewsTitle: RinkSide
RequireVerifiedPlayers: true
NewsText: Welcome! Ranked Quick Match pairs you with players who have the same rosters.
EOF
  )
fi
# Online Team Play runs on dedicated game servers this machine starts per game
# (online/zamboni); older configs had them off.
sed -i 's/^StartLocalGameServerProvider: false$/StartLocalGameServerProvider: true/' $sa/zamboni-config.yml
if [ ! -f $sa/game-server-provider-config.yml ]; then
  cat > $sa/game-server-provider-config.yml <<EOF
MatchmakingServers:
- 127.0.0.1
PublicIp: auto
ZProtocolPort: 3737
PortRangeStart: 17600
PortRangeEnd: 17700
EOF
fi
# Players reach the Online Team Play game servers at this machine's public address
# ("auto": the provider looks it up); older configs said 127.0.0.1.
sed -i 's/^PublicIp: 127\.0\.0\.1$/PublicIp: auto/' $sa/game-server-provider-config.yml

# Small VMs (1 GB, the free tiers) need swap for PostgreSQL and the game servers.
if [ -z "$(swapon --show)" ] && [ ! -f /swapfile ]; then
  fallocate -l 1G /swapfile && chmod 600 /swapfile && mkswap /swapfile >/dev/null && swapon /swapfile &&
    echo '/swapfile none swap sw 0 0' >> /etc/fstab
fi

# Hockey Ultimate Team keeps its clubs in PostgreSQL (database rinkside, user nhl).
command -v psql >/dev/null || { apt-get update -qq && apt-get install -y postgresql; }
systemctl enable --now postgresql >/dev/null 2>&1 || true
[ -f /opt/nhl/db.key ] || (umask 077; python3 -c "import secrets; print(secrets.token_hex(16))" > /opt/nhl/db.key)
dbkey="$(cat /opt/nhl/db.key)"
# The password goes on stdin: sudo logs a command line (auth log, journal).
sudo -u postgres psql -qtAc "SELECT 1 FROM pg_roles WHERE rolname='nhl'" | grep -q 1 ||
  sudo -u postgres psql -q -v ON_ERROR_STOP=1 <<EOF
CREATE ROLE nhl LOGIN PASSWORD '$dbkey';
EOF
sudo -u postgres psql -qtAc "SELECT 1 FROM pg_database WHERE datname='rinkside'" | grep -q 1 ||
  sudo -u postgres psql -qc "CREATE DATABASE rinkside OWNER nhl"
grep -q '^DatabaseConnectionString:' $sa/zamboni-config.yml ||
  echo "DatabaseConnectionString: Host=127.0.0.1;Port=5432;Username=nhl;Password=$dbkey;Database=rinkside" >> $sa/zamboni-config.yml

# The slots' own settings (online/blazeserver/Slots.cs; set again on every run). Slot b starts
# from a copy of slot a's files (both use the database above).
setkey() {  # <file> <key> <value>
  if grep -q "^$2:" "$1"; then sed -i "s|^$2:.*|$2: $3|" "$1"; else echo "$2: $3" >> "$1"; fi
}
slot_config() {  # <slot> <core port> <API port> <relay callback port> <provider port> <relay ports from> <to>
  local d=/opt/nhl/slots/$1
  [ -f $d/zamboni-config.yml ] || cp -p $sa/*.yml $d/
  local c=$d/zamboni-config.yml g=$d/game-server-provider-config.yml
  setkey $c Slot "$1"
  setkey $c CoreServerPort "$2"
  setkey $c ApiServerPort "'$3'"
  setkey $c CoreServerZProtocolPort "$4"
  setkey $c HostRedirectorInstance false
  setkey $c DrainFile "$d/drain"
  # Each slot resets only its own game server provider at start: one shared would end the
  # other slot's relays.
  if grep -q '^GameServerProviders:' $c; then
    sed -i "s/^    ZProtocolPort:.*/    ZProtocolPort: $5/" $c
  else
    printf 'GameServerProviders:\n  this:\n    Ip: auto\n    PingSitePort: 17502\n    ZProtocolPort: %s\n' "$5" >> $c
  fi
  setkey $g ZProtocolPort "$5"
  setkey $g PortRangeStart "$6"
  setkey $g PortRangeEnd "$7"
}
# 200 matches each (peak in 2026-12: 54). The game must know every port here as the server's (IsServerPort,
# online/client/network/peer_address.h) in a released version first: clients up to 0.37.0 know only 17500-17999.
# Later ones know up to 27699, so 5,000 each (17700-22699, 22700-27699) can come back once 0.37.0 is refused.
slot_config a 16767 8082 3939 3737 17600 17800
slot_config b 16768 8083 3941 3738 17800 18000
# Spectating (the lobby's In Progress rows, Watch) runs on the relays only with an observer key
# (/opt/nhl/observer.key, made once), and EASHL mid-match joins (documentation/online/mid-match-join.md: a Lobby
# room's Mid-Game rows) need it plus MidMatchJoins, in both slots. Left as they are when a slot's
# config sets them.
[ -f /opt/nhl/observer.key ] || python3 -c "import secrets; print(secrets.token_hex(24))" > /opt/nhl/observer.key
chmod 600 /opt/nhl/observer.key
for d in $sa /opt/nhl/slots/b; do
  grep -q '^ObserverKey:' $d/zamboni-config.yml ||
    echo "ObserverKey: $(cat /opt/nhl/observer.key)" >> $d/zamboni-config.yml
  grep -q '^MidMatchJoins:' $d/zamboni-config.yml ||
    echo "MidMatchJoins: true" >> $d/zamboni-config.yml
done
# The redirector answers every sign-in with the core port in slots/active (read each time).
if [ ! -f /opt/nhl/redirector/zamboni-config.yml ]; then
  (umask 077
   { printf 'LogLevel: Info\nRedirectorOnly: true\nRedirectTargetFile: /opt/nhl/slots/active\n'
     grep -E '^(CoreServerIp|ListenIp|CertPath|CertPassword):' $sa/zamboni-config.yml || true
   } > /opt/nhl/redirector/zamboni-config.yml)
fi
[ -f /opt/nhl/slots/active ] || echo 16767 > /opt/nhl/slots/active

# The service account owns what is in its folders, not /opt/nhl, /opt/nhl/slots or slots/active:
# otherwise it could swap the update folder Caddy serves to every launcher, plant links where
# nhl-blaze-deploy (root) writes, or point the redirector's sign-ins elsewhere. The update
# folder is left to its owner (the SSH user publish_update.ps1 uploads as, below).
find /opt/nhl -mindepth 1 -maxdepth 1 ! -name updates -exec chown -R nhl:nhl {} +
chown root:root /opt/nhl /opt/nhl/slots /opt/nhl/slots/active
chmod 755 /opt/nhl /opt/nhl/slots
# The accounts database (password hashes), reports and GM Connected's database: nhl only.
chmod 700 /opt/nhl/match /opt/nhl/backups
chmod 600 /opt/nhl/server.key /opt/nhl/db.key $sa/zamboni-config.yml /opt/nhl/slots/b/zamboni-config.yml \
  /opt/nhl/redirector/zamboni-config.yml
chmod 644 /opt/nhl/slots/active

# A slot that drained exits 0 and stays down (Restart=on-failure); nhl-blaze-deploy starts it.
cat > /etc/systemd/system/nhl-blaze@.service <<EOF
[Unit]
Description=NHL Legacy Blaze server, slot %i
After=network-online.target postgresql.service
Wants=network-online.target

[Service]
User=nhl
WorkingDirectory=/opt/nhl/slots/%i
ExecStart=/opt/nhl/slots/%i/build/blazeserver
Environment=DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
UMask=0077
NoNewPrivileges=yes
StandardInput=null
Restart=on-failure
RestartSec=3

[Install]
WantedBy=multi-user.target
EOF

cat > /etc/systemd/system/nhl-redirector.service <<EOF
[Unit]
Description=NHL Legacy Blaze redirector (sends sign-ins to the active slot)
After=network-online.target
Wants=network-online.target

[Service]
User=nhl
WorkingDirectory=/opt/nhl/redirector
ExecStart=/opt/nhl/redirector/build/blazeserver
Environment=DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
UMask=0077
NoNewPrivileges=yes
StandardInput=null
Restart=always
RestartSec=3

[Install]
WantedBy=multi-user.target
EOF

# GM Connected's league service (online/matchserver/gmconnected.py), with the league template
# the package brings (tools/content/gmc_template.py): off without one.
gmc=""
if [ -f /opt/nhl/match/gmc-template.json.gz ]; then gmc=" --gmc-template /opt/nhl/match/gmc-template.json.gz"; fi
# Sign in with Discord: on with a domain once the Discord application's client
# secret is in /opt/nhl/discord.secret (owner nhl, mode 600). Without that file
# the match server runs with it off. Discord sends players back to
# https://<domain>/auth/discord (set as a redirect in the Discord developer portal).
discord_client_id=1566497769882124340
discord_args=""
if [ -n "$domain" ]; then
  discord_args="--public-url https://$domain --discord-client-id $discord_client_id --discord-secret-file /opt/nhl/discord.secret"
fi
# The same application's bot token in /opt/nhl/discord-bot.token (owner nhl, mode
# 600) keeps linked players' Discord pictures current. Without it they refresh
# only when the player signs in with Discord.
discord_args="$discord_args --discord-bot-token-file /opt/nhl/discord-bot.token"
# The admin dashboard (https://<domain>/admin): the Discord ids allowed in, one a line, in
# /opt/nhl/admins.txt. The match server reads it again whenever it changes (no restart);
# an empty file lets nobody in.
[ -f /opt/nhl/admins.txt ] || echo '# Discord ids allowed into /admin, one a line' > /opt/nhl/admins.txt
discord_args="$discord_args --admins-file /opt/nhl/admins.txt"
# The staging server (tools/deploy/staging) for devs: its address, one line, in
# /opt/nhl/staging.url (owner nhl, mode 600; made with the default on first run, edit
# it to move staging). The match server hands it to dev accounts only.
[ -f /opt/nhl/staging.url ] || echo 'https://rinksidestaging.customrl.dev' > /opt/nhl/staging.url
staging=" --staging-url-file /opt/nhl/staging.url"
# Spectating (documentation/online/spectating-design.md): with Blaze's ObserverKey also in /opt/nhl/observer.key
# (owner nhl, mode 600), the match server asks both slots' APIs for watcher lists and Watch.
watch=""
if [ -f /opt/nhl/observer.key ]; then
  watch=" --blaze-api a=http://127.0.0.1:8082/nhl14,b=http://127.0.0.1:8083/nhl14 --observer-key-file /opt/nhl/observer.key"
fi
# With a domain everything reaches the match server through Caddy (HTTPS, and port 80 for GM
# Connected): its plain-HTTP port answers on loopback only.
listen=""
if [ -n "$domain" ]; then listen=" --host 127.0.0.1"; fi
for f in /opt/nhl/discord.secret /opt/nhl/discord-bot.token /opt/nhl/admins.txt /opt/nhl/staging.url /opt/nhl/observer.key /opt/nhl/github-issues.token /opt/nhl/openai.key; do
  if [ -f "$f" ]; then
    chown nhl:nhl "$f"
    chmod 600 "$f"
  fi
done

# The Discord bot (/leaderboard, /stats, /lobbies, /status) runs as a service of its own, nhl-bot
# (discordbot.py), when there's a domain and a bot token: it can then be updated and
# restarted without the match server (and the game tunnel in it). The match server leaves
# the commands to it, and Caddy sends Discord's requests to it.
bot=""
bot_route=""
if [ -n "$domain" ] && [ -f /opt/nhl/discord-bot.token ]; then
  bot=1
  discord_args="$discord_args --no-discord-bot"
  bot_route="handle /api/discord/interactions {
		reverse_proxy 127.0.0.1:8475
	}
	"
fi
# Reports to GitHub issues (discordbot.py --issues-only, IssueBot): its own service, nhl-issues,
# so it can be restarted or switched apart from the slash commands. As with nhl-bot, the unit written
# here runs Python and `nhl-rust on issues` (rust_switch.sh) adds a drop-in, nhl-issues.service.d/rust.conf,
# that runs rinkside-bot with the same arguments; `nhl-rust off issues` goes back. On when /opt/nhl/issue-channels holds
# "bug=<channel id>,suggestion=<channel id>" (or "mixed=<channel id>") and /opt/nhl/github-issues.token a GitHub token
# with Issues read/write on the repo (owner nhl, mode 600). The bot application needs the
# Message Content intent and View Channel + Read Message History in those channels.
issue_args=""
if [ -f /opt/nhl/discord-bot.token ] && [ -s /opt/nhl/issue-channels ] && [ -f /opt/nhl/github-issues.token ]; then
  issue_args=" --issue-channels $(tr -d ' \r\n' < /opt/nhl/issue-channels) --github-token-file /opt/nhl/github-issues.token --issue-state /opt/nhl/match/issuebot.json"
  # Optional: an OpenAI key (mode 600) lets a small model judge reports and duplicates
  # (at most 200 calls a day); without it, word similarity.
  [ -f /opt/nhl/openai.key ] && issue_args="$issue_args --openai-key-file /opt/nhl/openai.key"
fi

# The match server's UDP side (game tunnel and voice) runs apart, so restarting
# nhl-match (every deploy) never drops a match. It looks up tickets, friends and leagues in
# nhl-match over HTTP (--api-url, default 127.0.0.1:8470), and nhl-match reads its state
# from its control port (--control, default 127.0.0.1:47802; loopback only).
cat > /etc/systemd/system/nhl-tunnel.service <<EOF
[Unit]
Description=NHL Legacy game tunnel (the match server's UDP side)
After=network-online.target
Wants=network-online.target

[Service]
User=nhl
WorkingDirectory=/opt/nhl/match
ExecStart=/usr/bin/python3 /opt/nhl/match/matchserver.py --role tunnel --server-key-file /opt/nhl/server.key
# Idle sockets are held up to a 60 s timeout: room for many at once.
LimitNOFILE=65536
UMask=0077
NoNewPrivileges=yes
Restart=always
RestartSec=3

[Install]
WantedBy=multi-user.target
EOF

cat > /etc/systemd/system/nhl-match.service <<EOF
[Unit]
Description=NHL Legacy match server (accounts, stats, rosters; the game tunnel is nhl-tunnel)
After=network-online.target
Wants=network-online.target

[Service]
User=nhl
WorkingDirectory=/opt/nhl/match
# glibc gives each thread its own heap and seldom returns freed memory from them; two heaps kept
# tens of MB less after big GM Connected uploads (2026-11-12 measurement), at no measured speed cost.
Environment=MALLOC_ARENA_MAX=2
ExecStart=/usr/bin/python3 /opt/nhl/match/matchserver.py --role api --db /opt/nhl/match/matchserver.db --rosters /opt/nhl/match/latest.nhlpack --server-key-file /opt/nhl/server.key --updates /opt/nhl/updates $discord_args$gmc$staging$watch$listen
# Idle sockets are held up to a 60 s timeout: room for many at once.
LimitNOFILE=65536
UMask=0077
NoNewPrivileges=yes
Restart=always
RestartSec=3

[Install]
WantedBy=multi-user.target
EOF

if [ -n "$bot" ]; then
cat > /etc/systemd/system/nhl-bot.service <<EOF
[Unit]
Description=NHL Legacy Discord bot (/leaderboard, /stats, /lobbies, /status)
After=network-online.target nhl-match.service
Wants=network-online.target

[Service]
User=nhl
WorkingDirectory=/opt/nhl/match
ExecStart=/usr/bin/python3 /opt/nhl/match/discordbot.py --match-server http://127.0.0.1:8470 --db /opt/nhl/match/matchserver.db --port 8475 --public-url https://$domain --discord-client-id $discord_client_id --discord-bot-token-file /opt/nhl/discord-bot.token
UMask=0077
NoNewPrivileges=yes
Restart=always
RestartSec=3

[Install]
WantedBy=multi-user.target
EOF
fi

if [ -n "$issue_args" ]; then
cat > /etc/systemd/system/nhl-issues.service <<EOF
[Unit]
Description=NHL Legacy issue bot (Discord report channels to GitHub issues)
After=network-online.target nhl-match.service
Wants=network-online.target

[Service]
User=nhl
WorkingDirectory=/opt/nhl/match
ExecStart=/usr/bin/python3 /opt/nhl/match/discordbot.py --issues-only --db /opt/nhl/match/matchserver.db --public-url https://${domain:-play.zamboni.gg} --discord-bot-token-file /opt/nhl/discord-bot.token$issue_args
UMask=0077
NoNewPrivileges=yes
Restart=always
RestartSec=10

[Install]
WantedBy=multi-user.target
EOF
fi

# Daily copies of the accounts and GM Connected databases (backup_db.py; README.md "Restoring a database").
cat > /etc/systemd/system/nhl-backup.service <<EOF
[Unit]
Description=NHL Legacy database backup

[Service]
Type=oneshot
User=nhl
ExecStart=/usr/local/sbin/nhl-backup-db --from /opt/nhl/match --to /opt/nhl/backups --keep 7
Nice=15
IOSchedulingClass=idle
UMask=0077
NoNewPrivileges=yes
EOF
cat > /etc/systemd/system/nhl-backup.timer <<EOF
[Unit]
Description=NHL Legacy database backup, daily

[Timer]
OnCalendar=*-*-* 09:20:00 UTC
Persistent=true

[Install]
WantedBy=timers.target
EOF

# Room for every player connecting at once (after a restart): connections past the queue are dropped.
printf 'net.core.somaxconn = 16384\nnet.ipv4.tcp_max_syn_backlog = 16384\n' > /etc/sysctl.d/60-rinkside.conf
sysctl -q -p /etc/sysctl.d/60-rinkside.conf || true

# The VM's own firewall (Oracle's Ubuntu images reject everything but SSH).
open_port() {
  iptables -C INPUT -p "$1" --dport "$2" -j ACCEPT 2>/dev/null || iptables -I INPUT -p "$1" --dport "$2" -j ACCEPT
}
[ -n "$domain" ] || open_port tcp 8470
open_port tcp 42124
open_port tcp 16767
open_port tcp 16768
open_port udp 47801
open_port udp 17600:27699
# Each relay's spectator stream and players' faceoff checkpoints: TCP on the relay's port number
# (online/zamboni/ZamboniDedicated/ObserverStream.cs).
open_port tcp 17600:27699
# The game server providers' control ports (ZProtocolPort), the slots' relay callback ports
# (CoreServerZProtocolPort) and the slots' APIs (ApiServerPort: player names, observer mints)
# are for this machine only; reach an API from elsewhere through an SSH tunnel.
for p in 3737 3738 3939 3941 8082 8083; do
  iptables -C INPUT -p tcp --dport $p ! -i lo -j DROP 2>/dev/null || iptables -I INPUT -p tcp --dport $p ! -i lo -j DROP
done
if [ -n "$domain" ]; then
  open_port tcp 80
  open_port tcp 443
fi
if command -v netfilter-persistent >/dev/null; then netfilter-persistent save >/dev/null; fi

if [ -n "$domain" ]; then
  command -v caddy >/dev/null || { apt-get update -qq && apt-get install -y caddy; }
  mkdir -p /opt/nhl/updates
  chown -R "${SUDO_USER:-root}" /opt/nhl/updates  # publish_update.ps1 uploads (and prunes) as the SSH user
  chmod 755 /opt/nhl/updates
  # Written beside the live file and checked first: a config Caddy rejects never replaces it.
  cat > /etc/caddy/Caddyfile.new <<EOF
$site {
	# Short links for new players: the setup program for the visitor's system (a Linux
	# browser, not Android, gets the Linux one; /download/windows, /download/arm64 and
	# /download/linux name one), and the install zip.
	@linux {
		header_regexp User-Agent (?i)linux
		not header_regexp User-Agent (?i)android
	}
	# handle (not route): handle blocks are tried before the match server's catch-all.
	handle /download {
		redir @linux /updates/download/rinkside-setup-linux 302
		redir * /updates/download/RinkSide-Setup.exe 302
	}
	redir /download/windows /updates/download/RinkSide-Setup.exe 302
	redir /download/arm64 /updates/download/rinkside-setup-arm64.exe 302
	redir /download/linux /updates/download/rinkside-setup-linux 302
	redir /download.zip /updates/download/RinkSide.zip 302
	header {
		Strict-Transport-Security "max-age=31536000"
		X-Content-Type-Options nosniff
		X-Frame-Options DENY
		Referrer-Policy strict-origin-when-cross-origin
	}
	handle /updates/* {
		# The downloads are saved, not shown: the Linux setup has no extension, so no
		# type, and with nosniff a browser would show it as text.
		header /updates/download/* Content-Disposition attachment
		header /updates/download/rinkside-setup-linux Content-Type application/octet-stream
		root * /opt/nhl
		file_server {
			precompressed gzip
		}
	}
	${bot_route}handle {
		# Pages and the API's JSON go out compressed; not the rink's event stream, which is
		# sent as it happens.
		encode zstd gzip {
			match {
				header Content-Type text/html*
				header Content-Type text/css*
				header Content-Type text/javascript*
				header Content-Type application/json*
				header Content-Type image/svg+xml*
			}
		}
		# The client's connection, as on port 80: set here, a client-sent one is replaced, and the
		# match server never falls back to knowing a GM Connected player by address alone.
		reverse_proxy 127.0.0.1:8470 {
			header_up X-RinkSide-Conn {http.request.remote}
		}
	}
}

# GM Connected: the game asks for its leagues over plain HTTP on port 80 of the server's
# address, with its IP as Host (empty on older clients): any host on port 80 that
# is not the site above.
:80 {
	handle /nhl16_hm/* {
		# The game's connection (ip:port): the game sends its ticket on a connection's first
		# request only, and the match server knows the later ones' player by it.
		reverse_proxy 127.0.0.1:8470 {
			header_up X-RinkSide-Conn {http.request.remote}
		}
	}
	handle {
		respond 404
	}
}
EOF
  if ! caddy validate --config /etc/caddy/Caddyfile.new --adapter caddyfile >/dev/null; then
    echo "caddy validate failed on /etc/caddy/Caddyfile.new: Caddy keeps its config; nothing was stopped"
    exit 1
  fi
  if [ -f /etc/caddy/Caddyfile ]; then cp -p /etc/caddy/Caddyfile /etc/caddy/Caddyfile.bak; fi
  mv -f /etc/caddy/Caddyfile.new /etc/caddy/Caddyfile
  systemctl enable caddy >/dev/null 2>&1 || true
  # A reload keeps open connections; a restart only when Caddy isn't running (a failed reload
  # leaves the running Caddy on its config of before).
  if systemctl is-active --quiet caddy; then systemctl reload caddy; else systemctl restart caddy; fi
fi

# The services log to the journal: at most 1 GB of it is kept (it grew past 3 GB).
journald_conf="$(printf '[Journal]\nSystemMaxUse=1G')"
if [ "$(cat /etc/systemd/journald.conf.d/rinkside.conf 2>/dev/null)" != "$journald_conf" ]; then
  mkdir -p /etc/systemd/journald.conf.d
  printf '%s\n' "$journald_conf" > /etc/systemd/journald.conf.d/rinkside.conf
  systemctl restart systemd-journald
fi

# Only now is anything stopped (every step above can fail). nhl-match restarts below.
systemctl stop nhl-match 2>/dev/null || true
if systemctl is-enabled nhl-blaze >/dev/null 2>&1 || systemctl is-active nhl-blaze >/dev/null 2>&1; then
  systemctl disable --now nhl-blaze
fi
if [ -n "$migrate" ]; then
  # Moved, not copied, once nhl-blaze is down: posts still waiting are sent once, by slot a.
  if [ -d $legacy/result-queue ]; then mv $legacy/result-queue $sa/; fi
  chown -R nhl:nhl $sa
fi
touch $migrated
systemctl daemon-reload
# nhl-tunnel first: it takes UDP 47801 from a match server of before the split (stopped above).
systemctl enable --now nhl-tunnel
systemctl enable --now nhl-backup.timer
systemctl enable --now nhl-match nhl-redirector
# The active slot: started if it isn't running; a running one keeps its matches.
active=a
[ "$(cat /opt/nhl/slots/active)" = 16768 ] && active=b
systemctl enable --now "nhl-blaze@$active"
if [ -n "$bot" ]; then
  systemctl enable nhl-bot >/dev/null 2>&1
  systemctl restart nhl-bot
fi
if [ -n "$issue_args" ]; then
  systemctl daemon-reload
  systemctl enable nhl-issues >/dev/null 2>&1
  systemctl restart nhl-issues
fi
sleep 3
systemctl --no-pager --lines=0 status nhl-tunnel nhl-match nhl-redirector "nhl-blaze@$active" || true
ip="$(curl -s https://checkip.amazonaws.com || true)"
echo
if [ -n "$domain" ]; then
  echo "Done. Launcher server address: https://$domain"
else
  echo "Done. Launcher server address: http://${ip:-<public IP of this machine>}:8470"
fi
echo "Logs: journalctl -u nhl-blaze@$active -f   /   journalctl -u nhl-match -f   /   journalctl -u nhl-tunnel -f"
echo "      journalctl -u nhl-redirector -f   /   journalctl -u nhl-bot -f"
echo "Blaze updates: sudo nhl-blaze-deploy <nhl-server.tar.gz> (tools/deploy/README.md)"
if [ -n "$domain" ]; then web="80, 443"; else web="8470"; fi
echo "Cloud firewall (e.g. an AWS security group): allow TCP 42124, 16767, 16768, $web,"
echo "UDP 47801, and UDP and TCP 17600-27699 (Online Team Play relays and their spectator streams)."
