"""Compare both GM Connected templates and HUT card sets with the installed game's weights."""
import argparse
import gzip
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "online/matchserver"), str(ROOT / "tools/content")]

import gmc_roster
import gmconnected
import hut_cards
from skater_overall_save import overall


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("suite", "game", "template", "stock", "adjusted", "out"):
        parser.add_argument(key, type=Path)
    args = parser.parse_args()
    sys.path.insert(0, str(args.suite))
    from legacy import Overall, SKATER_ATTRIBUTES
    tables = Overall(args.game / "_compiled/fe/resource_kernel/worth2.brk").tables
    tables[9][13] = (20, 18, 20, 20, 8, 14)
    tables[6][13] = (8, 14, 12, 14, 10, 42)
    limits = list(tables[9][6])
    limits[2] = limits[4] = 31
    tables[9][6] = limits
    args.out.mkdir(parents=True, exist_ok=True)

    def expected(position, attrs, prefix):
        ratings = [attrs[prefix + k] + 36 for k in SKATER_ATTRIBUTES]
        return overall(tables[6 if position == 3 else 9], ratings)

    def check(name, tpl):
        values = {}
        for p in tpl["players"]:
            if "attributesSkater" not in p:
                continue
            a, b = p["attributesSkater"], p["bio"]
            prefix = "delta_p_" if any(a.get("delta_p_" + k) for k in SKATER_ATTRIBUTES) else "p_"
            want = expected(b["position"], a, prefix)
            if gmconnected.overall(p) != want or a["p_overall"] + 36 != want:
                raise SystemExit(f'{name} {b["lastname"]} expected {want}, got {gmconnected.overall(p)}')
            values[b["playerId"]] = want - 36
        print(name, len(values), "skaters matched")
        return values

    raw = gzip.decompress(args.template.read_bytes())
    (args.out / "template.json").write_bytes(raw)
    tpl = gmconnected.prepare_template(json.loads(raw))
    official = check("official", tpl)
    (args.out / "RosterFile").write_bytes(args.stock.read_bytes())
    def custom(path):
        result, _ = gmc_roster.overlay(tpl, gmc_roster.read_roster(path.read_bytes()))
        return check(path.parent.name, result)
    actual = custom(args.stock)
    if actual != custom(args.adjusted):
        raise SystemExit("The two saves produced different skaters")
    for name, values in (("official", official), ("custom", actual)):
        (args.out / (name + ".json")).write_text(json.dumps(values))

    # Feed a league a progression update, then force a cold read of an old record.
    service = gmconnected.GmConnected(":memory:", args.template, lambda *_: None)
    db = service.store.db
    p = next(p for p in tpl["players"] if p["bio"]["position"] == 3)
    pid = p["bio"]["playerId"]
    service.put(db, 1, "players", [p])
    for delta, want in ((55, 94), (0, 76)):
        ratings = {"delta_p_" + k: delta for k in SKATER_ATTRIBUTES}
        ratings.update({"p_" + k: 45 for k in SKATER_ATTRIBUTES}, p_overall=0)
        service.put_players(db, 1, [{"bio": {"playerId": pid}, "attributesSkater": ratings}])
        if gmconnected.overall(service.docs(db, 1, "players")[0]) != want:
            raise SystemExit("Incorrect rating after progression")
        db.execute("UPDATE gmc_docs SET doc = ?", (json.dumps(dict(p, attributesSkater=ratings)),))
        service.store.cache.clear()
        if gmconnected.overall(service.docs(db, 1, "players")[0]) != want:
            raise SystemExit("Incorrect rating after reload")
    db.close()
    print("Progression, empty deltas and cold reads matched")

    cards = hut_cards.read_dump(hut_cards.DEFAULT_OUT)
    for legacy, folder in enumerate(("_mods", "_compiled")):
        data = gmc_roster.gt.load(args.game / folder / "db/nhlng.db", gmc_roster.META)
        skaters = {r["game_id"]: r for r in data["exhibitionskaterai"]}
        positions = {r["game_id"]: r["position"] for r in data["exhibitionplayerbiotable"]}
        count = 0
        for cid, card in cards.items():
            if int(card["legacy"]) != legacy or card["fieldpos"] == "5":
                continue
            pid = cid & 0xffffff
            want = expected(positions[pid], skaters[pid], "c_")
            if int(card["rating"]) != want:
                raise SystemExit(f'HUT {cid} expected {want}, got {card["rating"]}')
            count += 1
        print(folder, count, "HUT skaters matched")


if __name__ == "__main__":
    main()
