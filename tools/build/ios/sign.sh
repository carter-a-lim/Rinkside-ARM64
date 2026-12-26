#!/bin/bash
# Sign the assembled RinkSide.app for distribution and package RinkSide.ipa.
# Needs a distribution identity in the keychain (RINKSIDE_IOS_SIGN_IDENTITY, or
# the first "Apple Distribution" / legacy "iPhone Distribution" identity) and a
# provisioning profile (RINKSIDE_IOS_PROVISIONING_PROFILE). The unsigned bundle
# comes from package.sh (out/ios-arm64/RinkSide.app).
set -euo pipefail
orig_pwd="$PWD"
cd "$(dirname "$0")/../../.."
app="${RINKSIDE_IOS_APP:-out/ios-arm64/RinkSide.app}"
ipa="${RINKSIDE_IOS_IPA:-out/ios-arm64/RinkSide.ipa}"
profile="${RINKSIDE_IOS_PROVISIONING_PROFILE:-}"
if [[ -n "$profile" && "$profile" != /* && "$profile" != [A-Za-z]:* ]]; then
    profile="$orig_pwd/$profile"
fi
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
entitlements=$(mktemp)
trap 'rm -f "$profile_plist" "$entitlements"' EXIT
security cms -D -i "$profile" > "$profile_plist"
eval "$(python3 - "$profile_plist" <<'PY'
import plistlib, shlex, sys
p = plistlib.load(open(sys.argv[1], "rb"))
e = p.get("Entitlements", {})
vals = {
    "profile_name": p.get("Name", ""),
    "profile_uuid": p.get("UUID", ""),
    "app_id": e.get("application-identifier", ""),
    "team_id": e.get("com.apple.developer.team-identifier", ""),
    "profile_memory": "true" if e.get("com.apple.developer.kernel.increased-memory-limit") is True else "false",
    "profile_get_task_allow": "true" if e.get("get-task-allow") is True else "false",
    "profile_has_devices": "true" if p.get("ProvisionedDevices") else "false",
}
for k, v in vals.items():
    print(f"{k}={shlex.quote(str(v))}")
PY
)"
echo "Provisioning profile: $profile_name ($profile_uuid) application-identifier: $app_id team: $team_id"
case "$app_id" in
    *."$bundle_id") ;;
    *)
        echo "Provisioning profile does not match $bundle_id" >&2
        exit 1
        ;;
esac
if [[ -z "$team_id" ]]; then
    team_id="${app_id%%.*}"
fi
if [[ "$app_id" != "$team_id.$bundle_id" ]]; then
    echo "Provisioning profile application-identifier $app_id does not match team $team_id and $bundle_id" >&2
    exit 1
fi
if [[ "$profile_memory" != "true" ]]; then
    echo "Provisioning profile does not grant com.apple.developer.kernel.increased-memory-limit" >&2
    exit 1
fi
if [[ "$profile_get_task_allow" == "true" || "$profile_has_devices" == "true" ]]; then
    echo "Provisioning profile is not an App Store distribution profile (get-task-allow=$profile_get_task_allow devices=$profile_has_devices)" >&2
    exit 1
fi
if [[ -n "${RINKSIDE_IOS_BUILD_NUMBER:-}" ]]; then
    plutil -replace CFBundleVersion -string "$RINKSIDE_IOS_BUILD_NUMBER" "$app/Info.plist"
fi
if [[ -n "${RINKSIDE_IOS_VERSION:-}" ]]; then
    plutil -replace CFBundleShortVersionString -string "$RINKSIDE_IOS_VERSION" "$app/Info.plist"
fi
# The signed entitlements carry the app's own entitlements plus the profile's
# application-identifier and team identifier (App Store validation 90075).
cp launcher/ios/RinkSide.entitlements "$entitlements"
python3 - "$entitlements" "$app_id" "$team_id" <<'PY'
import plistlib, sys
path, app_id, team_id = sys.argv[1], sys.argv[2], sys.argv[3]
with open(path, "rb") as f:
    ent = plistlib.load(f)
ent["application-identifier"] = app_id
ent["com.apple.developer.team-identifier"] = team_id
with open(path, "wb") as f:
    plistlib.dump(ent, f)
PY
cp "$profile" "$app/embedded.mobileprovision"
codesign --force --sign "$identity" --timestamp --options runtime \
    --entitlements "$entitlements" "$app"
codesign --verify --strict --verbose=2 "$app"
signed_entitlements=$(codesign -d --entitlements :- "$app" 2>/dev/null || true)
echo "$signed_entitlements"
case "$signed_entitlements" in
    *"<key>application-identifier</key>"*) ;;
    *)
        echo "Signed entitlements are missing application-identifier" >&2
        exit 1
        ;;
esac
case "$signed_entitlements" in
    *"<key>com.apple.developer.team-identifier</key>"*) ;;
    *)
        echo "Signed entitlements are missing com.apple.developer.team-identifier" >&2
        exit 1
        ;;
esac
ipa_abs="$PWD/$ipa"
stage=$(mktemp -d "out/ios-arm64/ipa.XXXXXXXX")
trap 'rm -rf "$profile_plist" "$entitlements" "$stage"' EXIT
mkdir -p "$stage/Payload"
cp -R "$app" "$stage/Payload/RinkSide.app"
rm -f "$ipa_abs"
(cd "$stage" && zip -qry "$ipa_abs" Payload)
shasum -a 256 "$ipa_abs"
ls -la "$ipa_abs"
