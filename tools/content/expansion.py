"""Build the December community roster and expansion patches without modifying the game."""
import argparse
import hashlib
import json
import lzma
from pathlib import Path
import struct
import zlib

import roster_xbox

DATA = Path(__file__).with_name("data") / "expansion"
DB = "db/nhlng.db"


def sha(data):
    return hashlib.sha256(data).hexdigest()


def tables(db):
    if db[:5] != b"DB\x00\x08\x01" or struct.unpack_from(">I", db, 8)[0] != len(db):
        raise ValueError("Expected an Xbox 360 database")
    count = struct.unpack_from(">I", db, 16)[0]
    end = 24 + 8 * count
    return {tag: end + offset for tag, offset in struct.iter_unpack(">4sI", db[24:end])}


def merge(base, save):
    """Replace live roster rows, keeping the release DB's allocations and career tables."""
    roster_xbox.check(save)
    raw = zlib.decompress(save[48:])
    if raw[-4:] != b"\xdb" * 4 or len(raw) != len(save) - 44:
        raise ValueError("Expected a v4 community roster")
    roster = raw[:-4]
    game = bytearray(base)
    targets = tables(game)
    source = tables(roster)
    if len(source) != 39 or source.keys() - targets.keys():
        raise ValueError("Expected all 39 roster tables in the release database")
    for tag, src in source.items():
        dst = targets[tag]
        size = struct.unpack_from(">I", roster, src + 8)[0]
        count, deleted = struct.unpack_from(">HH", roster, src + 22)
        capacity, used, holes = struct.unpack_from(">HHH", game, dst + 20)
        fields = 40 + roster[src + 28] * 16
        if (deleted or holes or used > count or count > capacity or game[dst + 29]
                or roster[src + 8:src + 12] != game[dst + 8:dst + 12]
                or roster[src + 28] != game[dst + 28]
                or roster[src + 40:src + fields] != game[dst + 40:dst + fields]):
            raise ValueError(f"Incompatible release table {tag!r}")
        struct.pack_into(">H", game, dst + 22, count)
        rows = roster[src + fields:src + fields + count * size]
        game[dst + fields:dst + fields + count * size] = rows

    # Each table's first word covers the preceding block, including the directory.
    def crc(offset, data):
        struct.pack_into(">I", game, offset, roster_xbox.crc32_bzip2(data) ^ 0xffffffff)

    previous = 24
    for start in sorted(targets.values()):
        crc(start, game[previous:start])
        crc(start + 36, game[start + 4:start + 36])
        previous = start + 40
    crc(len(game) - 4, game[previous:-4])
    return bytes(game)


def unpack(game, data):
    """Read the launcher's NHLRPAK1 COPY/DATA format against local originals."""
    magic, length = struct.unpack_from("<8sI", data)
    if magic != b"NHLRPAK1":
        raise ValueError("Invalid expansion patch")
    pos = 12 + length
    for entry in json.loads(data[12:pos])["files"]:
        path = entry["path"]
        root = (game / "_compiled").resolve()
        donor = (root / entry.get("source", path)).resolve()
        if root not in donor.parents:
            raise ValueError(f"Invalid original for {path}")
        old = donor.read_bytes()
        if sha(old) != entry["source_sha256"]:
            raise ValueError(f"Wrong original for {path}")
        out = bytearray()
        while data[pos] != 2:
            if data[pos] == 0:
                offset, length = struct.unpack_from("<QI", data, pos + 1)
                out += old[offset:offset + length]
                pos += 13
            elif data[pos] == 1:
                length = struct.unpack_from("<I", data, pos + 1)[0]
                pos += 5
                out += data[pos:pos + length]
                pos += length
            else:
                raise ValueError(f"Invalid patch opcode for {path}")
        pos += 1
        if len(out) != entry["target_size"] or sha(out) != entry["target_sha256"]:
            raise ValueError(f"Corrupt expansion file {path}")
        yield path, bytes(out)
    if pos != len(data):
        raise ValueError("Unexpected trailing patch bytes")


def roster_files(game):
    mods = game / "_mods"
    index = json.loads((DATA / "index.json").read_bytes())
    for rel, expected in index["base"].items():
        path = mods / rel
        if (sha(path.read_bytes()) if path.exists() else None) != expected:
            raise ValueError(f"Expected the {index['date']} release input for {rel}")
    result = dict(unpack(game, lzma.decompress((DATA / "menus.nhlpack.xz").read_bytes())))
    if set(result) != index["base"].keys() - {"db/nhlng-meta.xml"}:
        raise ValueError("Missing expansion menus")
    result[DB] = merge((mods / DB).read_bytes(), (DATA / "all_leagues.SYS-DATA").read_bytes())
    return result


def art_chunks(game):
    seen = set()
    for name, digest in json.loads((DATA / "index.json").read_bytes())["art"].items():
        compressed = (DATA / (name + ".nhlpack.xz")).read_bytes()
        if sha(compressed) != digest:
            raise ValueError(f"Damaged art chunk {name}")
        data = lzma.decompress(compressed)
        count = 0
        for path, image in unpack(game, data):
            if path in seen or not path.startswith(("fe/ion/artassets/", "rendering/")):
                raise ValueError(f"Unexpected expansion art path {path}")
            seen.add(path)
            existing = game / "_mods" / path
            if existing.exists():
                raise ValueError(f"Art already staged at {path}. Use the unexpanded release inputs.")
            count += 1
        yield name, data, count


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", type=Path, required=True)
    game = parser.parse_args().game
    files = roster_files(game)
    print(f"Rebuilt {len(files)} roster and menu files in memory")
    print(f"Verified {sum(n for _, _, n in art_chunks(game))} art files")
