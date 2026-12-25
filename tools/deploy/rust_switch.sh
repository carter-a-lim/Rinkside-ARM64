#!/usr/bin/env bash
# Switches a production server's services between the Python/C# servers and their Rust ports, one at a
# time (documentation/servers/rust-switch.md). Installed as /opt/nhl/rust/nhl-rust beside the Rust files
# (tools/deploy/build_rust_package.sh: nhl-server-rust.tar.gz, blaze/, rinkside-match, rinkside-bot).
# As root:
#   nhl-rust status                     what each service runs now
#   nhl-rust check                      the Rust Blaze reads each slot's config (--check-config; nothing starts)
#   nhl-rust on blaze | off blaze       nhl-blaze-deploy of nhl-server-rust.tar.gz | nhl-blaze-deploy --rollback
#   nhl-rust on|off match|bot|issues    a systemd drop-in running rinkside-match / rinkside-bot with the unit's
#                                       own arguments, then a restart (none ends a match); back to Python by
#                                       itself when the Rust one does not stay up
#   nhl-rust on|off tunnel --now        the same for nhl-tunnel: its restart drops matches in progress
# setup.sh rewrites the unit files but leaves the drop-ins; after a setup.sh run that changed a unit's
# arguments, `nhl-rust on <service>` again takes the new ones.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="${NHL_ROOT:-/opt/nhl}"
systemd="${NHL_SYSTEMD_DIR:-/etc/systemd/system}"   # tests run it on other folders
[ "$(id -u)" -eq 0 ] || { echo "run as root"; exit 1; }

unit() {
  case "$1" in
    match) echo nhl-match ;;
    bot) echo nhl-bot ;;
    issues) echo nhl-issues ;;   # rinkside-bot --issues-only
    tunnel) echo nhl-tunnel ;;
    *) echo "unknown service: $1 (blaze, match, bot, issues, tunnel)" >&2; exit 2 ;;
  esac
}
dropin() { echo "$systemd/$(unit "$1").service.d/rust.conf"; }
restart() {  # <unit>: restarted, and up 3 s later
  systemctl daemon-reload
  systemctl restart "$1"
  sleep 3
  systemctl is-active --quiet "$1"
}
tunnel_guard() {
  if [ "$1" = tunnel ] && [ "${2:-}" != --now ]; then
    echo "nhl-tunnel carries the matches in progress: run it with --now when none is"
    exit 1
  fi
}

cmd="${1:-}"
svc="${2:-}"
case "$cmd" in
  status)
    for s in match bot issues tunnel; do
      if [ -f "$(dropin "$s")" ]; then impl=rust; else impl=python; fi
      echo "$(unit "$s"): $impl, $(systemctl is-active "$(unit "$s")" || true)"
    done
    for slot in a b; do
      impl=csharp
      [ -f "$root/slots/$slot/build/rinkside-relay" ] && impl=rust
      echo "nhl-blaze@$slot: $impl, $(systemctl is-active "nhl-blaze@$slot" || true)"
    done
    echo "new sign-ins go to port $(cat "$root/slots/active" 2>/dev/null) (16767 = slot a, 16768 = slot b)"
    ;;
  check)
    ok=1
    for slot in a b; do
      echo "--- slot $slot"
      (cd "$root/slots/$slot" && runuser -u nhl -- "$here/blaze/blazeserver" --check-config) || ok=""
    done
    [ -n "$ok" ]
    ;;
  on)
    if [ "$svc" = blaze ]; then exec nhl-blaze-deploy "$here/nhl-server-rust.tar.gz"; fi
    u="$(unit "$svc")"
    f="$(dropin "$svc")"
    tunnel_guard "$svc" "${3:-}"
    case "$svc" in
      bot|issues) py=discordbot.py; rs=rinkside-bot ;;
      *) py=matchserver.py; rs=rinkside-match ;;
    esac
    [ -x "$here/$rs" ] || { echo "no $here/$rs: copy it there first"; exit 1; }
    unitfile="$(systemctl cat "$u" || true)"
    line="$(printf '%s\n' "$unitfile" | sed -n "s|^ExecStart=/usr/bin/python3 $root/match/$py |ExecStart=$here/$rs |p")"
    line="${line%%$'\n'*}"
    [ -n "$line" ] || { echo "$u: no ExecStart running $py to take the arguments from"; exit 1; }
    # The Discord webhook (documentation/servers/discord-webhook.md): Rust only, so not in the unit's own
    # arguments (matchserver.py would refuse the flag); on when its URL file is there.
    if [ "$svc" = match ] && [ -f "$root/discord-webhook.url" ]; then
      line="$line --discord-webhook-file $root/discord-webhook.url"
    fi
    # Chat lines on a webhook of their own when its URL file is there.
    if [ "$svc" = match ] && [ -f "$root/discord-chat-webhook.url" ]; then
      line="$line --discord-chat-webhook-file $root/discord-chat-webhook.url"
    fi
    mkdir -p "$(dirname "$f")"
    {
      echo "[Service]"
      echo "ExecStart="
      echo "$line"
      if [ "$svc" = match ]; then echo "Environment=RINKSIDE_WEB_ROOT=$root/match/web"; fi
    } > "$f"
    if restart "$u"; then
      echo "$u: on $rs"
    else
      echo "$u did not stay up on $rs: back to $py"
      journalctl -u "$u" -n 20 --no-pager || true
      rm -f "$f"
      restart "$u" || true
      exit 1
    fi
    ;;
  off)
    if [ "$svc" = blaze ]; then exec nhl-blaze-deploy --rollback; fi
    u="$(unit "$svc")"
    f="$(dropin "$svc")"
    [ -f "$f" ] || { echo "$u: already on Python"; exit 0; }
    tunnel_guard "$svc" "${3:-}"
    rm -f "$f"
    restart "$u" && echo "$u: back on Python" || { echo "$u did not stay up"; exit 1; }
    ;;
  *)
    awk 'NR > 1 && /^#/ { print; next } NR > 1 { exit }' "$0"
    exit 1
    ;;
esac
