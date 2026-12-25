#!/usr/bin/env bash
# The Rust servers as deploy packages (documentation/servers/rust-switch.md), built for the Linux
# this runs on. Run it on (or in a container of) the oldest system you deploy to: a build on
# rust:1 (Debian 13) needs glibc 2.34 or newer (Ubuntu 22.04+, Debian 12+). From the repo, in Docker:
#   docker run --rm -v "${PWD}:/work/repo" -w /work/repo rust:1 bash tools/deploy/build_rust_package.sh
# Makes, in out/rust-package/:
#   nhl-server-rust.tar.gz  a Blaze slot package for nhl-blaze-deploy (blaze_deploy.sh), laid out as the
#                           C# one: nhl-server/blazeserver-<rid>/blazeserver (rinkside-blaze), the
#                           rinkside-relay it starts for relayed games, and hut/ (its card tables and yml)
#   rinkside-match.tar.gz   rinkside-match (nhl-match, nhl-tunnel) and rinkside-bot (nhl-bot, nhl-issues), with
#                           nhlng-roster-meta.xml (custom rosters)
# Packed here, on Linux, so rinkside-relay keeps its exec bit (blaze_deploy.sh sets only blazeserver's).
set -euo pipefail
repo="$(cd "$(dirname "$0")/../.." && pwd)"
case "$(uname -m)" in aarch64|arm64) rid=linux-arm64 ;; *) rid=linux-x64 ;; esac
# Not the Windows build's target folder: a Linux build there would make the next Windows one start over.
export CARGO_TARGET_DIR="${CARGO_TARGET_DIR:-$repo/online/rust/target/linux}"
(cd "$repo/online/rust" && cargo build --release --locked -p rinkside-blaze -p rinkside-relay -p rinkside-match)
bin="$CARGO_TARGET_DIR/release"
out="$repo/out/rust-package"
rm -rf "$out"
blaze="$out/nhl-server/blazeserver-$rid"
mkdir -p "$blaze/hut/Static" "$out/rinkside-match"
install -m 755 "$bin/rinkside-blaze" "$blaze/blazeserver"
install -m 755 "$bin/rinkside-relay" "$blaze/rinkside-relay"
install -m 644 "$repo"/online/zamboni/ZamboniUltimateTeam/Static/*.sql "$blaze/hut/Static/"
install -m 644 "$repo"/online/zamboni/ZamboniUltimateTeam/*.yml "$blaze/hut/"
install -m 755 "$bin/rinkside-match" "$bin/rinkside-bot" "$out/rinkside-match/"
# GM Connected custom rosters read roster saves with these table descriptions (found beside the binary)
install -m 644 "$repo/tools/content/data/nhlng-roster-meta.xml" "$out/rinkside-match/"
tar -czf "$out/nhl-server-rust.tar.gz" -C "$out" nhl-server
tar -czf "$out/rinkside-match.tar.gz" -C "$out" rinkside-match
# A weak GLIBC_2.39 (std's pidfd spawning) is optional: it falls back on older glibc.
echo "$rid; glibc versions rinkside-blaze names: $(objdump -T "$bin/rinkside-blaze" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -2 | tr '\n' ' ')"
ls -l "$out"/*.tar.gz
