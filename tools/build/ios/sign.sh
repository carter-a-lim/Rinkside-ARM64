#!/bin/bash
# Sign the assembled RinkSide.app for distribution and package RinkSide.ipa.
# Needs a distribution identity in the keychain (RINKSIDE_IOS_SIGN_IDENTITY, or
# the first "Apple Distribution" / legacy "iPhone Distribution" identity) and a provisioning profile
# (RINKSIDE_IOS_PROVISIONING_PROFILE). The unsigned bundle comes from
# package.sh (out/ios-arm64/RinkSide.app).
set -euo pipefail
cd "$(dirname "$0")/../../.."
app="${RINKSIDE_IOS_APP:-out/ios-arm64/RinkSide.app}"
ipa="${RINKSIDE_IOS_IPA:-out/ios-arm64/RinkSide.ipa}"
profile="${RINKSIDE_IOS_PROVISIONING_PROFILE:-}"
identity="${RINKSIDE_IOS_SIGN_IDENTITY:-}"
bundle_id=org.rinkside.ios
if [[ ! -d "$app" ]]; then
    echo "Missing $app (run package.sh first)" >&2
    exit 1
fi
if [[ -z "$identity" ]]; then
    identity=$(security find-identity -v -p codesigning | awk '/"(Apple|iPhone) Distribution/ {print $2; exit}')
fi
if [[ -z "$identity" ]]; then
    echo "No Apple or iPhone Distribution signing identity in the keychain" >&2
    exit 1
fi
if [[ -z "$profile" || ! -f "$profile" ]]; then
    echo "RINKSIDE_IOS_PROVISIONING_PROFILE is not a file" >&2
    exit 1
fi
profile_plist=$(mktemp)
trap 'rm -f "$profile_plist"' EXIT
security cms -D -i "$profile" > "$profile_plist"
app_id=$(plutil -extract Entitlements.application-identifier raw -o - "$profile_plist" 2>/dev/null || true)
profile_name=$(plutil -extract Name raw -o - "$profile_plist" 2>/dev/null || true)
profile_uuid=$(plutil -extract UUID raw -o - "$profile_plist" 2>/dev/null || true)
echo "Provisioning profile: $profile_name ($profile_uuid) application-identifier: $app_id"
case "$app_id" in
    *."$bundle_id") ;;
    *)
        echo "Provisioning profile does not match $bundle_id" >&2
        exit 1
        ;;
esac
if [[ -n "${RINKSIDE_IOS_BUILD_NUMBER:-}" ]]; then
    plutil -replace CFBundleVersion -string "$RINKSIDE_IOS_BUILD_NUMBER" "$app/Info.plist"
fi
if [[ -n "${RINKSIDE_IOS_VERSION:-}" ]]; then
    plutil -replace CFBundleShortVersionString -string "$RINKSIDE_IOS_VERSION" "$app/Info.plist"
fi
cp "$profile" "$app/embedded.mobileprovision"
codesign --force --sign "$identity" --timestamp --options runtime \
    --entitlements launcher/ios/RinkSide.entitlements "$app"
codesign --verify --strict --verbose=2 "$app"
codesign -d --entitlements :- "$app" 2>/dev/null || true
ipa_abs="$PWD/$ipa"
stage=$(mktemp -d "out/ios-arm64/ipa.XXXXXXXX")
trap 'rm -rf "$profile_plist" "$stage"' EXIT
mkdir -p "$stage/Payload"
cp -R "$app" "$stage/Payload/RinkSide.app"
rm -f "$ipa_abs"
(cd "$stage" && zip -qry "$ipa_abs" Payload)
shasum -a 256 "$ipa_abs"
ls -la "$ipa_abs"
