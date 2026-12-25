#!/usr/bin/env python3
"""Lines up the sync traces of one Team Play match and shows where the copies parted.

Each player's game uploads its trace to the match server (online/client/diagnostics/desync_trace.cpp,
POST /api/desync -> reports/desync/<time>-<user>.bin). Give the traces of one match:

    python tools/analysis/desync_compare.py reports/desync/20261102-0358*.bin
    python tools/analysis/desync_compare.py --near "2026-11-02 03:58" reports/desync/   # group by start time
    python tools/analysis/desync_compare.py --game 7754 reports/desync/                  # by Blaze game id (v2)

Version 2 traces (0.33.4+) also carry each copy's identity: the Blaze game id, its slot, the
input record index it started at, its release, each object's height scale (who is behind it)
and both teams' team data (players, lines, ratings). Those are compared first ("IDENTITY"):
copies that put different players behind the same objects part there, before any physics.

For each game time recorded by every trace, the copies are grouped by sync state; at the
first game time where they disagree, every object whose bytes differ is listed with the
differing 32-bit words (as big-endian u32 and float), majority value first, and the same for
the record before (still in step) so the change can be followed.
"""

from __future__ import annotations

import argparse
import datetime as dt
import pathlib
import struct
import sys
from collections import Counter, defaultdict

MAGIC = b"NHLDSY1\0"
HEADER = "<IIIqI"
# The game's snapshot is 41 x 256 bytes; the sizes come from a player's upload, so a bad one
# must not allocate gigabytes.
MAX_SNAPSHOT = 1 << 20
# Body words that are heap pointers (online/client/diagnostics/trajectory_body.h: +0x10, +0xC0 the owning object):
# they differ on every copy and are not game state.
BODY_POINTERS = {0x10 // 4, 0xC0 // 4}
# Team data words that differ between copies of one in-step match (rig 2026-12-14, two copies):
# +1228 0xEA60 on the local human's team only, +38032 0x87B8 on the session host only, +38508 a heap
# pointer. +72 (a GM Connected match, 2026-12-21) looks like a handle or pointer, too. Shown, but not counted as a
# difference.
TEAM_PER_COPY = {72, 76, 1228, 38032, 38504, 38508}


def game_id(path: pathlib.Path) -> int | None:
    """A v2 trace's Blaze game id from its header alone (None for v1 or a bad file)."""
    with open(path, "rb") as f:
        head = f.read(8 + struct.calcsize(HEADER) + 4 + 8)
    if len(head) < len(MAGIC) + struct.calcsize(HEADER) + 12 or not head.startswith(MAGIC):
        return None
    if struct.unpack_from(HEADER, head, 8)[0] != 2:
        return None
    return struct.unpack_from("<Q", head, 8 + struct.calcsize(HEADER) + 4)[0]


def decode(data: bytes, pos: int, out: bytearray) -> int:
    """XORs one encoded block ({u32 size, runs}) into `out`; returns the position after it."""
    (enc,) = struct.unpack_from("<I", data, pos)
    pos += 4
    end, i = pos + enc, 0
    while pos < end:
        zeros, lits = struct.unpack_from("<HH", data, pos)
        pos += 4
        i += zeros
        if i + lits > len(out):
            raise ValueError("encoded run past the block")
        for k in range(lits):
            out[i + k] ^= data[pos + k]
        i += lits
        pos += lits
    return pos


class Identity:
    """The v2 identity block (online/client/diagnostics/desync_trace.cpp)."""

    def __init__(self, data: bytes, pos: int, size: int):
        end = pos + size
        self.game, self.port, self.slot, self.flags, self.at_record, self.index, n = struct.unpack_from(
            "<QHBBIIB", data, pos)
        pos += 21
        self.release = data[pos:pos + n].decode("utf-8", "replace")
        pos += n
        (count,) = struct.unpack_from("<I", data, pos)
        pos += 4
        if count > 64:
            raise ValueError(f"{count} heights")
        self.heights = list(struct.unpack_from(f"<{count}I", data, pos))
        pos += 4 * count
        (team_bytes,) = struct.unpack_from("<I", data, pos)
        pos += 4
        if team_bytes > 1 << 20:
            raise ValueError(f"team data {team_bytes} bytes")
        self.teams = []
        for _ in range(2):
            block = bytearray(team_bytes)
            pos = decode(data, pos, block)
            self.teams.append(bytes(block))
        if pos != end:
            raise ValueError(f"identity block: {end - pos} bytes left over")

    @property
    def have_teams(self) -> bool:
        return bool(self.flags & 1)


def started(path: pathlib.Path) -> dt.datetime | None:
    """A trace's start time from its header alone, None when it has none."""
    with open(path, "rb") as f:
        head = f.read(8 + struct.calcsize(HEADER))
    if len(head) < 8 + struct.calcsize(HEADER) or not head.startswith(MAGIC):
        return None
    try:
        return dt.datetime.fromtimestamp(struct.unpack_from(HEADER, head, 8)[3] / 1000, dt.timezone.utc)
    except (ValueError, OverflowError, OSError):
        return None


class Trace:
    def __init__(self, path: pathlib.Path):
        self.path = path
        self.name = path.stem.split("-", 2)[-1]
        data = path.read_bytes()
        if not data.startswith(MAGIC):
            raise ValueError(f"{path}: not a sync trace")
        version, self.count, self.size, self.first_ms, records = struct.unpack_from(HEADER, data, 8)
        if version not in (1, 2):
            raise ValueError(f"{path}: version {version}")
        if self.count * self.size > MAX_SNAPSHOT:
            raise ValueError(f"{path}: {self.count} objects of {self.size} bytes")
        self.start()  # a start time out of range fails here, not in the middle of the report
        pos = 8 + struct.calcsize(HEADER)
        self.identity: Identity | None = None
        if version >= 2:
            (size,) = struct.unpack_from("<I", data, pos)
            pos += 4
            if size:
                self.identity = Identity(data, pos, size)
            pos += size
        snap = bytearray(self.count * self.size)
        self.records: dict[int, dict] = {}
        for _ in range(records):
            time, state, tag, gate, short = struct.unpack_from("<IIBBh", data, pos)
            pos += 12
            index = None
            if version >= 2:
                (index,) = struct.unpack_from("<I", data, pos)
                pos += 4
            bodies = struct.unpack_from(f"<{self.count}I", data, pos)
            pos += 4 * self.count
            pos = decode(data, pos, snap)
            # gate (0.23.5+): low nibble = sim reads with human input gated by a cut-in camera since
            # the previous record, high nibble = reads where the copy's own camera said otherwise.
            self.records[time] = {"state": state, "tag": tag, "gate": gate, "short": short, "bodies": bodies,
                                  "index": index, "bytes": bytes(snap)}

    def start(self) -> dt.datetime:
        return dt.datetime.fromtimestamp(self.first_ms / 1000, dt.timezone.utc)


def words(b: bytes, obj: int, size: int) -> list[int]:
    return list(struct.unpack_from(f">{size // 4}I", b, obj * size))


def as_float(u: int) -> float:
    return struct.unpack(">f", struct.pack(">I", u))[0]


def noise(per: dict[str, list[int]], w: int) -> bool:
    """A word that differs on every copy (a per-copy pointer or stale heap bytes), not game state."""
    return w in BODY_POINTERS or (len(per) >= 3 and len({p[w] for p in per.values()}) == len(per))


def split_words(traces: list[Trace], time: int) -> int:
    t0 = traces[0]
    recs = [t.records[time]["bytes"] for t in traces]
    n = 0
    for obj in range(t0.count):
        per = {t.name: words(r, obj, t0.size) for t, r in zip(traces, recs)}
        n += sum(1 for w in range(t0.size // 4) if len({p[w] for p in per.values()}) > 1 and not noise(per, w))
    return n


def show_gates(traces: list[Trace], times: list[int]) -> None:
    if not any(t.records[x]["gate"] for t in traces for x in times):
        return
    print("  cut-in gate (gated/camera-disagreed reads since the record before):")
    for x in times:
        print(f"    {x:6d}: " + "  ".join(f"{t.name}={t.records[x]['gate'] & 15}/{t.records[x]['gate'] >> 4}" for t in traces))


def show_record(traces: list[Trace], time: int, majority: set[str]) -> None:
    t0 = traces[0]
    recs = {t.name: t.records[time] for t in traces}
    for obj in range(t0.count):
        per = {n: words(r["bytes"], obj, t0.size) for n, r in recs.items()}
        diffs = [w for w in range(t0.size // 4) if len({p[w] for p in per.values()}) > 1 and not noise(per, w)]
        if not diffs:
            continue
        label = "puck" if obj == 0 else f"object {obj - 1}"
        print(f"  {label} (body {recs[t0.name]['bodies'][obj]:08X}): {len(diffs)} word(s) differ")
        for w in diffs[:24]:
            vals = Counter(p[w] for p in per.values())
            cells = []
            for v, _ in vals.most_common():
                who = ",".join(n for n, p in per.items() if p[w] == v)
                cells.append(f"{v:08X} ({as_float(v):.9g}) [{who}]")
            print(f"    +{4 * w:3d}: " + "  |  ".join(cells))
    shorts = {n: r["short"] for n, r in recs.items()}
    if len(set(shorts.values())) > 1:
        print(f"  short: {shorts}")


def show_identity(traces: list[Trace]) -> None:
    """Who each copy was and who it put behind each object (v2 traces)."""
    ids = [(t, t.identity) for t in traces if t.identity]
    if not ids:
        return
    print("\nIDENTITY")
    for t, i in ids:
        first = t.records[min(t.records)] if t.records else {}
        print(f"  {t.name}: game {i.game} slot {i.slot} relay port {i.port} release '{i.release or 'dev'}' "
              f"record index {i.index} (taken before trace record {i.at_record}; first record's index "
              f"{first.get('index')})")
    if len(ids) < 2:
        return
    games = {i.game for _, i in ids}
    if len(games) > 1:
        print(f"  NOT ONE MATCH: game ids {sorted(games)}")
    # Heights: the player behind each object, by his own height getter.
    rows = []
    for obj in range(max(len(i.heights) for _, i in ids)):
        per = {t.name: (i.heights[obj] if obj < len(i.heights) else 0) for t, i in ids}
        if len(set(per.values())) > 1:
            cells = []
            for v, _ in Counter(per.values()).most_common():
                who = ",".join(n for n, x in per.items() if x == v)
                cells.append(f"{as_float(v) * 73 if v else 0:.1f}in [{who}]")
            rows.append(f"    object {obj:2d}: " + "  |  ".join(cells))
    print(f"  heights (player behind each object): {len(rows)} object(s) differ")
    for r in rows:
        print(r)
    # Team data: the bytes each copy plays both teams with.
    for team in range(2):
        have = [(t, i) for t, i in ids if i.have_teams]
        if len(have) < 2:
            print(f"  team {team} data: read on {len(have)} copy/copies only")
            continue
        def masked(b: bytes) -> bytes:
            m = bytearray(b)
            for k in TEAM_PER_COPY:
                m[k:k + 4] = b"\0\0\0\0"
            return bytes(m)

        per_copy = "  ".join(f"+{k}: " + ",".join(f"{t.name}={i.teams[team][k:k + 4].hex()}" for t, i in have)
                             for k in sorted(TEAM_PER_COPY))
        blocks = {t.name: masked(i.teams[team]) for t, i in have}
        groups = defaultdict(list)
        for n, b in blocks.items():
            groups[b].append(n)
        if len(groups) == 1:
            print(f"  team {team} data: identical on all {len(have)} copies (per-copy words {per_copy})")
            continue
        ranked = sorted(groups.items(), key=lambda g: -len(g[1]))
        base = ranked[0][0]
        print(f"  team {team} data: {len(groups)} versions; majority {ranked[0][1]}")
        for other, names in ranked[1:]:
            offs = [k for k in range(0, len(base), 4) if base[k:k + 4] != other[k:k + 4]]
            # Runs of differing words, so a whole player record shows as one range.
            runs, start, last = [], None, None
            for k in offs:
                if start is None or k != last + 4:
                    if start is not None:
                        runs.append((start, last + 4))
                    start = k
                last = k
            if start is not None:
                runs.append((start, last + 4))
            print(f"    {names}: {len(offs)} word(s) differ in {len(runs)} range(s)")
            for a, b in runs[:16]:
                print(f"      +{a:5d}..+{b:5d}: {base[a:min(b, a + 16)].hex()} vs {other[a:min(b, a + 16)].hex()}")


def compare(traces: list[Trace]) -> None:
    for t in traces:
        times = sorted(t.records)
        print(f"{t.name}: {len(times)} records, game time {times[0]}..{times[-1]}, started {t.start():%Y-%m-%d %H:%M:%S} UTC")
    show_identity(traces)
    common = sorted(set.intersection(*(set(t.records) for t in traces)))
    if not common:
        print("no game time in common")
        return
    split = next((x for x in common if split_words(traces, x)), None)
    if split is not None:
        i = common.index(split)
        print(f"\nBYTES PART at game time {split} (the sync value may only show it later):")
        show_record(traces, split, set())
        show_gates(traces, common[max(0, i - 3):i + 1])
    prev = None
    for time in common:
        groups = defaultdict(list)
        for t in traces:
            groups[t.records[time]["state"]].append(t.name)
        if len(groups) == 1:
            prev = time
            continue
        ranked = sorted(groups.items(), key=lambda g: -len(g[1]))
        print(f"\nFIRST DIFFERENCE at game time {time}: " +
              "  ".join(f"{s:08X} {names}" for s, names in ranked))
        idx = {t.name: t.records[time]["index"] for t in traces if t.records[time]["index"] is not None}
        if idx:
            print(f"input record index at that record: {idx}")
        if prev is not None:
            print(f"\nlast record in step (game time {prev}), bytes that already differ:")
            show_record(traces, prev, set(ranked[0][1]))
        print(f"\ngame time {time}:")
        show_record(traces, time, set(ranked[0][1]))
        later = [x for x in common if x > time]
        back = next((x for x in later if len({t.records[x]["state"] for t in traces}) == 1), None)
        print(f"\nback in step: {'at game time ' + str(back) if back is not None else 'never (within the traces)'}")
        return
    print(f"in step at all {len(common)} common records")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("paths", nargs="+", type=pathlib.Path)
    ap.add_argument("--near", help="UTC 'YYYY-MM-DD HH:MM': keep the traces of a match that started within 2 min")
    ap.add_argument("--game", type=int, help="keep the v2 traces of this Blaze game id")
    a = ap.parse_args()
    files = [f for p in a.paths for f in (sorted(p.glob("*.bin")) if p.is_dir() else [p])]
    if a.game is not None:
        files = [f for f in files if game_id(f) == a.game]
    if a.near:  # on the headers: only the match's traces are read whole
        at = dt.datetime.strptime(a.near, "%Y-%m-%d %H:%M").replace(tzinfo=dt.timezone.utc)
        files = [f for f in files if (s := started(f)) and abs((s - at).total_seconds()) <= 120]
    traces = []
    for f in files:
        try:
            traces.append(Trace(f))
        except (ValueError, OverflowError, OSError, struct.error, IndexError, MemoryError) as e:
            print(f"skipped {f}: {e}", file=sys.stderr)
    if len(traces) < 2:
        print("need two traces or more of the same match", file=sys.stderr)
        return 1
    compare(traces)
    return 0


if __name__ == "__main__":
    sys.exit(main())
