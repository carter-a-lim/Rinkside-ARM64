#!/bin/bash
# Preflight check for the iOS bundle metadata Apple validates at upload time.
# Runs on ubuntu-latest before the macOS jobs and again in the testflight job
# with the provisioning profile. Usage:
#   tools/build/ios/validate_bundle.sh [profile.mobileprovision]
set -euo pipefail
orig_pwd="$PWD"
cd "$(dirname "$0")/../../.."
profile="${1:-${RINKSIDE_IOS_PROVISIONING_PROFILE:-}}"
if [[ -n "$profile" && "$profile" != /* && "$profile" != [A-Za-z]:* ]]; then
    profile="$orig_pwd/$profile"
fi
python3 - "$profile" <<'PY'
import datetime, os, plistlib, subprocess, sys

profile = sys.argv[1] if len(sys.argv) > 1 else ""
errors = []

info = plistlib.load(open("launcher/ios/Info.plist", "rb"))
ent = plistlib.load(open("launcher/ios/RinkSide.entitlements", "rb"))


def need(key, ok, msg):
    if key not in info:
        errors.append(f"Info.plist is missing {key}: {msg}")
    elif not ok(info[key]):
        errors.append(f"Info.plist {key}={info[key]!r}: {msg}")


need("DTPlatformName", lambda v: v == "iphoneos", "must be iphoneos")
need("UIDeviceFamily", lambda v: isinstance(v, list) and 1 in v, "must include 1 (iPhone)")
need("MinimumOSVersion", lambda v: str(v).strip() != "", "must be set")
need("CFBundleVersion", lambda v: str(v).strip() != "", "must be set")
need("CFBundleShortVersionString", lambda v: str(v).strip() != "", "must be set")
need("CFBundleIdentifier", lambda v: v == "org.rinkside.ios", "must be org.rinkside.ios")
need("CFBundleIconName", lambda v: v == "AppIcon", "must be AppIcon")
need("ITSAppUsesNonExemptEncryption", lambda v: isinstance(v, bool), "must be a boolean")
if ent.get("com.apple.developer.kernel.increased-memory-limit") is not True:
    errors.append("RinkSide.entitlements is missing com.apple.developer.kernel.increased-memory-limit=true")

if profile:
    if not os.path.isfile(profile):
        errors.append(f"provisioning profile not found: {profile}")
    else:
        data = open(profile, "rb").read()
        if data.lstrip().startswith((b"<?xml", b"bplist")):
            raw = data
        else:
            raw = None
            for cmd in (
                ["openssl", "smime", "-verify", "-noverify", "-inform", "DER", "-in", profile],
                ["security", "cms", "-D", "-i", profile],
            ):
                try:
                    raw = subprocess.run(cmd, capture_output=True, check=True).stdout
                    break
                except Exception:
                    continue
            if raw is None:
                errors.append("could not decode the provisioning profile (openssl/security failed)")
        if raw is not None:
            prof = plistlib.loads(raw)
            pe = prof.get("Entitlements", {})
            app_id = pe.get("application-identifier", "")
            team = pe.get("com.apple.developer.team-identifier", "")
            print(f"profile: {prof.get('Name')} ({prof.get('UUID')}) application-identifier: {app_id} team: {team}")
            if not app_id.endswith(".org.rinkside.ios"):
                errors.append(f"profile application-identifier {app_id!r} does not match org.rinkside.ios")
            if not team:
                errors.append("profile is missing com.apple.developer.team-identifier")
            elif app_id and app_id != f"{team}.org.rinkside.ios":
                errors.append(f"profile application-identifier {app_id!r} does not match team {team!r}")
            if pe.get("com.apple.developer.kernel.increased-memory-limit") is not True:
                errors.append("profile does not grant com.apple.developer.kernel.increased-memory-limit")
            if pe.get("get-task-allow") is True:
                errors.append("profile is a development profile (get-task-allow=true); need App Store distribution")
            if prof.get("ProvisionedDevices"):
                errors.append("profile lists ProvisionedDevices (ad hoc/development); need App Store distribution")
            expires = prof.get("ExpirationDate")
            if isinstance(expires, datetime.datetime):
                now = datetime.datetime.now(datetime.timezone.utc).replace(tzinfo=None)
                if expires < now:
                    errors.append(f"profile expired at {expires.isoformat()}Z")

if errors:
    for e in errors:
        print("ERROR:", e, file=sys.stderr)
    sys.exit(1)
print("bundle metadata OK" + (" (with provisioning profile)" if profile else ""))
PY
