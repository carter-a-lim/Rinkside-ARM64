"""Check an offline Play Now run against its input save and actual engine scoring trace.

Usage: python tools/tests/verify_skater_ovr.py <bench folder> <RosterFile>
Run with NHL_ROSTER_UPGRADE_DUMP pointing at the bench folder and NHL_SKATER_OVR_TRACE=1.
"""
import argparse
from collections import Counter
from pathlib import Path
import re
import sys
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "content"))
import gmc_template
import roster_xbox


def check_scores(log):
    # Independent calculation from the actual weighted sums, before integer rounding.
    scales = {
        9: ((40, 94, 20), (31, 94, 18), (31, 94, 20), (40, 93, 20), (40, 94, 8), (50, 93, 14)),
        6: ((40, 95, 8), (40, 94, 14), (45, 95, 12), (40, 93, 14), (50, 95, 10), (30, 93, 42)),
    }
    seen = Counter()
    for match in re.finditer(r"\[skater-ovr\] (\d+) ((?:\d+/\d+ ){6})=> (\d+)", log):
        table, terms, result = match.groups()
        seen[table] += 1
        total = 0
        for i, (term, scale) in enumerate(zip(terms.split(), scales[int(table)])):
            low, high, weight = scale
            score, n = map(int, term.split("/"))
            value = max(0, (score - low * n) * 1000 // ((high - low) * n))
            if i in (1, 3) and score > high * n:
                seen["hands" if i == 1 else "skating"] += 1
            else:
                value = min(999, value)
            total += value * weight
        expected = min(999, max(360, total // 100))
        if int(result) != expected:
            raise SystemExit(f"Expected {expected} tenths for {match.group()}")
    print("Verified engine calls", dict(seen))
    for key in ("6", "9", "hands", "skating"):
        if not seen[key]:
            raise SystemExit(f"No coverage for {key}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path)
    parser.add_argument("save", type=Path)
    parser.add_argument("--stock", action="store_true", help="Check a control run with NHL_SKATER_OVR=0")
    args = parser.parse_args()
    # A full roster reload can rotate the log before the opening faceoff.
    log = "\n".join(p.read_text(encoding="utf-8", errors="replace") for p in args.run.glob("bench*.log"))
    if "[roster] a roster save loaded" not in log:
        raise SystemExit("No roster load at sign-in")
    if not any(re.search(rb",1\r?\n", p.read_bytes()) for p in args.run.glob("probe_digest_*.csv")):
        raise SystemExit("No live gameplay tick")
    payload = args.save.read_bytes()
    roster_xbox.check(payload)
    meta = Path(gmc_template.__file__).parent / "data/nhlng-roster-meta.xml"
    source = gmc_template.load(None, meta, zlib.decompress(payload[0x30:]))
    loaded = gmc_template.load(args.run / "loaded.db", meta)
    for table, fields in (
        ("exhibitionplayerbiotable", ["game_id", "firstname", "lastname", "proteam", "contractlength", "team"]),
        ("exhibitionrostertable", ["team", "playerindex"]),
        ("exhibitionskaterai", ["game_id", "c_overall"] + ["c_" + k for k in gmc_template.SKATER_RATINGS]),
        ("exhibitiongoalieai", ["game_id", "c_overall"] + ["c_" + k for k in gmc_template.GOALIE_RATINGS]),
    ):
        def records(tables):
            return Counter(tuple(row[k] for k in fields) for row in tables[table])
        if records(source) != records(loaded):
            raise SystemExit(f"The loaded roster differs from the save in {table}")
        print(f"{table} matched {len(source[table])} rows")
    if args.stock:
        if "[skater-ovr]" in log:
            raise SystemExit("The stock run used the revised calculation")
        print("Stock control reached live gameplay without a revised calculation")
    else:
        check_scores(log)


if __name__ == "__main__":
    main()
