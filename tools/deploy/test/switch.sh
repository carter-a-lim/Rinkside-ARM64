#!/usr/bin/env bash
# A server update as production gets it, on a throwaway Ubuntu with real systemd, PostgreSQL and this repo's setup.sh and
# nhl-blaze-deploy: the version of before is installed and a match is on; the new one is deployed over it. Checked:
#   - setup.sh again, nhl-blaze-deploy and an nhl-match restart leave a match being played alone (no round late by 0.5 s)
#   - new sign-ins get the new version, on its slot's own relay ports, many matches in one relay process
#   - the old slot exits by itself once its match is over; --rollback brings it back, the match on the new one goes on
# Run as root on Linux (WSL too) with systemd-container and debootstrap installed; no network is used inside, nothing
# outside $work is changed:
#   switch.sh <old package folder> <new package folder> <folder with rinkside-blaze-harness and rinkside-relay-harness>
# A package folder: nhl-server/ as build_package.ps1 lays it out, with the Rust Blaze, and rust/ (rust_switch.sh as nhl-rust,
# rinkside-match). $WORK (default /root/depsim) takes results.log, and the services' logs beside it.
set -uo pipefail
old="$(realpath "$1")"; new="$(realpath "$2")"; tools="$(realpath "$3")"
work="${WORK:-/root/depsim}"; base="${BASE:-$work/vm}"; root="$work/run"; m="rinkside-switch-$$"
[ -d "$base/etc" ] || debootstrap --variant=minbase --components=main,universe \
  --include=systemd,systemd-sysv,dbus,curl,ca-certificates,python3,python3-pil,postgresql,iptables,iproute2,procps,sudo \
  jammy "$base" http://archive.ubuntu.com/ubuntu || exit 1
mkdir -p "$work"; exec > "$work/results.log" 2>&1
fails=0
check() { if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; fails=$((fails + 1)); fi; }
until_() { for _ in $(seq "$1"); do eval "$2" && return 0; sleep 1; done; return 1; }
leader=""
x() { nsenter -t "$leader" -m -u -i -n -p -C -- /bin/bash -c "$1"; }
cleanup() {
  if [ -n "$leader" ]; then
    for u in nhl-blaze@a nhl-blaze@b nhl-match nhl-redirector nhl-tunnel; do x "journalctl -u $u --no-pager" > "$work/$u.log" 2>&1; done
    kill -s RTMIN+4 "$leader" 2>/dev/null; sleep 2; kill -9 "$leader" 2>/dev/null
  fi
  jobs -p | xargs -r kill 2>/dev/null
}
trap cleanup EXIT

rm -rf "$root"; cp -a "$base" "$root"
mkdir -p "$root/pkg"; cp -r "$old" "$root/pkg/old"; cp -r "$new" "$root/pkg/new"; cp "$tools"/rinkside-{blaze,relay}-harness "$root/pkg/"
tar -czf "$root/pkg/new.tar.gz" -C "$new" nhl-server
systemd-nspawn -q -D "$root" -M $m --private-network --register=no --keep-unit -b > "$work/console.log" 2>&1 &
nspawn=$!
until_ 20 'leader=$(pgrep -P $nspawn | head -1); [ -n "$leader" ] && x "systemctl is-system-running 2>/dev/null | grep -qE \"running|degraded\""' || { echo "FAIL the machine did not start"; tail "$work/console.log"; exit 1; }

echo "== the version of before, as setup.sh installs it"
# Addresses are set: "auto" asks the Internet. 127.0.0.5: setup.sh turns 127.0.0.1 into auto.
x 'mkdir -p /opt/nhl/slots/a /opt/nhl/rust && cd /opt/nhl && python3 -c "import secrets; print(secrets.token_hex(24))" > server.key &&
  printf "CoreServerIp: 127.0.0.1\nLogLevel: Info\nZamboniTopology: PeerHosted\nStartLocalGameServerProvider: true\nMatchServerUrl: http://127.0.0.1:8470\nMatchServerKey: $(cat server.key)\nNewsTitle: RinkSide\nNewsText: test\n" > slots/a/zamboni-config.yml &&
  printf "MatchmakingServers:\n- 127.0.0.1\nPublicIp: 127.0.0.5\nZProtocolPort: 3737\nPortRangeStart: 17600\nPortRangeEnd: 17700\n" > slots/a/game-server-provider-config.yml'
x 'cd /pkg/old/nhl-server && timeout 90 bash -x setup.sh' > "$work/setup-old.log" 2>&1
check "setup.sh of before" "[ $? -eq 0 ]"
x 'cp /pkg/old/rust/* /opt/nhl/rust/ && /opt/nhl/rust/nhl-rust on match' > "$work/match-old.log" 2>&1
check "nhl-match runs rinkside-match" "x 'systemctl cat nhl-match | grep -q ^ExecStart=/opt/nhl/rust/rinkside-match && systemctl is-active -q nhl-match'"
check "slot a answers" "until_ 30 'x \"curl -fsS -m 2 -o /dev/null http://127.0.0.1:8082/nhl14/status\"'"

hold() {  # <name> <xuid>: two players in a match until /tmp/<name>.end exists
  x "rm -f /tmp/$1.*; setsid /pkg/rinkside-blaze-harness hold --redirector 127.0.0.1:42124 --name $1 --xuid $2 --until /tmp/$1.end > /tmp/$1.log 2>&1 < /dev/null &"
  until_ 40 "x 'grep -qE \"hold: (core|FAILED)\" /tmp/$1.log'"; x "cat /tmp/$1.log" | sed 's/^/     /'
}
play() {  # <name> <seconds>
  x "setsid /pkg/rinkside-relay-harness play --server \$(sed -n 's/.* relay //p' /tmp/$1.log) --seconds $2 > /tmp/$1.play 2>&1 < /dev/null; echo \"exit \$?\" >> /tmp/$1.play" &
}
played() { until_ 100 "x 'grep -q ^exit /tmp/$1.play'"; x "cat /tmp/$1.play" | sed 's/^/     /'; x "grep -qx 'exit 0' /tmp/$1.play"; }
in_match() { x "! grep -q FAILED /tmp/$1.log && pgrep -f 'hold .*--name $1 ' > /dev/null"; }

echo "== a match on it, then the update"
hold first 7001
check "the first match is on slot a, ports of before" "x 'grep -qE \"core 127.0.0.1:16767 .* relay 127.0.0.5:176[0-4][0-9]\" /tmp/first.log'"
play first 60
sleep 3
x 'cd /pkg/new/nhl-server && timeout 90 bash -x setup.sh' > "$work/setup-new.log" 2>&1
check "setup.sh of the new version" "[ $? -eq 0 ]"
check "new relay ports in both slots" "x 'cd /opt/nhl/slots; grep -qx \"PortRangeStart: 17700\" a/game-server-provider-config.yml && grep -qx \"PortRangeEnd: 22700\" a/game-server-provider-config.yml && grep -qx \"PortRangeStart: 22700\" b/game-server-provider-config.yml && grep -qx \"PortRangeEnd: 27700\" b/game-server-provider-config.yml'"
x 'cp /pkg/new/rust/rinkside-match /opt/nhl/rust/rinkside-match.new && mv /opt/nhl/rust/rinkside-match.new /opt/nhl/rust/rinkside-match && /opt/nhl/rust/nhl-rust on match' > "$work/match-new.log" 2>&1
check "nhl-match on the new version" "[ $? -eq 0 ]"
x 'nhl-blaze-deploy /pkg/new.tar.gz' > "$work/deploy.log" 2>&1
check "nhl-blaze-deploy" "[ $? -eq 0 ]"
sed 's/^/     /' "$work/deploy.log"
check "sign-ins go to slot b; slot a still runs" "x '[ \$(cat /opt/nhl/slots/active) = 16768 ] && systemctl is-active -q nhl-blaze@a nhl-blaze@b'"
hold second 7101
check "the next match is on slot b, its new ports" "x 'grep -qE \"core 127.0.0.1:16768 .* relay 127.0.0.5:2[2-7][0-9]{3}\" /tmp/second.log'"
hold third 7201
check "two matches share a relay host" "[ \$(x 'pgrep -fc \"rinkside-relay --host\"') -le \$(nproc) ] && x 'pgrep -f \"rinkside-relay --host\" > /dev/null'"
play second 40
check "the first match played through it all" "played first"
check "its players kept their game" "in_match first"
check "and were told of the update" "x 'grep -q \"told of the update\" /tmp/first.log'"
x 'touch /tmp/first.end'
check "slot a exits once its match is over" "until_ 40 'x \"! systemctl is-active -q nhl-blaze@a\"'"

echo "== rollback"
x 'nhl-blaze-deploy --rollback' > "$work/rollback.log" 2>&1
check "nhl-blaze-deploy --rollback" "[ $? -eq 0 ] && x '[ \$(cat /opt/nhl/slots/active) = 16767 ]'"
hold fourth 7301
check "a match on the version of before" "x 'grep -q \"core 127.0.0.1:16767 \" /tmp/fourth.log'"
check "the match on slot b played through the rollback" "played second && in_match second && in_match third"
x 'touch /tmp/second.end /tmp/third.end /tmp/fourth.end'
check "slot b exits once its matches are over" "until_ 40 'x \"! systemctl is-active -q nhl-blaze@b\"'"
check "no relay left without a Blaze" "until_ 10 '[ \$(x \"pgrep -c rinkside-relay\") -le 1 ]'"
check "no crash in any service" "! x 'journalctl --no-pager | grep -E \"panicked|core-dump|Failed with result\"'"
echo; [ $fails = 0 ] && echo "all passed" || echo "$fails failed"
exit $((fails > 0))
