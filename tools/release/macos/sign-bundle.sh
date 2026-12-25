#!/bin/bash
# Use the same inside-out signing order for free ad-hoc releases (identity -), the
# offline rehearsal and Developer ID.
set -euo pipefail
app=${1:?Launcher bundle}
identity=${2:?Signing identity}
options=(--options runtime --timestamp)
if [[ "$identity" == - ]]; then
    # No hardened runtime: its library validation needs a Team ID, which an ad-hoc
    # signature lacks, so the launcher and game could not load their own libraries.
    options=(--timestamp=none)
fi
sign() { codesign --force "${options[@]}" --sign "$identity" "$1"; }
shopt -s nullglob
game="$app/Contents/Helpers/RinkSide.app"
for binary in "$game/Contents/MacOS/"*.dylib; do sign "$binary"; done
codesign --force "${options[@]}" --entitlements "$(dirname "$0")/audio-input.plist" \
    --sign "$identity" "$game/Contents/MacOS/nhllegacy"
sign "$game"
sign "$app/Contents/MacOS/nhl-legacy-builder"
framework="$app/Contents/Frameworks/Sparkle.framework"
for helper in "$framework/Versions/Current/"{XPCServices/*.xpc,Autoupdate,Updater.app}; do sign "$helper"; done
sign "$framework"
sign "$app"
codesign --verify --deep --strict "$app"
