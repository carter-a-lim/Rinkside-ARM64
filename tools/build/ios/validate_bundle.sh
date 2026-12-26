#!/bin/bash
# Preflight check for the iOS bundle metadata Apple validates at upload time.
# Runs on ubuntu-latest before the macOS build, in the build job against the
# assembled bundle, and in the testflight job against the bundle and the
# provisioning profile. Usage:
#   tools/build/ios/validate_bundle.sh [--bundle RinkSide.app] [profile.mobileprovision]
set -euo pipefail
orig_pwd="$PWD"
cd "$(dirname "$0")/../../.."
bundle=""
profile=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --bundle)
            bundle="$2"
            shift 2
            ;;
        --bundle=*)
            bundle="${1#*=}"
            shift
            ;;
        *)
            profile="$1"
            shift
            ;;
    esac
done
profile="${profile:-${RINKSIDE_IOS_PROVISIONING_PROFILE:-}}"
for path in bundle profile; do
    value="${!path}"
    if [[ -n "$value" && "$value" != /* && "$value" != [A-Za-z]:* ]]; then
        printf -v "$path" '%s' "$orig_pwd/$value"
    fi
done
python3 - "$bundle" "$profile" <<'PY'
import datetime, json, os, plistlib, re, struct, subprocess, sys, zlib

bundle = sys.argv[1] if len(sys.argv) > 1 else ""
profile = sys.argv[2] if len(sys.argv) > 2 else ""
errors = []


def need(info, key, ok, msg, where="Info.plist"):
    if key not in info:
        errors.append(f"{where} is missing {key}: {msg}")
    elif not ok(info[key]):
        errors.append(f"{where} {key}={info[key]!r}: {msg}")


def check_info(info, where):
    need(info, "DTPlatformName", lambda v: v == "iphoneos", "must be iphoneos", where)
    need(info, "UIDeviceFamily", lambda v: isinstance(v, list) and 1 in v, "must include 1 (iPhone)", where)
    need(info, "MinimumOSVersion", lambda v: str(v).strip() != "", "must be set", where)
    need(info, "CFBundleVersion", lambda v: str(v).strip() != "", "must be set", where)
    need(info, "CFBundleShortVersionString", lambda v: str(v).strip() != "", "must be set", where)
    need(info, "CFBundleIdentifier", lambda v: v == "org.rinkside.ios", "must be org.rinkside.ios", where)
    need(info, "CFBundleIconName", lambda v: v == "AppIcon", "must be AppIcon", where)
    need(info, "ITSAppUsesNonExemptEncryption", lambda v: isinstance(v, bool), "must be a boolean", where)


def png_header(path):
    data = open(path, "rb").read(33)
    if data[:8] != b"\x89PNG\r\n\x1a\n" or data[12:16] != b"IHDR":
        return None
    w, h = struct.unpack(">II", data[16:24])
    return w, h, data[24], data[25]


def png_opaque(path):
    data = open(path, "rb").read()
    pos = 8
    idat = b""
    w = h = bit_depth = color_type = None
    while pos < len(data):
        length, ctype = struct.unpack(">I4s", data[pos:pos + 8])
        chunk = data[pos + 8:pos + 8 + length]
        if ctype == b"IHDR":
            w, h, bit_depth, color_type = struct.unpack(">IIBB", chunk[:10])
        elif ctype == b"IDAT":
            idat += chunk
        pos += 12 + length
    if color_type not in (4, 6) or bit_depth != 8:
        return True
    bpp = 4 if color_type == 6 else 2
    raw = zlib.decompress(idat)
    stride = w * bpp
    prev = bytearray(stride)
    i = 0
    for _ in range(h):
        f = raw[i]
        i += 1
        line = bytearray(raw[i:i + stride])
        i += stride
        if f == 1:
            for x in range(bpp, stride):
                line[x] = (line[x] + line[x - bpp]) & 255
        elif f == 2:
            for x in range(stride):
                line[x] = (line[x] + prev[x]) & 255
        elif f == 3:
            for x in range(stride):
                a = line[x - bpp] if x >= bpp else 0
                line[x] = (line[x] + ((a + prev[x]) >> 1)) & 255
        elif f == 4:
            for x in range(stride):
                a = line[x - bpp] if x >= bpp else 0
                b = prev[x]
                c = prev[x - bpp] if x >= bpp else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[x] = (line[x] + pr) & 255
        for x in range(bpp - 1, stride, bpp):
            if line[x] != 255:
                return False
        prev = line
    return True


info = plistlib.load(open("launcher/ios/Info.plist", "rb"))
ent = plistlib.load(open("launcher/ios/RinkSide.entitlements", "rb"))
check_info(info, "launcher/ios/Info.plist")
if ent.get("com.apple.developer.kernel.increased-memory-limit") is not True:
    errors.append("RinkSide.entitlements is missing com.apple.developer.kernel.increased-memory-limit=true")

icon_dir = "launcher/ios/Assets.xcassets/AppIcon.appiconset"
try:
    icon_set = json.load(open(os.path.join(icon_dir, "Contents.json")))
    files = [img.get("filename") for img in icon_set.get("images", []) if img.get("filename")]
    if not files:
        errors.append(f"{icon_dir}/Contents.json does not reference an icon PNG")
    for name in files:
        path = os.path.join(icon_dir, name)
        if not os.path.isfile(path):
            errors.append(f"missing app icon source {path}")
            continue
        header = png_header(path)
        if header is None:
            errors.append(f"{path} is not a PNG")
            continue
        w, h, depth, color = header
        if (w, h) != (1024, 1024):
            errors.append(f"{path} is {w}x{h}, expected 1024x1024")
        if color != 2:
            errors.append(f"{path} has PNG color type {color}, expected 2 (RGB, no alpha)")
except Exception as exc:
    errors.append(f"cannot read the app icon asset catalog: {exc}")

if bundle:
    info_path = os.path.join(bundle, "Info.plist")
    if not os.path.isfile(info_path):
        errors.append(f"bundle Info.plist not found: {info_path}")
    else:
        binfo = plistlib.load(open(info_path, "rb"))
        check_info(binfo, "bundle Info.plist")
        for key in ("CFBundleIcons", "CFBundleIcons~ipad"):
            icons = binfo.get(key)
            if not isinstance(icons, dict):
                errors.append(f"bundle Info.plist is missing {key} (actool partial plist not merged)")
                continue
            primary = icons.get("CFBundlePrimaryIcon")
            if not isinstance(primary, dict):
                errors.append(f"bundle Info.plist {key} is missing CFBundlePrimaryIcon")
                continue
            if primary.get("CFBundleIconName") != "AppIcon":
                errors.append(f"bundle Info.plist {key} CFBundleIconName={primary.get('CFBundleIconName')!r}, expected AppIcon")
            names = primary.get("CFBundleIconFiles")
            if not isinstance(names, list) or not names:
                errors.append(f"bundle Info.plist {key} is missing CFBundleIconFiles")
                continue
            for base in names:
                base = str(base)
                if base.endswith(".png"):
                    base = base[:-4]
                match = re.match(r"^AppIcon(\d+(?:\.\d+)?)x(\d+(?:\.\d+)?)$", base)
                if not match:
                    errors.append(f"unexpected icon base name {base!r} in {key}")
                    continue
                size = float(match.group(1))
                suffixes = ["@2x.png", "@3x.png"] if key == "CFBundleIcons" else ["@2x~ipad.png", "@2x.png"]
                found = False
                for suffix in suffixes:
                    path = os.path.join(bundle, base + suffix)
                    if not os.path.isfile(path):
                        continue
                    found = True
                    header = png_header(path)
                    if header is None:
                        errors.append(f"{base + suffix} is not a PNG")
                        continue
                    w, h, depth, color = header
                    scale = 3 if "@3x" in suffix else 2
                    expected = round(size * scale)
                    if (w, h) != (expected, expected):
                        errors.append(f"{base + suffix} is {w}x{h}, expected {expected}x{expected}")
                    if not png_opaque(path):
                        errors.append(f"{base + suffix} has transparent pixels (alpha must be 255)")
                if not found:
                    errors.append(f"bundle is missing the icon PNGs for {base} ({key})")
        for rel in ("Assets.car", "PrivacyInfo.xcprivacy", "payload/manifest.toml", "nhllegacy"):
            if not os.path.exists(os.path.join(bundle, rel)):
                errors.append(f"bundle is missing {rel}")
        privacy_path = os.path.join(bundle, "PrivacyInfo.xcprivacy")
        if os.path.isfile(privacy_path):
            try:
                plistlib.load(open(privacy_path, "rb"))
            except Exception as exc:
                errors.append(f"PrivacyInfo.xcprivacy does not parse: {exc}")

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
print("bundle metadata OK" + (" (bundle)" if bundle else "") + (" (with provisioning profile)" if profile else ""))
PY
