"""An update of the community jersey pack (tools/content/jersey_pack.py) onto the roster that ships.

The update ("3602", 2026-12) is a drag-and-drop `_mods` folder made on our roster: the files that are new or redrawn
and a whole nhlng.db. Its tables are not taken over, because it moved and overwrote rows it had no reason to:

  * stockteamjerseys (wgjx): only its new jerseys are added, each with the team's next jerseyindex. The update
    numbered the old ones again, but Hockey Ultimate Team's servers name a jersey by that number (hut_cards.py
    kit_uniforms, OTHER_JERSEYS), so every row we have stays as it is;
  * a new row whose texture exists only in the other style takes that style (the update lists Atlanta's 1_1_7 as
    0_1_7, a blank jersey). A row without a texture in either is an error. A season row (locstring 6) without a text
    reads Alternate, as in jersey_pack.py;
  * stockteamequipmenttable (vbHh, gear colours): only the rows of the new jerseys (team = slot + 1, variant = the
    jersey's + 1, era 1 for style 0). The update set 902 glove rows, nearly every team's, to one black, red and white
    set. Where it lists a jersey's piece twice, the row that is neither ours nor blank is meant. New rows take filler
    rows, so the table does not grow;
  * Vancouver's black alternate (1_28_2) gets black helmets: the update's notes list the fix, its files do not have it;
  * a file equal to the one the game already reads is left out.

    python tools/content/jersey_pack_update.py --game "<...>/game" --puckpeak <puckpeak repo> --pack <folder> --out <dir>

--game is only read. --out gets what changes, laid out as _mods, and <out>-report.json.
"""
import argparse
import json
import pathlib
import shutil

import hometown_remix as remix
import jersey_pack as base
import roster_default

F = remix.F
TEAM, PIECE, VARIANT, ERA, BRAND, INDEX = "BSXd", "MpJj", "TccF", "RbhV", "LWKT", "qEfv"   # vbHh
KEY = (TEAM, PIECE, VARIANT, ERA, BRAND)
VANCOUVER_ALT_HELMET = (29, 8, 3, 2, 0)      # KEY
SHELL = {"hyBI": 32, "GCnQ": 32, "VOaV": 32}   # zone 1: the black of other teams' black helmets


def jersey_id(row):
    return tuple(row[F[k]] for k in ("team", "style", "art", "variant"))


def texture(row, style):
    return f"rendering/jersey/texlib_{style}_{row[F['art']]}_{row[F['variant']]}.rx2"


def add_jerseys(ours, theirs, text, roots):
    have = {jersey_id(ours.row(i)) for i in range(ours.cur_rec)}
    rows = [theirs.row(i) for i in range(theirs.cur_rec)]
    lost = have - {jersey_id(r) for r in rows}
    if lost:
        raise SystemExit(f"the update lacks jerseys we have: {sorted(lost)}")
    added = []
    for row in sorted((r for r in rows if jersey_id(r) not in have), key=lambda r: (r[F["team"]], r[F["index"]])):
        listed = row[F["style"]]
        style = next((s for s in (listed, 1 - listed) if any((r / texture(row, s)).is_file() for r in roots)), None)
        if style is None:
            raise SystemExit(f"{jersey_id(row)}: no jersey texture")
        row[F["style"]] = style
        if jersey_id(row) in have:
            raise SystemExit(f"{jersey_id(row)}: listed twice")
        name = f"Vintage_{style}_{row[F['art']]}_{row[F['variant']]}"
        if row[F["word"]] == base.VINTAGE and not text.get(name):
            row[F["word"]] = base.ALTERNATE
        team = row[F["team"]]
        row[F["index"]] = 1 + max(ours.get(i, F["index"]) for i in range(ours.cur_rec) if ours.get(i, F["team"]) == team)
        ours.add_record(row)
        have.add(jersey_id(row))
        added.append({"team": team, "jersey": f"{style}_{row[F['art']]}_{row[F['variant']]}", "index": row[F["index"]],
                      "listed_style": listed})
    return added


def add_gear(ours, theirs, added):
    wanted = set()
    for a in added:
        style, _, variant = map(int, a["jersey"].split("_"))
        wanted.add((a["team"] + 1, variant + 1, 1 - style))
    values = [f for f in ours.fields if f not in KEY + (INDEX,)]

    def rows(t):
        out = {}
        for i in range(t.cur_rec):
            key = tuple(t.get(i, f) for f in KEY)
            if (key[0], key[2], key[3]) in wanted:
                out.setdefault(key, []).append((i, tuple(t.get(i, f) for f in values)))
        return out
    mine, pack = rows(ours), rows(theirs)
    filler = [i for i in range(ours.cur_rec) if ours.get(i, TEAM) == base.FILLER]
    changed = []
    for key, found in sorted(pack.items()):
        old = mine.get(key, [])
        new = {v for _, v in found if any(v) and v not in {o for _, o in old}}
        if not new:
            continue
        if len(new) > 1 or len(old) > 1:
            raise SystemExit(f"gear {dict(zip(KEY, key))}: {len(new)} new rows for {len(old)} of ours")
        i = old[0][0] if old else filler.pop(0)
        for f, v in zip(KEY + tuple(values), key + new.pop()):
            ours.set(i, f, v)
        changed.append({"key": key, "replaced": bool(old)})
    return changed


def blacken_vancouver_helmet(t):
    rows = [i for i in range(t.cur_rec) if tuple(t.get(i, f) for f in KEY) == VANCOUVER_ALT_HELMET]
    if len(rows) != 1:
        raise SystemExit(f"Vancouver's alternate helmet: {len(rows)} rows")
    for f, v in SHELL.items():
        t.set(rows[0], f, v)


def run(game, pack, out, puckpeak):
    tdb = roster_default.load_puckpeak(puckpeak)[3]
    from legacy_roster.art import loc
    mods, compiled = game / "_mods", game / "_compiled"
    ours = roster_default.parse_db(tdb, (mods / "db" / "nhlng.db").read_bytes())
    theirs = roster_default.parse_db(tdb, (pack / "nhlng.db").read_bytes())
    base.check_tables(ours, theirs)
    text = loc.LocFile((mods / "fe" / "loc" / "nhl_eng_us.db").read_bytes())
    jerseys = add_jerseys(ours.tables[base.JERSEYS], theirs.tables[base.JERSEYS], text, [pack, mods, compiled])
    gear = add_gear(ours.tables[base.EQUIPMENT], theirs.tables[base.EQUIPMENT], jerseys)
    blacken_vancouver_helmet(ours.tables[base.EQUIPMENT])
    if out.exists():
        shutil.rmtree(out)
    files, same = [], 0
    for rel in base.pack_files(pack):
        now = next((r / rel for r in (mods, compiled) if (r / rel).is_file()), None)
        if now and now.read_bytes() == (pack / rel).read_bytes():
            same += 1
            continue
        (out / rel).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(pack / rel, out / rel)
        files.append(rel)
    (out / "db").mkdir(parents=True, exist_ok=True)
    (out / "db" / "nhlng.db").write_bytes(ours.build_db())
    report = {"jerseys": jerseys, "gear": gear, "files": files, "files_we_have": same}
    (out.parent / f"{out.name}-report.json").write_text(json.dumps(report, indent=1), encoding="utf-8")
    print(f"{len(jerseys)} jerseys, {len(gear)} gear rows, {len(files)} files ({same} we have already) -> {out}")
    for j in jerseys:
        print(f"  team {j['team']:2} number {j['index']:2}: {j['jersey']}"
              + ("" if int(j["jersey"][0]) == j["listed_style"] else f" (listed as style {j['listed_style']})"))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--game", required=True, help="the game folder (holds _compiled and _mods); only read")
    ap.add_argument("--puckpeak", required=True, help="the Puck Peak roster updater repo (table and text code)")
    ap.add_argument("--pack", required=True, help="the update's folder (rendering/, fe/, nhlng.db)")
    ap.add_argument("--out", required=True, help="folder for the files that change (laid out as _mods)")
    args = ap.parse_args()
    game, out = pathlib.Path(args.game).resolve(), pathlib.Path(args.out).resolve()
    if game in out.parents or out == game:
        raise SystemExit("--out must not be inside --game")
    run(game, base.pack_root(pathlib.Path(args.pack).resolve()), out, args.puckpeak)


if __name__ == "__main__":
    main()
