"""Checks a tools/content/jersey_pack_update.py result against the game folder and the update it came from, without its
code: our jerseys and every table but the gear colours unchanged, gear changed only for new jerseys and Vancouver's alternate helmet, no numbers used
twice, every new jersey's five files there with textures named after it, every file the update's own.

    python tools/content/verify_jersey_pack_update.py --game <game> --puckpeak <repo> --pack <folder> --merged <out>
"""
import argparse
import collections
import pathlib
import re

import roster_default
import rx2

ap = argparse.ArgumentParser()
for name in ("game", "puckpeak", "pack", "merged"):
    ap.add_argument(f"--{name}", required=True, type=pathlib.Path)
a = ap.parse_args()
tdb = roster_default.load_puckpeak(str(a.puckpeak))[3]
old = roster_default.parse_db(tdb, (a.game / "_mods/db/nhlng.db").read_bytes()).tables
new = roster_default.parse_db(tdb, (a.merged / "db/nhlng.db").read_bytes()).tables
errors = []


def raw(t):
    return [bytes(t.record_bytes(i)) for i in range(t.cur_rec)]


for name in old:
    if name not in ("wgjx", "vbHh") and raw(old[name]) != raw(new[name]):
        errors.append(f"table {name} changed")
before, after = raw(old["wgjx"]), raw(new["wgjx"])
if after[:len(before)] != before:
    errors.append("a jersey we had changed")
t = new["wgjx"]
numbers = collections.Counter((t.get(i, "gXCm"), t.get(i, "xnYt")) for i in range(t.cur_rec))
added = {(t.get(i, "gXCm"), t.get(i, "RLVc"), t.get(i, "LQDG"), t.get(i, "TccF")) for i in range(len(before), t.cur_rec)}
errors += [f"team {team}: number {n} used twice" for (team, n), c in numbers.items() if c > 1 and team in {x[0] for x in added}]
for team, style, art, version in sorted(added):
    v = f"{style}_{art}_{version}"
    for rel in (f"rendering/jersey/texlib_{v}.rx2", f"rendering/jersey/name_{v}_cm.rx2", f"rendering/pant/texlib_{v}.rx2",
                f"rendering/sock/sock_{v}_cm.rx2", f"fe/ion/artassets/jerseys/jersey_{v}.big"):
        if not (a.merged / rel).is_file():
            errors.append(f"no {rel}")
gear, was = new["vbHh"], old["vbHh"]
pieces = {(team + 1, version + 1, 1 - style) for team, style, _, version in added}
pieces.add((29, 3, 2))    # Vancouver's black alternate: its helmet
if gear.cur_rec != was.cur_rec:
    errors.append(f"gear rows {was.cur_rec} -> {gear.cur_rec}")
rows = 0
for i, (x, y) in enumerate(zip(raw(was), raw(gear))):
    if x != y:
        rows += 1
        if (gear.get(i, "BSXd"), gear.get(i, "TccF"), gear.get(i, "RbhV")) not in pieces:
            errors.append(f"gear row {i} changed, of no new jersey")
        if was.get(i, "BSXd") not in (255, gear.get(i, "BSXd")):
            errors.append(f"gear row {i} was another team's")
files = [p for p in a.merged.rglob("*") if p.is_file() and p.name != "nhlng.db"]
for p in files:
    rel = p.relative_to(a.merged)
    if p.read_bytes() != (a.pack / rel).read_bytes():
        errors.append(f"{rel.as_posix()} is not the update's")
    if p.suffix == ".rx2":
        want = re.search(r"\d+_\d+_\d+", p.name).group()
        if any(want not in n for n in rx2.Rx2(p.read_bytes()).rasters):
            errors.append(f"{rel.as_posix()}: texture names of another jersey")
print("\n".join(errors) or f"PASS: {len(added)} jerseys added, {len(before)} unchanged, {rows} gear rows, {len(files)} files")
raise SystemExit(bool(errors))
