#!/bin/bash
# Assemble a local application. Do not distribute the recompiled title or converter libraries.
set -euo pipefail
cd "$(dirname "$0")/../../.."
build=out/macos
app="$build/RinkSide.app"
stage=$(mktemp -d "$build/bundle.XXXXXXXX")
trap 'rm -rf "$stage"' EXIT
contents="$stage/RinkSide.app/Contents"
bin="$contents/MacOS"
icons="$stage/RinkSide.iconset"
mkdir -p "$bin" "$contents/Resources" "$icons"
cp launcher/macos/Info.plist "$contents/"
# A local standalone build can share the launcher's installed content.
# Never copy a user's game or mod files into the bundle.
if [[ -n "${RINKSIDE_LOCAL_GAME:-}" ]]; then
    game=$(cd "$RINKSIDE_LOCAL_GAME" && pwd)
    test -f "$game/default.xex" && test -f "$game/_compiled/db/nhlng.db" || {
        echo "RINKSIDE_LOCAL_GAME must point to a complete game folder" >&2
        exit 1
    }
    plutil -insert RinkSideLocalGame -string "$game" "$contents/Info.plist"
fi
cp offline/presentation/referee.wav "$contents/Resources/"
# Optional local test build with a warm referee animation cache.
if [[ -n "${NHL_OFFICIALS_STRIDES:-}" ]]; then
    mkdir -p "$contents/Resources/officials"
    cp "$NHL_OFFICIALS_STRIDES"/official-{forward,backward}-v1.bin "$contents/Resources/officials/"
fi
# Reuse the same numbered resources as the PC client.
art=shared/assets/branding
mkdir -p "$contents/Resources/branding"
while read -r id path; do
    cp "$art/$path" "$contents/Resources/branding/$id"
done < <(awk '/RCDATA .*\.(png|bc3|ttf)"/ {gsub(/"@RINKSIDE_BRANDING@\/|"/, "", $3); print $1, $3}' "$art/branding.rc.in")
while read -r id path; do
    cp "shared/assets/modern-teams/$path" "$contents/Resources/branding/$id"
done < <(awk '/RCDATA .*\.png"/ {gsub(/"@RINKSIDE_MODERN_LOGOS@\/|"/, "", $3); print $1, $3}' shared/assets/modern-teams/logos.rc.in)
for size in 16 32 128 256 512; do
    sips -z "$size" "$size" launcher/app/icons/icon.png --out "$icons/icon_${size}x${size}.png" >/dev/null
    if ((size < 512)); then
        sips -z "$((size*2))" "$((size*2))" launcher/app/icons/icon.png \
            --out "$icons/icon_${size}x${size}@2x.png" >/dev/null
    fi
done
iconutil -c icns "$icons" -o "$contents/Resources/RinkSide.icns"
xcrun swiftc -O -target arm64-apple-macos15.0 launcher/macos/*.swift -o "$bin/RinkSide"
# ReXGlue discovers its driver modules beside the running executable.
cp "$build/nhllegacy" "$build"/librex*.dylib "$build/libSDL3.0.dylib" \
   "$METAL_TOOLS/lib/libdxilconv.dylib" "$METAL_TOOLS/converter/lib/libmetalirconverter.dylib" "$bin/"
# Reject a stale SDL build that silently skipped the optional USB driver.
otool -L "$bin/libSDL3.0.dylib" | grep -F '@rpath/libusb-1.0.0.dylib' >/dev/null || {
    echo "Rebuild SDL with tools/build/macos/build.sh for wired Xbox support." >&2
    exit 1
}
cp "$build/libusb/libusb-1.0.0.dylib" "$bin/"
cp "$build/libusb/COPYING" "$contents/Resources/libusb-COPYING"
for binary in "$bin"/nhllegacy "$bin"/*.dylib; do
    lipo "$binary" -verify_arch arm64
    # Remove build-machine search paths, even from modules loaded via dlopen.
    case "${binary##*/}" in
        libusb*|libdxilconv*|libmetalirconverter*) continue ;;
    esac
    changes=()
    local_path=false
    while IFS= read -r path; do
        if [[ "$path" == @executable_path ]]; then
            local_path=true
        else
            changes+=(-delete_rpath "$path")
        fi
    done < <(otool -arch arm64 -l "$binary" | awk '/cmd LC_RPATH/{getline; getline; sub(/^ *path /,""); sub(/ \(offset [0-9]+\)$/,""); print}')
    if [[ $local_path == false ]]; then
        changes+=(-add_rpath @executable_path)
    fi
    if ((${#changes[@]})); then
        install_name_tool "${changes[@]}" "$binary"
    fi
    codesign --force --sign - "$binary"
done
codesign --force --sign - "$stage/RinkSide.app"
codesign --verify --deep --strict "$stage/RinkSide.app"
if [[ -e "$app" ]]; then mv "$app" "$stage/previous.app"; fi
mv "$stage/RinkSide.app" "$app"
printf 'Built %s/%s\n' "$PWD" "$app"
