#!/bin/bash
# Assemble an unsigned iOS application bundle. Do not distribute the recompiled
# title or converter headers. Installing on a device needs an Apple Developer
# identity and provisioning profile (M4).
set -euo pipefail
cd "$(dirname "$0")/../../.."
build=out/ios-arm64
app="$build/RinkSide.app"
stage=$(mktemp -d "$build/bundle.XXXXXXXX")
trap 'rm -rf "$stage"' EXIT
contents="$stage/RinkSide.app"
mkdir -p "$contents"
cp launcher/ios/Info.plist "$contents/"
# The SDK/Xcode keys Xcode would stamp into the bundle; App Store validation
# requires DTPlatformName (static in Info.plist) and reads the rest.
sdk_version=$(xcrun --sdk iphoneos --show-sdk-version)
xcode_version=$(xcodebuild -version | awk 'NR==1 {print $2}')
xcode_build=$(printf '%s' "$xcode_version" | awk -F. '{printf "%d%d0", $1, $2}')
set_plist() {
    plutil -replace "$1" -string "$2" "$contents/Info.plist" 2>/dev/null ||
        plutil -insert "$1" -string "$2" "$contents/Info.plist"
}
set_plist DTSDKName "iphoneos$sdk_version"
set_plist DTPlatformVersion "$sdk_version"
set_plist DTXcode "$xcode_build"
cp launcher/ios/PrivacyInfo.xcprivacy "$contents/PrivacyInfo.xcprivacy"
cp "$build/nhllegacy" "$contents/nhllegacy"
# The installer manifest (pins default.xex and names the port exe); the app
# shell passes this folder to the static library.
mkdir -p "$contents/payload"
cp launcher/macos/payload/manifest.toml "$contents/payload/manifest.toml"
lipo "$build/nhllegacy" -verify_arch arm64
# Precompiled metallib store (rinkside_shader_precompile): the iOS runtime has
# no shader converter, so it opens this read-only from the bundle.
test -f out/metal-store/metal/454109EC/identity.manifest ||
    { echo "Missing the precompiled shader store (out/metal-store)" >&2; exit 1; }
mkdir -p "$contents/metal"
cp -R out/metal-store/metal/. "$contents/metal/"
# Optional local test build with a warm referee animation cache.
if [[ -n "${NHL_OFFICIALS_STRIDES:-}" ]]; then
    mkdir -p "$contents/officials"
    cp "$NHL_OFFICIALS_STRIDES"/official-{forward,backward}-v1.bin "$contents/officials/"
fi
# Reuse the same numbered resources as the PC client. NSBundle.mainBundle
# resolves them from the bundle root of a flat iOS app.
art=shared/assets/branding
mkdir -p "$contents/branding"
while read -r id path; do
    cp "$art/$path" "$contents/branding/$id"
done < <(awk '/RCDATA .*\.(png|bc3|ttf)"/ {gsub(/"@RINKSIDE_BRANDING@\/|"/, "", $3); print $1, $3}' "$art/branding.rc.in")
while read -r id path; do
    cp "shared/assets/modern-teams/$path" "$contents/branding/$id"
done < <(awk '/RCDATA .*\.png"/ {gsub(/"@RINKSIDE_MODERN_LOGOS@\/|"/, "", $3); print $1, $3}' shared/assets/modern-teams/logos.rc.in)
# App icon: the asset catalog carries the single 1024 px icon; actool writes
# Assets.car and the icon PNGs into the bundle (CFBundleIconName=AppIcon).
xcrun actool --compile "$contents" --platform iphoneos --minimum-deployment-target 18.0 \
    --target-device iphone --target-device ipad --app-icon AppIcon \
    --output-partial-info-plist "$stage/assetcatalog_generated_info.plist" \
    launcher/ios/Assets.xcassets
# actool writes CFBundleIcons / CFBundleIcons~ipad (CFBundlePrimaryIcon ->
# CFBundleIconFiles + CFBundleIconName) into the partial plist; App Store
# validation (90022/90713) needs them in the bundle Info.plist.
python3 - "$contents/Info.plist" "$stage/assetcatalog_generated_info.plist" <<'PY'
import plistlib, sys
info_path, partial_path = sys.argv[1], sys.argv[2]
with open(info_path, "rb") as f:
    info = plistlib.load(f)
with open(partial_path, "rb") as f:
    partial = plistlib.load(f)
for key, value in partial.items():
    info[key] = value
with open(info_path, "wb") as f:
    plistlib.dump(info, f)
PY
# Ad-hoc signature only: it makes the bundle structurally valid on the build
# machine, not installable on a device. tools/build/ios/sign.sh re-signs the
# bundle with a distribution identity and provisioning profile (M4).
codesign --force --sign - --entitlements launcher/ios/RinkSide.entitlements "$contents"
codesign --verify --strict "$contents"
if [[ -e "$app" ]]; then mv "$app" "$stage/previous.app"; fi
mv "$stage/RinkSide.app" "$app"
printf 'Built %s/%s\n' "$PWD" "$app"
