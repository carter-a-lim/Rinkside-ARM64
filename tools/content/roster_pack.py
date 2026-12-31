"""Build a roster pack: the files tools/content/roster_default.py (rosters, team names)
and tools/content/ui_patch.py (menus) put in <game>/_mods,
as patches against the player's own game files.

A pack carries only what changed (the roster's records, the team names), not
the game's files: each output file is rebuilt from the original in the
player's _compiled tree with COPY (a range of the original) and DATA (new
bytes) steps. The SHA-256 of the original and of the result are checked on
both ends, so every player who applies a pack ends up with identical files,
and the same roster version online. The launcher applies packs (Install tab).
The menu pictures and 3D textures (fe/ion/artassets, rendering) and the soundtrack (audio,
tools/content/music_pack.py) are left to tools/content/art_pack.py.

  python tools/content/roster_pack.py --game "<...>/NHL Legacy/game" --name "Puck Peak 2026-27" --out rosters.nhlpack

A file the game does not have (a new player's photo, tools/content/art_x360.py) is
made from one it has of the same kind (`template_for`: portrait 100, or the
kind's logo 0, else the first game file of its folder with the same ending), named in the file's "source"; the steps keep that file's parts
and carry only the new picture.

Format (little-endian): "NHLRPAK1", u32 header length, header JSON (utf-8:
name, files[path, source (when not path), source_sha256, target_sha256,
target_size]), then per file
its steps: u8 0 = COPY u64 offset u32 length, u8 1 = DATA u32 length bytes,
u8 2 = end of file.
"""
import argparse
import hashlib
import json
import pathlib
import struct

BLOCK = 64


def delta(old, new):
    """[(0, offset, length) | (1, bytes)]: new rebuilt from old."""
    index = {}
    for off in range(0, len(old) - BLOCK + 1, BLOCK):
        index.setdefault(old[off:off + BLOCK], off)
    ops, literal, i, n = [], bytearray(), 0, len(new)
    while i < n:
        off = index.get(new[i:i + BLOCK]) if i + BLOCK <= n else None
        if off is None:
            literal.append(new[i])
            i += 1
            continue
        # Extend the match backwards into the literal run, then forwards.
        back = 0
        while back < len(literal) and off - back > 0 and old[off - back - 1] == literal[-back - 1]:
            back += 1
        if back:
            del literal[-back:]
        if literal:
            ops.append((1, bytes(literal)))
            literal = bytearray()
        start, length = off - back, BLOCK + back
        while i + BLOCK + (length - BLOCK - back) < n and start + length < len(old) and \
                old[start + length] == new[i - back + length]:
            length += 1
        ops.append((0, start, length))
        i = i - back + length
    if literal:
        ops.append((1, bytes(literal)))
    return ops


def apply(old, ops):
    out = bytearray()
    for op in ops:
        out += old[op[1]:op[1] + op[2]] if op[0] == 0 else op[1]
    return bytes(out)


# Hockey Ultimate Team's jersey cards show the menu picture jerseys/<ASSET_ID>.big, their
# ASSET_ID being 0 (home) or 1 (away) (sub_82F82CE0); the game has neither, so My Collection
# waited for them forever. They are its plain home and away jerseys (tools/content/ui_patch.py).
KIT_CARD_PICTURES = {
    "fe/ion/artassets/jerseys/0.big": "fe/ion/artassets/jerseys/customhome.big",
    "fe/ion/artassets/jerseys/1.big": "fe/ion/artassets/jerseys/customaway.big",
}


# Files the game has no kind of: made whole (one DATA step) from a game file of the folder.
NEW_FILES = {
    # Validate the English play-by-play index used by womens_commentary.py.
    # The generic .sbs fallback would hash a much larger, unrelated announcer bank.
    "audio/speech/pbp_women.sbs": "audio/speech/pbp_eng_samples.sbr",
    "db/teams32.txt": "db/nhlng-meta.xml",  # the 32-team roster's marker (tools/content/bagm32_roster.py)
}


def template_for(game, rel):
    """The game file a new file of `rel`'s kind is made from (see the notes above), or None."""
    import re
    if rel in KIT_CARD_PICTURES:
        return KIT_CARD_PICTURES[rel]
    if rel in NEW_FILES:
        return NEW_FILES[rel]
    m = re.fullmatch(r"(fe/ion/artassets/playerheads(?:small)?)/[^/]+/p\d+\.big", rel)
    if m:
        return f"{m.group(1)}/p0_4000/p100.big"
    m = re.fullmatch(r"(fe/ion/artassets/[^/]+)/([a-z]+)\d+\.big", rel)
    if m and (game / "_compiled" / f"{m.group(1)}/{m.group(2)}0.big").is_file():
        return f"{m.group(1)}/{m.group(2)}0.big"
    # A new jersey version of a team (Hometown Remix: texlib_1_10_9.rx2, name_1_10_9_cm.rx2,
    # sock_1_10_9_cm.rx2, jerseys/jersey_1_10_9.big): the same team's lowest version the game has
    # (0; 3 for teams 1 and 11).
    m = re.fullmatch(r"(rendering/(?:jersey|pant|sock)/[a-z]+_\d+_\d+)_\d+((?:_cm)?\.rx2)", rel) or \
        re.fullmatch(r"(fe/ion/artassets/jerseys/jersey_\d+_\d+)_\d+(\.big)", rel)
    if m:
        for v in range(10):
            if (game / "_compiled" / f"{m.group(1)}_{v}{m.group(2)}").is_file():
                return f"{m.group(1)}_{v}{m.group(2)}"
    # Anything else new (the PWHL's teams' kits, pucks, ice logos, chinstraps, heads, movies:
    # documentation/game/pwhl.md): the first game file of its folder with the same ending
    # (a texture of the same kind shares its header; any file would do, the steps carry the rest).
    folder = game / "_compiled" / rel.rsplit("/", 1)[0]
    if folder.is_dir():
        ending = rel.rsplit("_", 1)[-1] if re.fullmatch(r".*_[a-z]{2}\.rx2", rel) else rel.rsplit(".", 1)[-1]
        names = sorted(p.name for p in folder.iterdir() if p.is_file())
        for name in [n for n in names if n.endswith(ending)] + [n for n in names if n.endswith("." + rel.rsplit(".", 1)[-1])]:
            return f"{rel.rsplit('/', 1)[0]}/{name}"
    return None


# The menu pictures and 3D textures (tools/content/art_x360.py, tools/content/looks_x360.py) travel in
# their own packs (tools/content/art_pack.py), so a roster update stays small.
PICTURES = ("fe/ion/artassets/", "rendering/")
# The soundtrack (tools/content/music_pack.py): shipped with the pictures (tools/content/art_pack.py), not in the
# roster pack, and stored whole (it shares nothing with the game's own banks; a byte-level delta
# of a 400 MB bank would take hours).
AUDIO = ("audio/",)
MEDIA = PICTURES + AUDIO


def mod_files(game):
    """Every file in <game>/_mods (relative, posix), but what a launcher writes itself."""
    import re
    mods = game / "_mods"
    # also not the modern teams' logos the game makes itself (shared/frontend/modern_team_assets.cpp)
    return sorted(p.relative_to(mods).as_posix() for p in mods.rglob("*")
                  if p.is_file() and p.name not in ("rosterpack.json", "artpacks.json", "art-sources.json")
                  and not re.fullmatch(r"[tr]9000\d\.big", p.name))


def build(game, rels, name, say=print, mods=None, overrides=None):
    """The pack (bytes) that makes `rels` (files in `mods`, default <game>/_mods) from the
    game's files."""
    mods = pathlib.Path(mods) if mods else game / "_mods"
    files, body = [], bytearray()
    for rel in rels:
        source = rel if (game / "_compiled" / rel).is_file() else template_for(game, rel)
        if source is None:
            raise SystemExit(f"{rel}: the game has no such file and no template for it")
        old = (game / "_compiled" / source).read_bytes()
        new = overrides[rel] if overrides and rel in overrides else (mods / rel).read_bytes()
        ops = [(1, new)] if rel.startswith(AUDIO) else delta(old, new)
        assert apply(old, ops) == new
        for op in ops:
            if op[0] == 0:
                body += struct.pack("<BQI", 0, op[1], op[2])
            else:
                body += struct.pack("<BI", 1, len(op[1])) + op[1]
        body += b"\x02"
        literal = sum(len(op[1]) for op in ops if op[0] == 1)
        files.append({"path": rel, **({"source": source} if source != rel else {}),
                      "source_sha256": hashlib.sha256(old).hexdigest(),
                      "target_sha256": hashlib.sha256(new).hexdigest(), "target_size": len(new)})
        if say:
            say(f"{rel}: {len(ops)} steps, {literal} new bytes of {len(new)}")
    header = json.dumps({"name": name, "files": files}).encode()
    return b"NHLRPAK1" + struct.pack("<I", len(header)) + header + body


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game", required=True, help="the game folder (holds _compiled and _mods)")
    ap.add_argument("--name", required=True, help="the pack's name shown in the launcher")
    ap.add_argument("--out", required=True)
    ap.add_argument("--expansion", action="store_true", help="include the community ECHL and NCAA release")
    args = ap.parse_args()
    game = pathlib.Path(args.game)
    rels = [r for r in mod_files(game) if not r.startswith(MEDIA)]
    overrides = {}
    if args.expansion:
        import expansion
        overrides = expansion.roster_files(game)
        rels = sorted(set(rels) | overrides.keys())
    data = build(game, rels, args.name, overrides=overrides)
    pathlib.Path(args.out).write_bytes(data)
    print(f"wrote {args.out} ({len(data)} bytes)")


if __name__ == "__main__":
    main()
