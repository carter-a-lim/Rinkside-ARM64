"""Create a separate offline roster with cached skater overalls for this branch.

Requires a Roster Suite export (RosterFile and review.json), Roster Suite's
legacy.py and offline.py, and the matching installed game's metadata and weights.
No writes to the source save, game data or profile.
"""
import argparse
import hashlib
import json
from pathlib import Path
import sys

import roster_xbox


def overall(t, attributes):
    # The skater rows in worth2.brk use the same attribute slots and weights
    # as the guest. Use integer category scores until the last division.
    total = 0
    for i, percent in enumerate(t[13]):
        terms = [(attributes[slot - 1], w) for w, slot in zip(t[i], t[7+i]) if slot]
        n = sum(w for _, w in terms)
        score = sum(a * w for a, w in terms)
        low, high = t[6][2*i:2*i+2]
        value = max(0, (score - low * n) * 1000 // ((high - low) * n))
        if i not in (1, 3) or score <= high * n:
            value = min(value, 999)
        total += value * percent
    return min(99, max(36, total // 1000))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ("suite", "game", "export", "output"):
        p.add_argument(name, type=Path)
    args = p.parse_args()
    sys.path.insert(0, str(args.suite.resolve()))
    from legacy import BIO, LINK, ROSTER, SKATER, TEAM, SKATER_ATTRIBUTES, LegacyDatabase, Overall
    from offline import OfflineRoster

    payload = (args.export / "RosterFile").read_bytes()
    report = json.loads((args.export / "review.json").read_text(encoding="utf-8"))
    if hashlib.sha256(payload).hexdigest() != report["export_sha256"]:
        p.error("The export does not match its review.json")
    roster_xbox.check(payload)
    save = OfflineRoster(payload)
    meta = args.game / "_mods/db/nhlng-meta.xml"
    source = LegacyDatabase(save.db, meta)
    source.verify()
    db = LegacyDatabase(save.db, meta)
    tables = Overall(args.game / "_compiled/fe/resource_kernel/worth2.brk").tables
    tables[9][13] = (20, 18, 20, 20, 8, 14)
    tables[6][13] = (8, 14, 12, 14, 10, 42)
    limits = list(tables[9][6])
    limits[2] = limits[4] = 31
    tables[9][6] = limits

    # NHL, AHL, OHL, QMJHL, WHL (including the expansion slot), PWHL and
    # the college prospects rated in this export. Leave all other cards alone.
    teams = {db.get(TEAM, i, "index") for i in db.rows(TEAM)
             if db.get(TEAM, i, "active") and db.get(TEAM, i, "league") in (0, 1, 9, 10, 11, 16)}
    if report.get("junior_coverage"):
        teams.add(report["junior_coverage"].get("penticton_slot"))
    links = db.index(LINK, "index")
    ids = {db.get(LINK, links[db.get(ROSTER, i, "playerindex")], "playerid")
           for i in db.rows(ROSTER) if db.get(ROSTER, i, "team") in teams}
    ids.update(row["game_id"] for row in report["college_ratings"]["records"])
    people = db.index(BIO, "game_id")
    skaters = db.index(SKATER, "game_id")
    changed = 0
    for player in sorted(ids):
        position = db.get(BIO, people[player], "position")
        if position == 4:
            continue
        row = skaters[player]
        attrs = [db.get(SKATER, row, "c_" + k) + 36 for k in SKATER_ATTRIBUTES]
        value = overall(tables[6 if position == 3 else 9], attrs) - 36
        if db.get(SKATER, row, "c_overall") != value:
            db.set(SKATER, row, {"c_overall": value})
            changed += 1
    result = save.pack(db.finish(source))
    roster_xbox.check(result)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("xb") as f:
        f.write(result)
    print(f"{len(ids)} players checked, {changed} skater overalls changed")
    print(args.output, hashlib.sha256(result).hexdigest())


if __name__ == "__main__":
    main()
