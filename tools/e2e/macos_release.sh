#!/bin/bash
# Exercise tag stamping, wrong keys, modified archives/feeds, broken nesting
# and accidental live URLs without executing either app or publishing files.
set -euo pipefail
cd "$(dirname "$0")/../.."
programs=$(cd "${1:?Native programs directory}" && pwd)
sign="${RINKSIDE_SPARKLE_DIR:?Prepare Sparkle first}/bin/sign_update"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/launcher" "$work/tools/release"
cp -R launcher/macos launcher/package-macos.sh "$work/launcher/"
cp -R tools/release/macos "$work/tools/release/"
cd "$work"
export MAC_UPDATE_FIXTURE=1 CARGO_TARGET_DIR="$work/target"
export GITHUB_EVENT_NAME=push GITHUB_REF=refs/tags/v0.99.1 GITHUB_OUTPUT="$work/outputs"
export GITHUB_RUN_NUMBER=123 GITHUB_RUN_ATTEMPT=1
if GITHUB_REF=refs/tags/vbad python3 tools/release/macos/version.py 2>/dev/null; then exit 1; fi
GITHUB_EVENT_NAME=workflow_dispatch GITHUB_REF=refs/heads/master INPUT_VERSION=0.99.0 python3 tools/release/macos/version.py
GITHUB_EVENT_NAME=release python3 tools/release/macos/version.py
grep -Fxq version=0.99.1 "$GITHUB_OUTPUT"
key=$(openssl rand -base64 32)
MAC_UPDATE_PUBLIC_KEY=$(printf '%s\n' "$key" | xcrun swift tools/release/macos/key.swift)
export MAC_UPDATE_PUBLIC_KEY
game="$work/RinkSide.app"
if [[ $# == 2 ]]; then
    ditto "$2" "$game"
else
    mkdir -p "$game/Contents/"{MacOS,Resources}
    printf 'int main(void) { return 77; }\n' | xcrun clang -arch arm64 -x c - -o "$game/Contents/MacOS/RinkSide"
    cp "$game/Contents/MacOS/"{RinkSide,nhllegacy}
    touch "$game/Contents/Resources/RinkSide.icns"
fi
cp launcher/macos/Info.plist "$game/Contents/"
codesign --force --sign - "$game"
unset RINKSIDE_METAL4 RINKSIDE_METAL4_APP
if [[ $# == 1 ]]; then
    # Exercise both deployment targets without requiring a Metal 4 host.
    export RINKSIDE_METAL4_APP="$work/RinkSide Metal 4.app"
    ditto "$game" "$RINKSIDE_METAL4_APP"
    plist="$RINKSIDE_METAL4_APP/Contents/Info.plist"
    plutil -replace LSMinimumSystemVersion -string 26.0 "$plist"
    codesign --force --sign - "$RINKSIDE_METAL4_APP"
fi
app=$(bash launcher/package-macos.sh "$game" "$programs")
bash tools/release/macos/sign-bundle.sh "$app" -
# Free releases ship with this signature. Run the signed installer, and check that no
# part has the hardened runtime: it would stop the launcher and game loading their libraries.
"$app/Contents/MacOS/nhl-legacy-builder" --help >/dev/null
for part in "$app" "$app/Contents/Helpers/RinkSide.app" "$app/Contents/Frameworks/Sparkle.framework"; do
    description=$(codesign -dv "$part" 2>&1)
    grep -q 'Signature=adhoc' <<< "$description"
    if grep -q 'flags=.*runtime' <<< "$description"; then exit 1; fi
done
info="$app/Contents/Info.plist"
[[ $(plutil -extract SUFeedURL raw "$info") == https://updates.invalid/rinkside-macos.xml ]] || exit 1
[[ $(plutil -extract CFBundleIdentifier raw "$info") == org.rinkside.launcher.fixture ]] || exit 1
if MAC_UPDATE_PRIVATE_KEY=$(openssl rand -base64 32) python3 tools/release/macos/archive.py "$app" bad 2>error; then exit 1; fi
grep -q 'does not match' error
MAC_UPDATE_PRIVATE_KEY="$key" python3 tools/release/macos/archive.py "$app" output
cd output
zip=RinkSide-0.99.1-macos-arm64.zip
feed=rinkside-macos.xml
signature=$(python3 - "$zip" "$feed" <<'PY'
import os, sys, xml.etree.ElementTree as ET
archive, feed = sys.argv[1:]
channel = ET.parse(feed).find('channel')
item = channel.find('item')
ns = '{http://www.andymatuschak.org/xml-namespaces/sparkle}'
assert channel.findtext(ns+'bundleIdentifier') == 'org.rinkside.launcher.fixture'
assert item.findtext(ns+'minimumSystemVersion') == '15.0'
assert item.findtext(ns+'version') == '123001'
assert item.findtext(ns+'shortVersionString') == '0.99.1'
e = item.find('enclosure')
assert e.get('url') == 'https://updates.invalid/download/v0.99.1/' + archive
assert int(e.get('length')) == os.stat(archive).st_size
print(e.attrib[ns+'edSignature'])
PY
)
ditto -x -k "$zip" restored
codesign --verify --deep --strict "restored/RinkSide Launcher.app"
cmp "$info" "restored/RinkSide Launcher.app/Contents/Info.plist"
helpers="restored/RinkSide Launcher.app/Contents/Helpers"
[[ $(plutil -extract LSMinimumSystemVersion raw "$helpers/RinkSide.app/Contents/Info.plist") == 15.0 ]]
if [[ $# == 1 ]]; then
    cmp "$plist" "$helpers/RinkSide Metal 4.app/Contents/Info.plist"
else
    [[ ! -e "$helpers/RinkSide Metal 4.app" ]]
fi
verify() { printf '%s\n' "$key" | "$sign" --ed-key-file - --verify "$@"; }
verify "$zip" "$signature"
verify "$feed"
printf x >> "$zip"
sed -i '' 's/updates.invalid/changed.invalid/' "$feed"
if verify "$zip" "$signature" >/dev/null 2>&1 || verify "$feed" >/dev/null 2>&1; then exit 1; fi
echo 'Offline update rehearsal passed. Wrong key, modified ZIP and modified feed rejected.'
