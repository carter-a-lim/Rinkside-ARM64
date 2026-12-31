"""The menu pictures in <game>/_mods/fe/ion/artassets (tools/content/art_x360.py), the 3D
textures in <game>/_mods/rendering (tools/content/looks_x360.py) and audio in
<game>/_mods/audio (music_pack.py for music and loadloops, womens_commentary.py
for audio-speech) as picture packs: chunks, each a roster-pack-format pack (tools/content/roster_pack.py)
of the files of one kind and id range (the jerseys, pants and socks: of one kind and team),
and an index. Launchers download the
chunks they don't have yet (launcher/core/src/packs.rs, sync_art_packs), so a
new player's photo costs one small chunk, not every picture again.

    python tools/content/art_pack.py --game "<...>/NHL Legacy/game" --out out/art

    <out>/index.json         {"chunks": [{"name", "file", "sha256", "size", "files"}]}
    <out>/<name>-<sha12>.nhlpack     and a .gz copy (the server serves it to launchers)

The server serves them at /updates/art/ (tools/deploy/publish_rosters.ps1).

Options a player can pick in the launcher (the 2026-27 jerseys, tools/content/jerseys_x360.py)
are packs of their own, listed in <out>/option-<name>.json: --option jerseys2627=<dir>
packs the files under <dir> (rendering/, fe/ion/artassets/). Each option chunk takes the place of the regular chunk it
shares files with ("3d-jersey-010" -> "jerseys2627-3d-jersey-010", named in "replaces"), holding that chunk's
files with the option's over them. Launchers that know no options read index.json only.
"""
import argparse
import gzip
import hashlib
import json
import pathlib
import re
import subprocess

import roster_pack
import womens_commentary

PORTRAITS_PER_CHUNK = 400


def chunk_of(rel):
    """The chunk a picture file belongs to: portraits by id range, the jerseys, pants and
    socks by team (<kind>_<n>_<team>_<n>[_cm].rx2: texlib_1_10_0, sock_1_10_0_cm, the
    2026-27 name masks name_1_10_0_cm; a jersey edit then costs a player one team's
    textures, not every team's), logos and other 3D textures (ice) by kind."""
    m = re.fullmatch(r"fe/ion/artassets/(playerheads(?:small)?)/[^/]+/p(\d+)\.big", rel)
    if m:
        return f"{m.group(1)}-{int(m.group(2)) // PORTRAITS_PER_CHUNK:03d}"
    m = re.fullmatch(r"rendering/(jersey|pant|sock)/[a-z]+_\d+_(\d+)(?:_\d+)*(?:_[a-z]+)?\.rx2", rel)
    if m:
        return f"3d-{m.group(1)}-{int(m.group(2)):03d}"
    if rel.startswith("rendering/"):
        return f"3d-{rel.split('/')[1]}"
    if rel.startswith("audio/music/"):
        return "music"  # the soundtrack bank (tools/content/music_pack.py), one chunk: its files go together
    if rel.startswith("audio/sfx/loadloop"):
        return "loadloops"
    if rel.startswith("audio/"):
        return "audio-" + rel.split("/")[1]
    return rel.split("/")[3]  # the art kind's folder (teamlogos, teamlogossmall, ...)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--game", required=True, help="the game folder (holds _compiled and _mods)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--option", action="append", default=[], metavar="NAME=DIR",
                    help="an option's files (under DIR as under _mods), packed apart (option-NAME.json)")
    ap.add_argument("--require-commentary", action="store_true",
                    help="fail on a release staging folder without the English commentary inputs")
    ap.add_argument("--decoder", help="path to vgmstream-cli with MPEG support")
    ap.add_argument("--recordings", type=pathlib.Path, help="replacement WAVs named by sample ID")
    ap.add_argument("--expansion", action="store_true", help="include the community ECHL and NCAA release")
    args = ap.parse_args()
    game, out = pathlib.Path(args.game), pathlib.Path(args.out)
    # Full releases always rebuild the bank before enumerating _mods or
    # deleting previous chunks. Allow art-only fixtures with no speech data.
    audio = game / "_compiled/audio"
    if (args.require_commentary or args.recordings or args.decoder
            or (audio / "speech/pbp_eng_samples.sbr").exists()
            or (audio / "speech/pbp_eng_samples.sbs").exists()
            or (audio / "context/pbp_eng_contexteventsubscr.bin").exists()):
        try:
            womens_commentary.build(game, decoder=args.decoder, recordings=args.recordings)
        except (OSError, ValueError, subprocess.SubprocessError) as error:
            raise SystemExit(f"English commentary generation failed: {error}") from error

    out.mkdir(parents=True, exist_ok=True)
    # Also an option a previous run packed: published, it would list chunks no longer here.
    for old in [*out.glob("*.nhlpack*"), *out.glob("option-*.json")]:
        old.unlink()
    chunks = {}
    for rel in roster_pack.mod_files(game):
        if rel.startswith(roster_pack.MEDIA):
            chunks.setdefault(chunk_of(rel), []).append(rel)
    index, total = [], 0
    for name in sorted(chunks):
        data = roster_pack.build(game, chunks[name], name, say=None)
        file, sha = write_chunk(out, name, data)
        index.append({"name": name, "file": file, "sha256": sha, "size": len(data), "files": len(chunks[name])})
        total += len(data)
    if args.expansion:
        import expansion
        for name, data, count in expansion.art_chunks(game):
            file, sha = write_chunk(out, name, data)
            index.append({"name": name, "file": file, "sha256": sha, "size": len(data), "files": count})
            total += len(data)
    (out / "index.json").write_text(json.dumps({"chunks": index}, indent=1))
    print(f"{len(index)} picture packs, {sum(c['files'] for c in index)} files, {total // 1024 // 1024} MB "
          f"(the largest {max((c['size'] for c in index), default=0) // 1024 // 1024} MB) -> {out}")
    for option in args.option:
        name, _, folder = option.partition("=")
        if not re.fullmatch(r"[a-z0-9]+", name) or not folder:
            ap.error(f"--option {option}: give NAME=DIR, NAME in lower-case letters and digits")
        write_option(game, out, name, pathlib.Path(folder), chunks)


def write_chunk(out, name, data):
    """Writes a chunk and its .gz copy: (file name, sha256)."""
    sha = hashlib.sha256(data).hexdigest()
    file = f"{name}-{sha[:12]}.nhlpack"
    (out / file).write_bytes(data)
    (out / f"{file}.gz").write_bytes(gzip.compress(data, 6, mtime=0))
    return file, sha


def write_option(game, out, name, folder, chunks):
    """The option `name`'s packs and its list, option-<name>.json. A file both have comes from
    the option; the regular chunk's other files are kept (from <game>/_mods)."""
    import tempfile
    mine = {}
    for p in sorted(folder.rglob("*")):
        if p.is_file():
            rel = p.relative_to(folder).as_posix()
            mine.setdefault(chunk_of(rel), []).append(rel)
    listing, total = [], 0
    with tempfile.TemporaryDirectory() as tmp:
        merged = pathlib.Path(tmp)
        for base in sorted(mine):
            rels = sorted(set(chunks.get(base, [])) | set(mine[base]))
            for rel in rels:
                src = folder / rel if rel in mine[base] else game / "_mods" / rel
                (merged / rel).parent.mkdir(parents=True, exist_ok=True)
                (merged / rel).write_bytes(src.read_bytes())
            chunk = f"{name}-{base}"
            data = roster_pack.build(game, rels, chunk, say=None, mods=merged)
            file, sha = write_chunk(out, chunk, data)
            listing.append({"name": chunk, "file": file, "sha256": sha, "size": len(data), "files": len(rels)})
            total += len(data)
    (out / f"option-{name}.json").write_text(json.dumps({"chunks": listing, "replaces": sorted(mine)}, indent=1))
    print(f"option {name}: {len(listing)} packs, {sum(c['files'] for c in listing)} files, "
          f"{total // 1024 // 1024} MB, in place of {', '.join(sorted(mine))}")


if __name__ == "__main__":
    main()
