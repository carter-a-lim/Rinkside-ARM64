#!/usr/bin/env bash
# The production blue/green scripts (setup.sh, blaze_deploy.sh) in a throwaway container:
# python:3.12-slim with stubs/ (a systemctl that runs the units' ExecStart, curl, psql...) and
# Postgres beside it, the real linux-x64 Blaze build and match server. A stand-in game
# (tools/tests/test_slot_client.cs) on this PC asks the redirector and holds games.
#   - setup.sh dies partway through the first switch (fault/cp): the old services still run;
#     the next run still moves the result queue and the certificate
#   - setup.sh migrates the single nhl-blaze of before into slot a; a re-run changes nothing
#   - nhl-blaze-deploy switches slots, refuses while the idle slot drains, rolls back
#   - refusals: unsafe paths in a long listing, links; a build that fails its health check
#     leaves the slot on its build of before; a failed rollback leaves the slot as it was
#   - a starting slot reloads the HUT card tables without a reader ever finding one missing
#   - a drained slot's leftover result posts go out when it is started by hand (README.md)
#   - the staging deploy.sh (stub docker): the same refusals, links switched back when
#     docker compose up fails, a healthy deploy switching slots
# Run from Git Bash on Windows with Docker Desktop: bash tools/deploy/test/slots.sh
# The first run builds the linux-x64 Blaze (dotnet publish) and the client into out/slots
# (REBUILD=1 builds again; the client needs online/blazeserver built -c Debug). Every check's
# result goes to out/slots/results.log, each step's output beside it. KEEP=1 keeps the containers.
set -uo pipefail
export MSYS_NO_PATHCONV=1   # Git Bash: leave docker paths alone
here="$(cd "$(dirname "$0")" && pwd)"
repo="$(cd "$here/../../.." && pwd)"
out="$here/out/slots"
mkdir -p "$out"
exec > >(tee "$out/results.log") 2>&1
c=bgtest-slots
pg=bgtest-slots-pg
net=bgtest-slots-net
fails=0
ok() { echo "ok   $1"; }
bad() { echo "FAIL $1"; fails=$((fails + 1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
x() { docker exec "$c" bash -c "$1"; }
client() { (cd "$out/client" && dotnet slotclient.dll "$@" 2>&1); }
hold() {  # <port> <user> <xuid> <log>: creates a game and holds it until $out/release exists
  rm -f "$out/release"
  (cd "$out/client" && dotnet slotclient.dll session 127.0.0.1 "$1" "$2" "$3" create "hold:$(cygpath -w "$out/release")" > "$out/$4" 2>&1 &)
}
logged() { x "grep -q '$2' /run/fake-systemd/$1.log"; }
last_run() { x "awk '/^== start/{s=\"\"} {s=s \$0 \"\n\"} END{printf \"%s\", s}' /run/fake-systemd/$1.log"; }  # the unit's last start
exited0() { [ "$(x "cat /run/fake-systemd/$1.exit 2>/dev/null")" = 0 ]; }
active_is() { [ "$(x 'cat /opt/nhl/slots/active')" = "$1" ]; }
slot_report() {  # <slot>: "<games> <draining>" from its latest presence at the match server, or "none"
  x 'curl -fsS -H "X-Server-Key: $(cat /opt/nhl/server.key)" -d "{\"op\":\"presence\"}" http://127.0.0.1:8470/api/server/tunnel' |
    python -c 'import json, sys
s = json.load(sys.stdin)["presence"].get(sys.argv[1])
print("none" if s is None else "%d %s" % (len(s["games"]), str(s["draining"]).lower()))' "$1"
}
presence_has() {
  x 'curl -fsS -H "X-Server-Key: $(cat /opt/nhl/server.key)" -d "{\"op\":\"presence\"}" http://127.0.0.1:8470/api/server/tunnel' | grep -q "\"$1\""
}
until_() {  # <seconds> <command>
  for _ in $(seq "$1"); do eval "$2" && return 0; sleep 1; done; return 1
}
cleanup() {
  touch "$out/release"
  docker rm -fv "$c" "$pg" >/dev/null 2>&1
  docker network rm "$net" >/dev/null 2>&1
}
[ -n "${KEEP:-}" ] || trap cleanup EXIT
cleanup

# The package, as build_package.ps1 lays it out (the linux-x64 build only), and the client.
pkg="$out/pkg/nhl-server"
if [ -n "${REBUILD:-}" ] || [ ! -f "$pkg/blazeserver-linux-x64/blazeserver" ]; then
  echo "== building the linux-x64 Blaze"
  rm -rf "$pkg/blazeserver-linux-x64"
  (cd "$repo" && dotnet publish online/blazeserver/BlazeServer.csproj -c Release -r linux-x64 --self-contained true \
    -p:PublishSingleFile=true -p:InvariantGlobalization=true -o "$(cygpath -w "$pkg/blazeserver-linux-x64")" -v q) ||
    { echo "FAIL dotnet publish"; exit 1; }
fi
if [ -n "${REBUILD:-}" ] || [ ! -f "$out/client/slotclient.dll" ]; then
  echo "== building the stand-in game"
  bin="$repo/online/blazeserver/bin/Debug/net8.0"
  csc="/c/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/MSBuild/Current/Bin/Roslyn/csc.exe"
  [ -f "$bin/blazeserver.dll" ] || { echo "FAIL build online/blazeserver/BlazeServer.csproj -c Debug first"; exit 1; }
  rt="$(dotnet --list-runtimes | grep '^Microsoft.NETCore.App 8\.' | tail -1)"   # name version [folder]
  ver="${rt#Microsoft.NETCore.App }"; ver="${ver%% *}"
  fw="$(cygpath -u "$(sed 's/.*\[\(.*\)\]/\1/' <<<"$rt")")/$ver"
  rm -rf "$out/client"; mkdir -p "$out/client"
  cp "$bin"/*.dll "$out/client/"
  refs=()
  for f in "$fw"/*.dll; do
    b="$(basename "$f")"
    [[ $b =~ ^(System|Microsoft|netstandard|mscorlib) && $b != *Native* ]] && refs+=("/r:$(cygpath -w "$f")")
  done
  for f in "$out/client"/*.dll; do refs+=("/r:$(cygpath -w "$f")"); done
  "$csc" /nologo /noconfig /nostdlib /langversion:latest /nullable:disable /target:exe \
    "/out:$(cygpath -w "$out/client/slotclient.dll")" "${refs[@]}" "$(cygpath -w "$repo/tools/tests/test_slot_client.cs")" ||
    { echo "FAIL client compilation"; exit 1; }
  echo '{"runtimeOptions":{"tfm":"net8.0","framework":{"name":"Microsoft.NETCore.App","version":"8.0.0"}}}' > "$out/client/slotclient.runtimeconfig.json"
fi
rm -rf "$pkg/matchserver"; mkdir -p "$pkg/matchserver"
for f in matchserver.py gmconnected.py telemetry.py discordbot.py spectate.py ticklogs.py namefilter.py tunnelsplit.py; do
  cp "$repo/online/matchserver/$f" "$pkg/matchserver/"
done
for s in setup.sh blaze_deploy.sh; do tr -d '\r' < "$repo/tools/deploy/$s" > "$pkg/$s"; done
tr -d '\r' < "$repo/tools/deploy/staging/deploy.sh" > "$out/pkg/staging-deploy.sh"
chmod +x "$pkg/setup.sh" "$pkg/blaze_deploy.sh"
(cd "$out/pkg" && tar -czf nhl-server.tar.gz nhl-server)
# A build that fails its health check: it exits at once.
rm -rf "$out/pkg/bad"; mkdir -p "$out/pkg/bad/nhl-server/blazeserver-linux-x64"
printf '#!/bin/sh\necho "bad build"\nexit 1\n' > "$out/pkg/bad/nhl-server/blazeserver-linux-x64/blazeserver"
(cd "$out/pkg/bad" && tar -czf ../bad.tar.gz nhl-server)

# Throwaway keys, made for this run.
dbkey="$(python -c 'import secrets; print(secrets.token_hex(16))')"
docker network create "$net" >/dev/null
docker run -d --name "$c" --network "$net" -p 52224:42124 -p 36867:16767 -p 36868:16768 \
  -v "$(cd "$out/pkg" && pwd -W):/pkg:ro" -v "$(cd "$here" && pwd -W):/t:ro" python:3.12-slim sleep 3600 >/dev/null
docker run -d --name "$pg" --network "container:$c" -e POSTGRES_USER=nhl -e POSTGRES_PASSWORD="$dbkey" \
  -e POSTGRES_DB=rinkside postgres:16-alpine >/dev/null
x 'for s in /t/stubs/*; do tr -d "\r" < "$s" > "/usr/local/bin/${s##*/}"; chmod 755 "/usr/local/bin/${s##*/}"; done
   ln -sf /usr/local/bin/psql /usr/bin/psql; ln -sf /usr/local/bin/python3 /usr/bin/python3'

# Today's install: one nhl-blaze in /opt/nhl/blaze with its config, a HUT file, a certificate,
# the keys; nhl-match as master's setup.sh runs it.
docker exec -e DBKEY="$dbkey" "$c" bash -c '
set -e
useradd --system --home-dir /opt/nhl --shell /usr/sbin/nologin nhl
mkdir -p /opt/nhl/blaze/result-queue /opt/nhl/match /etc/systemd/system
cp -r /pkg/nhl-server/blazeserver-linux-x64/. /opt/nhl/blaze/
cp -r /pkg/nhl-server/matchserver/. /opt/nhl/match/
python3 -c "import secrets; print(secrets.token_hex(24))" > /opt/nhl/server.key
python3 -c "import secrets; print(secrets.token_hex(24))" > /opt/nhl/observer.key
echo "$DBKEY" > /opt/nhl/db.key
cat > /opt/nhl/blaze/zamboni-config.yml <<EOF
CoreServerIp: auto
LogLevel: Info
ZamboniTopology: PeerHosted
StartLocalGameServerProvider: true
MatchServerUrl: http://127.0.0.1:8470
MatchServerKey: $(cat /opt/nhl/server.key)
NewsTitle: RinkSide
NewsText: Legacy news text kept.
DatabaseConnectionString: Host=127.0.0.1;Port=5432;Username=nhl;Password=$DBKEY;Database=rinkside
ObserverKey: $(cat /opt/nhl/observer.key)
EOF
printf "MatchmakingServers:\n- 127.0.0.1\nPublicIp: auto\nZProtocolPort: 3737\nPortRangeStart: 17600\nPortRangeEnd: 17700\n" > /opt/nhl/blaze/game-server-provider-config.yml
cp /opt/nhl/blaze/hut/*.yml /opt/nhl/blaze/ 2>/dev/null || true
printf "\n# edited\n" >> "$(ls /opt/nhl/blaze/*.yml | grep -v -e zamboni -e game-server | head -1)"
echo "not a real certificate" > /opt/nhl/blaze/gosredirector_mod.pfx
chown -R nhl:nhl /opt/nhl
cat > /etc/systemd/system/nhl-blaze.service <<EOF
[Service]
WorkingDirectory=/opt/nhl/blaze
ExecStart=/opt/nhl/blaze/blazeserver
Environment=DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
EOF
cat > /etc/systemd/system/nhl-match.service <<EOF
[Service]
WorkingDirectory=/opt/nhl/match
ExecStart=/usr/bin/python3 /opt/nhl/match/matchserver.py --db /opt/nhl/match/matchserver.db --server-key-file /opt/nhl/server.key
EOF
systemctl enable --now nhl-match nhl-blaze
'
check "today's nhl-blaze runs" "until_ 60 'logged nhl-blaze \"Zamboni3 rolling started\"'"
# A post still waiting at the switch: nhl-blaze reads its queue only when it starts.
x 'echo "{\"Path\":\"/api/server/results\",\"Key\":\"test-1\",\"Body\":\"{}\"}" > /opt/nhl/blaze/result-queue/waiting-1.json'

echo "== setup.sh dies partway through the first switch (a cp fails)"
x 'tr -d "\r" < /t/fault/cp > /usr/local/bin/cp; chmod 755 /usr/local/bin/cp'
x 'cd /pkg/nhl-server && ./setup.sh' > "$out/setup0.log" 2>&1
check "failed setup.sh: exit non-zero" "[ \$? -ne 0 ] && grep -q 'injected failure' '$out/setup0.log'"
x 'rm /usr/local/bin/cp'
check "failed setup.sh: nhl-blaze and nhl-match still run" "x 'systemctl is-active nhl-blaze nhl-match'"

echo "== setup.sh (the first switch)"
x 'cd /pkg/nhl-server && ./setup.sh' > "$out/setup1.log" 2>&1
check "setup.sh exit 0" "[ \$? -eq 0 ]"
check "nhl-blaze stopped and disabled" "! x 'systemctl is-active nhl-blaze' && ! x 'systemctl is-enabled nhl-blaze'"
check "legacy files kept" "x '[ -f /opt/nhl/blaze/zamboni-config.yml ] && [ -x /opt/nhl/blaze/blazeserver ]'"
check "slot a: legacy config, slot keys" "x 'c=/opt/nhl/slots/a/zamboni-config.yml; grep -q \"^NewsText: Legacy news text kept.\" \$c && grep -q \"^ObserverKey: \" \$c && grep -q \"^Slot: a\$\" \$c && grep -q \"^CoreServerPort: 16767\$\" \$c && grep -q \"^ApiServerPort: .8082.\$\" \$c && grep -q \"^CoreServerZProtocolPort: 3939\$\" \$c && grep -q \"^HostRedirectorInstance: false\$\" \$c && grep -q \"^DrainFile: /opt/nhl/slots/a/drain\$\" \$c && grep -q \"^    ZProtocolPort: 3737\$\" \$c && [ \$(grep -c ^DatabaseConnectionString: \$c) -eq 1 ]'"
check "slot b: copy with its own ports" "x 'c=/opt/nhl/slots/b/zamboni-config.yml; g=/opt/nhl/slots/b/game-server-provider-config.yml; grep -q \"^Slot: b\$\" \$c && grep -q \"^CoreServerPort: 16768\$\" \$c && grep -q \"^ApiServerPort: .8083.\$\" \$c && grep -q \"^CoreServerZProtocolPort: 3941\$\" \$c && grep -q \"^    ZProtocolPort: 3738\$\" \$c && grep -q \"^ObserverKey: \" \$c && grep -q \"^ZProtocolPort: 3738\$\" \$g && grep -q \"^PortRangeStart: 22700\$\" \$g && grep -q \"^PortRangeEnd: 27700\$\" \$g'"
check "slot a's relay range 17700-22700" "x 'g=/opt/nhl/slots/a/game-server-provider-config.yml; grep -q \"^PortRangeStart: 17700\$\" \$g && grep -q \"^PortRangeEnd: 22700\$\" \$g'"
check "edited HUT file, result queue moved, certificate with the redirector" "x 'grep -lq edited /opt/nhl/slots/a/*.yml && [ ! -d /opt/nhl/blaze/result-queue ] && [ -f /opt/nhl/redirector/gosredirector_mod.pfx ]'"
check "redirector config (mode 600) and active slot a" "x 'grep -q \"^RedirectorOnly: true\" /opt/nhl/redirector/zamboni-config.yml && grep -q \"^CoreServerIp: auto\" /opt/nhl/redirector/zamboni-config.yml && [ \"\$(stat -c %a /opt/nhl/redirector/zamboni-config.yml)\" = 600 ] && [ \"\$(cat /opt/nhl/slots/active)\" = 16767 ]'"
check "nhl-match: both slots' APIs and the observer key (mode 600)" "x 'grep -qF -- \" --blaze-api a=http://127.0.0.1:8082/nhl14,b=http://127.0.0.1:8083/nhl14 --observer-key-file /opt/nhl/observer.key\" /etc/systemd/system/nhl-match.service && [ \"\$(stat -c %a /opt/nhl/observer.key)\" = 600 ]'"
check "firewall: relay callback ports 3939 and 3941 loopback only" "x 'grep -q -- \"--dport 3939 ! -i lo -j DROP\" /run/iptables.log && grep -q -- \"--dport 3941 ! -i lo -j DROP\" /run/iptables.log'"
check "nhl-redirector, nhl-blaze@a, nhl-match, nhl-tunnel running" "x 'systemctl is-active nhl-redirector nhl-blaze@a nhl-match nhl-tunnel'"
check "slot a started" "until_ 60 'logged nhl-blaze@a \"Zamboni3 rolling started\"'"
check "slot a: Hockey Ultimate Team on (the edited HUT file loads)" "! logged nhl-blaze@a 'Hockey Ultimate Team off' && ! logged nhl-blaze@a 'Configuration error in hut configs'"
check "redirector: slot a" "until_ 20 \"client redirect 127.0.0.1 52224 | grep -q ':16767\$'\""
check "slot a's presence at the match server" "until_ 20 'presence_has a'"
check "nhl-match: watcher lists on" "! last_run nhl-match | grep -q 'watcher lists are off'"
check "slot a sent the result post it took over" "until_ 30 \"x '[ ! -f /opt/nhl/slots/a/result-queue/waiting-1.json ]'\" && logged nhl-blaze@a 'result /api/server/results test-1 ->' && ! logged nhl-blaze 'test-1'"

echo "== setup.sh again (changes nothing that runs)"
before="$(x 'cat /run/fake-systemd/nhl-blaze@a.pid; md5sum /opt/nhl/slots/*/zamboni-config.yml /opt/nhl/slots/*/game-server-provider-config.yml /opt/nhl/redirector/zamboni-config.yml')"
x 'cd /pkg/nhl-server && ./setup.sh' > "$out/setup2.log" 2>&1
check "setup.sh again: exit 0" "[ \$? -eq 0 ]"
after="$(x 'cat /run/fake-systemd/nhl-blaze@a.pid; md5sum /opt/nhl/slots/*/zamboni-config.yml /opt/nhl/slots/*/game-server-provider-config.yml /opt/nhl/redirector/zamboni-config.yml')"
check "slot a not restarted, configs unchanged" "[ \"\$before\" = \"\$after\" ]"

echo "== deploy 1: into slot b"
x 'nhl-blaze-deploy /pkg/nhl-server.tar.gz' > "$out/deploy1.log" 2>&1
check "deploy 1 exit 0" "[ \$? -eq 0 ]"
check "active is slot b, a drains" "x '[ \"\$(cat /opt/nhl/slots/active)\" = 16768 ] && [ -f /opt/nhl/slots/a/drain ] && systemctl is-enabled nhl-blaze@b && ! systemctl is-enabled nhl-blaze@a'"
check "redirector: slot b, no restart" "client redirect 127.0.0.1 52224 | grep -q ':16768$'"
check "slot a (no games) exits 0" "until_ 20 'exited0 nhl-blaze@a'"

echo "== deploy 2: into slot a while slot b holds a game"
hold 36868 user_1 1001 holder1.log
check "a game on slot b" "until_ 30 \"grep -q 'create ok' '$out/holder1.log'\""
x 'nhl-blaze-deploy /pkg/nhl-server.tar.gz' > "$out/deploy2.log" 2>&1
check "deploy 2 exit 0" "[ \$? -eq 0 ]"
check "active is slot a, b drains with its game" "active_is 16767 && until_ 10 'logged nhl-blaze@b \"drain: waiting for game\"' && x 'systemctl is-active nhl-blaze@b'"
check "draining slot b refuses a new game" "client session 127.0.0.1 36868 user_2 1002 create | grep -q 'create error GAMEMANAGER_ERR_GAME_PROTOCOL_VERSION_MISMATCH'"
x 'nhl-blaze-deploy /pkg/nhl-server.tar.gz' > "$out/deploy3.log" 2>&1
check "deploy 3 refused while b drains" "[ \$? -ne 0 ] && grep -q 'refused: slot b still drains' '$out/deploy3.log'"

echo "== rollback to slot b while it drains"
# A slot resends an unchanged presence only every 20 s. Here its last report at the match
# server says "not draining, no games" (a report from before the drain looks like that): the
# rollback must wait for one sent after the drain file went, which lists b's game.
check "slot b reports draining" "until_ 15 '[ \"\$(slot_report b)\" = \"1 true\" ]'"
x 'curl -fsS -H "X-Server-Key: $(cat /opt/nhl/server.key)" -H "X-Blaze-Slot: b" -d "{\"players\":{},\"rooms\":[],\"games\":[],\"draining\":false}" http://127.0.0.1:8470/api/server/presence > /dev/null'
x 'nhl-blaze-deploy --rollback' > "$out/rollback1.log" 2>&1
check "rollback exit 0" "[ \$? -eq 0 ]"
check "rollback waited for slot b's report after its drain file went (it lists b's game)" "[ \"\$(slot_report b)\" = '1 false' ]"
check "active is slot b again, it takes games" "x '[ \"\$(cat /opt/nhl/slots/active)\" = 16768 ] && [ ! -f /opt/nhl/slots/b/drain ]' && client session 127.0.0.1 36868 user_3 1003 create | grep -q 'create ok'"
check "slot a exits 0" "until_ 20 'exited0 nhl-blaze@a'"
touch "$out/release"
sleep 2
check "slot b keeps running" "x 'systemctl is-active nhl-blaze@b'"

echo "== refused packages (slot a idle)"
x 'python3 - <<EOF
import io, tarfile
def add(t, name, kind=tarfile.REGTYPE, link=""):
    i = tarfile.TarInfo(name); i.type = kind; i.linkname = link
    t.addfile(i, io.BytesIO(b"") if kind == tarfile.REGTYPE else None)
# An unsafe name first, then a listing far longer than a pipe holds.
with tarfile.open("/tmp/unsafe.tar.gz", "w:gz") as t:
    add(t, "../evil")
    for n in range(3000): add(t, "nhl-server/filler/%s%05d" % ("f" * 60, n))
with tarfile.open("/tmp/link.tar.gz", "w:gz") as t:
    add(t, "nhl-server/blazeserver-linux-x64/blazeserver")
    add(t, "nhl-server/escape", tarfile.SYMTYPE, "/etc")
EOF'
x 'nhl-blaze-deploy /tmp/unsafe.tar.gz' > "$out/unsafe.log" 2>&1
check "unsafe path early in a long listing: refused" "[ \$? -ne 0 ] && grep -q 'refused: unsafe paths' '$out/unsafe.log'"
x 'nhl-blaze-deploy /tmp/link.tar.gz' > "$out/link.log" 2>&1
check "link in the package: refused" "[ \$? -ne 0 ] && grep -q 'refused: links' '$out/link.log'"

echo "== rollback to a stopped slot a while the match server is down (fails)"
x 'systemctl stop nhl-match'
x 'nhl-blaze-deploy --rollback' > "$out/rollback-down.log" 2>&1
check "failed rollback: exit non-zero, active still b" "[ \$? -ne 0 ] && active_is 16768"
check "failed rollback: slot a stopped again" "! x 'systemctl is-active nhl-blaze@a'"
x 'systemctl stop nhl-blaze@a; systemctl start nhl-match'   # the same state either way
check "match server back, slot b's presence" "until_ 30 'presence_has b'"

echo "== a build that fails its health check, into slot a"
good="$(x 'md5sum < /opt/nhl/slots/a/build/blazeserver')"
x 'nhl-blaze-deploy /pkg/bad.tar.gz' > "$out/deploy-bad.log" 2>&1
check "bad deploy: exit non-zero, active still b" "[ \$? -ne 0 ] && active_is 16768"
check "bad deploy: slot a stopped" "! x 'systemctl is-active nhl-blaze@a'"
check "bad deploy: slot a back on its build of before (what --rollback starts)" "[ \"\$(x 'md5sum < /opt/nhl/slots/a/build/blazeserver')\" = \"$good\" ]"

echo "== rollback to a draining slot b while the match server is down (fails)"
hold 36868 user_4 1004 holder2.log
check "a game on slot b" "until_ 30 \"grep -q 'create ok' '$out/holder2.log'\""
# Slot a reloads every HUT card table as it starts (their hashes forgotten) while slot b serves
# HUT: a reader in its own transactions must never find fcc_playercards missing or empty.
docker exec "$pg" psql -U nhl -d rinkside -qc "DELETE FROM hut_static_files" > /dev/null
(docker exec "$pg" psql -U nhl -d rinkside -c "DO \$\$ DECLARE n int; seen int := 0; bad int := 0; t0 timestamptz := clock_timestamp(); BEGIN
  WHILE clock_timestamp() - t0 < interval '60 s' LOOP
    IF to_regclass('public.fcc_playercards') IS NULL THEN bad := bad + 1;
    ELSE EXECUTE 'SELECT count(*) FROM fcc_playercards' INTO n; IF n = 0 THEN bad := bad + 1; END IF; END IF;
    seen := seen + 1; COMMIT;
  END LOOP; RAISE NOTICE 'hut reads: %, missing or empty: %', seen, bad; END \$\$" > "$out/hut-reader.log" 2>&1 &)
x 'nhl-blaze-deploy /pkg/nhl-server.tar.gz' > "$out/deploy4.log" 2>&1
check "deploy 4 (into a) exit 0, b drains" "[ \$? -eq 0 ] && active_is 16767 && x '[ -f /opt/nhl/slots/b/drain ]'"
check "slot a reloaded the HUT card tables" "last_run nhl-blaze@a | grep -q 'HUT: loaded public.fcc_playercards'"
check "HUT tables never missing or empty while reloaded" "until_ 70 \"grep -qE 'hut reads|ERROR' '$out/hut-reader.log'\" && grep -q 'missing or empty: 0\$' '$out/hut-reader.log' && ! grep -q ERROR '$out/hut-reader.log'"
x 'systemctl stop nhl-match'
x 'nhl-blaze-deploy --rollback' > "$out/rollback-drain.log" 2>&1
check "failed rollback: exit non-zero, active still a" "[ \$? -ne 0 ] && active_is 16767"
check "failed rollback: slot b runs and drains again" "x '[ -f /opt/nhl/slots/b/drain ] && systemctl is-active nhl-blaze@b' && until_ 10 \"last_run nhl-blaze@b | tail -n 20 | grep -q 'drain: started'\""
x 'systemctl start nhl-match'
touch "$out/release"
check "slot b exits 0 once its game ends" "until_ 30 'exited0 nhl-blaze@b'"

echo "== a drained slot's leftover result post (README: start it by hand)"
x 'systemctl stop nhl-blaze@b; mkdir -p /opt/nhl/slots/b/result-queue; touch /opt/nhl/slots/b/drain
   echo "{\"Path\":\"/api/server/results\",\"Key\":\"test-2\",\"Body\":\"{}\"}" > /opt/nhl/slots/b/result-queue/left-2.json'
sleep 5
check "the active slot leaves it alone" "x '[ -f /opt/nhl/slots/b/result-queue/left-2.json ]'"
x 'systemctl start nhl-blaze@b'
check "started by hand, slot b sends it and exits 0" "until_ 60 'exited0 nhl-blaze@b' && x '[ ! -f /opt/nhl/slots/b/result-queue/left-2.json ]' && logged nhl-blaze@b 'result /api/server/results test-2 ->'"
check "active still a" "active_is 16767"

echo "== staging deploy.sh (stub docker)"
x 'set -e; s=/srv/stg; mkdir -p $s/data/slots/a $s/data/slots/b $s/releases/old /tmp/stg/blaze /tmp/stg/match
   echo 16767 > $s/data/slots/active
   for l in current slot-a slot-b redirector-release tunnel-release; do ln -sfn $s/releases/old $s/$l; done
   printf "#!/bin/sh\n" > /tmp/stg/blaze/blazeserver; chmod +x /tmp/stg/blaze/blazeserver; touch /tmp/stg/match/matchserver.py
   tar -czf /tmp/stg.tar.gz -C /tmp/stg blaze match'
stg() { x "STAGING_DIR=/srv/stg bash /pkg/staging-deploy.sh < $1"; }
stg /tmp/unsafe.tar.gz > "$out/staging-unsafe.log" 2>&1
check "staging: unsafe path early in a long listing refused" "[ \$? -ne 0 ] && grep -q 'refused: unsafe paths' '$out/staging-unsafe.log'"
stg /tmp/link.tar.gz > "$out/staging-link.log" 2>&1
check "staging: link refused" "[ \$? -ne 0 ] && grep -q 'refused: links' '$out/staging-link.log'"
x 'touch /run/fail-up'
stg /tmp/stg.tar.gz > "$out/staging-upfail.log" 2>&1
check "staging: compose up fails: exit non-zero" "[ \$? -ne 0 ] && grep -q 'injected failure' '$out/staging-upfail.log'"
check "staging: current and slot-b back on the release of before" "x '[ \"\$(readlink /srv/stg/current)\" = /srv/stg/releases/old ] && [ \"\$(readlink /srv/stg/slot-b)\" = /srv/stg/releases/old ]'"
x 'rm /run/fail-up; touch /run/healthy; sleep 1'   # sleep: a new release id (it holds the second)
stg /tmp/stg.tar.gz > "$out/staging-ok.log" 2>&1
check "staging: a healthy deploy switches to slot b, a drains" "[ \$? -eq 0 ] && x 's=/srv/stg; [ \"\$(cat \$s/data/slots/active)\" = 16768 ] && [ -f \$s/data/slots/a/drain ] && [ \"\$(readlink \$s/slot-b)\" != \$s/releases/old ] && [ \"\$(readlink \$s/current)\" = \"\$(readlink \$s/slot-b)\" ]'"

for u in nhl-blaze@a nhl-blaze@b nhl-match nhl-blaze; do x "cat /run/fake-systemd/$u.log" > "$out/$u.log" 2>&1; done
echo "failures: $fails"
exit $fails
