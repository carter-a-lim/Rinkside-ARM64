"""Compare an expansion RosterFile with a fresh offline career and later checkpoints.

Check both joins (roster ID and league player key), including custom-player
reservations. A unique set of final keys alone can conceal an earlier collision.
Later checkpoints allow retirement, trades and growth. Report multiple distinct
real cards that now share an entire skill vector. Exclude generated players and
identical profiles already present in the source.
"""
import argparse
from collections import Counter, defaultdict
import datetime
import hashlib
import json
from pathlib import Path
import struct
import zlib

import gmc_template as gt
import roster_xbox


def index(rows, key):
    result = {row[key]: row for row in rows}
    if len(rows) != len(result):
        raise ValueError(f"Duplicate {key} in {len(rows)} rows")
    return result


def inspect(path, meta, roster, opening):
    raw = path.read_bytes()
    if not raw.startswith(b"Dynasty\0") or zlib.crc32(raw[28:]) != struct.unpack_from(">I", raw, 16)[0]:
        raise ValueError(f"Invalid dynasty header or checksum in {path}")
    db = gt.load(None, meta, zlib.decompress(raw[gt.SAVE_HEADER:]), live_only=True)
    days = next(s["value"] for s in db["leaguestates"] if s["tier"] == s["type"] == 0)
    day = datetime.date(1900, 1, 1) + datetime.timedelta(days=days)
    if opening != (day == datetime.date(2015, 9, 11)):
        raise ValueError(f"Supply the fresh opening save first, then later checkpoints. Found {day} in {path}")
    people = index(db["leagueplayerbiotable"], "index")
    real = index([p for p in people.values() if p["game_id"] >= 0], "game_id")
    original = index(roster["exhibitionplayerbiotable"], "game_id")
    if len(real) < 2000:
        raise ValueError("Incomplete league")
    issues = defaultdict(list)
    rights = {k for k, p in original.items() if 0 <= p["proteam"] < 32}
    if opening:
        issues["missing_rights"] = sorted(rights - real.keys())
    for pid, p in real.items():
        if pid not in original or any(original[pid][k] != p[k] for k in
                                      ("firstname", "lastname", "year", "month", "day", "position")):
            issues["identity"].append(pid)
        elif opening and original[pid]["proteam"] != p["proteam"]:
            issues["ownership"].append(pid)
    remap = index(db["leaguecustomplayerremap"], "index")
    for pid, row in remap.items():
        actual = people.get(row["playerid"], {}).get("game_id")
        if actual != pid:
            issues["custom_link"].append([pid, row["playerid"], actual])
    board = Counter(row["playerid"] for row in db["leaguerookiedata"])
    lineup = Counter(row["playerindex"] for row in db["leaguerostertable"])
    for label, refs in (("lineup", lineup), ("rookie", board)):
        issues[label] = sorted(k for k, n in refs.items() if k not in people or n > 1)
    counts = {}
    for role, expected in (("skater", 25), ("goalie", 21)):
        source = index(roster["exhibition" + role + "ai"], "game_id")
        ai = index(db["league" + role + "ai"], "index")
        kit = index(db["league" + role + "equipment"], "index")
        keys = {k for k, p in people.items() if (p["position"] == 4) == (role == "goalie")}
        issues[role + "_rows"] = sorted((keys ^ ai.keys()) | (keys ^ kit.keys()))
        fields = sorted(k for k in next(iter(ai.values())) if k.startswith("c_")
                        and k not in ("c_potential", "c_overall", "c_fighting"))
        if len(fields) != expected:
            raise ValueError(f"Unexpected {role} skill columns")
        groups = defaultdict(list)
        counts[role] = 0
        for key in sorted(keys & ai.keys()):
            p = people[key]
            pid = p["game_id"]
            if pid < 0:
                continue
            if pid not in source:
                issues[role + "_source"].append(pid)
                continue
            counts[role] += 1
            old = tuple(source[pid][k] for k in fields)
            new = tuple(ai[key][k] for k in fields)
            if opening and old != new:
                issues[role + "_skills"].append(dict(id=pid, key=key, player=p["firstname"] + " " + p["lastname"],
                    fields=[f for f, a, b in zip(fields, old, new) if a != b]))
            groups[new].append((pid, old))
        if not opening:
            issues[role + "_shared"] = [[pid for pid, _ in group] for group in groups.values()
                                        if len(group) >= 2 and len({old for _, old in group}) > 1]
    return dict(save=path.name, sha256=hashlib.sha256(raw).hexdigest(), legacy_date=str(day),
                real=len(real), generated=len(people)-len(real), custom=len(remap), board=sum(board.values()),
                owners=len(rights) if opening else None, checked=counts,
                issues={k: v for k, v in issues.items() if v})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--meta", type=Path, required=True)
    parser.add_argument("--roster", type=Path, required=True)
    parser.add_argument("--json", type=Path, required=True)
    parser.add_argument("saves", nargs="+", type=Path)
    args = parser.parse_args()
    if args.json.resolve() in {p.resolve() for p in [args.meta, args.roster] + args.saves}:
        parser.error("Use a separate output file")
    raw = args.roster.read_bytes()
    roster_xbox.check(raw)
    roster = gt.load(None, args.meta, zlib.decompress(raw[gt.SAVE_HEADER:]), live_only=True)
    results = []
    for i, path in enumerate(args.saves):
        result = inspect(path, args.meta, roster, i == 0)
        results.append(result)
        print(result["legacy_date"], result["checked"], {k: len(v) for k, v in result["issues"].items()}, flush=True)
    ok = not any(r["issues"] for r in results)
    args.json.write_text(json.dumps(dict(roster_sha256=hashlib.sha256(raw).hexdigest(),
                                         saves=results, passed=ok), indent=2), encoding="utf-8")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
