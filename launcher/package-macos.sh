#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
game=${1:?Game bundle}
programs=${2:?Directory containing the native programs}
export CARGO_TARGET_DIR="${CARGO_TARGET_DIR:-$PWD/target}"
[[ $(uname -sm) == 'Darwin arm64' ]] || exit 1
codesign --verify --deep --strict "$game"
version=$(plutil -extract CFBundleShortVersionString raw "$game/Contents/Info.plist")
grep -Fxq "version = \"$version\"" macos/payload/manifest.toml || { echo "Game version mismatch" >&2; exit 1; }
grep -Fxq "let rinkSideRelease = \"$version\"" macos/Online.swift || { echo "Game ticket version mismatch" >&2; exit 1; }
lipo "$game/Contents/MacOS/nhllegacy" -verify_arch arm64
# The normal local build and manual release packaging both pass through here.
# Only rebuild from the matching Ninja tree. Never pick up an old helper from out/.
mode=${RINKSIDE_METAL4:-auto}
helper=${RINKSIDE_METAL4_APP:-}
case "$mode" in
    0) helper="" ;;
    auto|1) ;;
    *) echo "RINKSIDE_METAL4 must be auto, 1 or 0." >&2; exit 1 ;;
esac
if [[ "$mode" != 0 && -z "$helper" ]]; then
    if [[ ! "$game" -ef ../out/macos/RinkSide.app ]]; then
        echo "Standalone game bundle. Supply RINKSIDE_METAL4_APP to include Metal 4." >&2
    else
        sdk=$(xcrun --sdk macosx --show-sdk-version)
        if (( ${sdk%%.*} >= 26 )); then
            echo "Building Native Metal 4 Direct with macOS SDK $sdk" >&2
            python3 ../tools/build/macos/metal4.py >&2
            helper="$PWD/../out/metal4/RinkSide Metal 4.app"
        else
            echo "Metal 4 requires macOS SDK 26 or newer. Found $sdk." >&2
        fi
    fi
    if [[ "$mode" == 1 && -z "$helper" ]]; then
        echo "Metal 4 was required but could not be included." >&2
        exit 1
    fi
fi
mkdir -p "$CARGO_TARGET_DIR/mac"
stage=$(mktemp -d "$CARGO_TARGET_DIR/mac/stage.XXXXXXXX")
app="$stage/RinkSide Launcher.app"
bin="$app/Contents/MacOS"
mkdir -p "$bin" "$app/Contents/Resources" "$app/Contents/Helpers"
cp macos/Launcher-Info.plist "$app/Contents/Info.plist"
cp "$game/Contents/Resources/RinkSide.icns" "$app/Contents/Resources/"
ditto "$game" "$app/Contents/Helpers/RinkSide.app"
if [[ -n "$helper" ]]; then
    codesign --verify --deep --strict "$helper"
    [[ $(plutil -extract CFBundleShortVersionString raw "$helper/Contents/Info.plist") == "$version" ]]
    [[ $(plutil -extract LSMinimumSystemVersion raw "$helper/Contents/Info.plist") == 26.0 ]]
    cmp "$game/Contents/MacOS/nhllegacy" "$helper/Contents/MacOS/nhllegacy"
    ditto "$helper" "$app/Contents/Helpers/RinkSide Metal 4.app"
    echo "Bundled Native Metal and Native Metal 4 Direct." >&2
else
    echo "Bundled Native Metal only." >&2
fi
ditto macos/payload "$app/Contents/Resources/payload"
if [[ -n ${RINKSIDE_SPARKLE_DIR:-} ]]; then
    mkdir -p "$app/Contents/Frameworks"
    ditto "$RINKSIDE_SPARKLE_DIR/Sparkle.framework" "$app/Contents/Frameworks/Sparkle.framework"
    cp "$RINKSIDE_SPARKLE_DIR/LICENSE" "$app/Contents/Resources/Sparkle-LICENSE"
    otool -L "$programs/rinkside" | grep -F '@rpath/Sparkle.framework/' >/dev/null
    python3 ../tools/release/macos/configure_updates.py "$app"
elif otool -L "$programs/rinkside" | grep -F '@rpath/Sparkle.framework/' >/dev/null; then
    echo 'Missing Sparkle configuration for update-enabled launcher' >&2
    exit 1
fi
for name in nhl-legacy-builder rinkside; do
    cp "$programs/$name" "$bin/"
    lipo "$bin/$name" -verify_arch arm64
    codesign --force --sign - "$bin/$name"
done
codesign --force --sign - "$app"
codesign --verify --deep --strict "$app"
echo "$app"
