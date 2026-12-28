"""Verify one private OTP match with a cached guest and a downloading guest.

Collect all logs on the same clock. See Private roster saves in client-online.md.
"""
import argparse
from datetime import datetime
import json
from pathlib import Path
import re

from private_roster_match import check


def events(path, pattern):
    pattern = re.compile(pattern)
    with path.open(errors="replace") as log:
        for line in log:
            match = pattern.search(line)
            if match:
                stamp = line[1:line.index("]")] if line.startswith("[") else line[:23]
                yield datetime.strptime(stamp, "%Y-%m-%d %H:%M:%S.%f"), match


def first(path, pattern, after=None):
    for stamp, _ in events(path, pattern):
        if after is None or stamp > after:
            return stamp
    raise ValueError(f"{path.name} missing event {pattern} after {after}")


def verify(folder):
    host, cache, guest, blaze, inputs = [
        folder / f"{name}.log" for name in ("host", "cache", "guest", "blaze", "inputs")
    ]
    changes = list(events(blaze, r"game (\d+) pending roster loads: (\d+)"))
    pending = [int(m[2]) for _, m in changes]
    if pending != [1, 2, 1, 0] or len({m[1] for _, m in changes}) != 1:
        raise ValueError(f"Expected two overlapping reservations for one game, saw {pending}")
    held, both, one, clear = [t for t, _ in changes]
    locked = first(host, "lobby start blocked on invite acceptance")
    unlocked = first(host, "lobby start released", locked)
    cached = first(cache, "Custom roster loaded")
    received = first(guest, r"verified \d+ bytes direct from host")
    opened = first(guest, "opening native roster save list")
    closed = first(guest, "leaving roster save list")
    loaded = first(guest, "Custom roster loaded")
    if not locked <= held <= both <= cached <= one < received <= opened < closed <= loaded <= clear <= unlocked:
        raise ValueError("The start lock did not cover transfer, save list and both guests loading")
    if any(events(cache, "opening native roster save list|bytes direct from host")):
        raise ValueError("The local guest downloaded or was prompted to save")
    advance = first(blaze, r"<- req: .*GameManager::advanceGameState", held)
    if advance < unlocked:
        raise ValueError("Host tried to advance the game on Blaze before the host unlocked")
    attempts = {}
    for label, start, end in (("downloading", one, received), ("save_list", opened, closed),
                              ("joining", closed, clear)):
        presses = [m[1] for t, m in events(inputs, r" host (a|start)$") if start < t < end]
        if "start" not in presses:
            raise ValueError(f"No host Start press during {label}")
        attempts[label] = presses
    game_id = changes[0][1].group(1)
    slots = set()
    players = None
    for path in (host, cache, guest):
        if first(path, "RequestReady_Async") < clear or first(path, "OnStartGameSuccess") < unlocked:
            raise ValueError(f"{path.name} advanced too soon")
        picks = {m[1] for _, m in events(path, r"\[lineup\] pick: (.+) \S+ \(row ")}
        if len(picks) != 3 or (players is not None and players != picks):
            raise ValueError(f"{path.name} expected the same three players, saw {picks}")
        players = picks
        identities = {(m[1], m[2]) for _, m in events(path, r"\[match-roster\] game id (\d+) slot (\d+) ")}
        if len(identities) != 1:
            raise ValueError(f"{path.name} missing or inconsistent in-game identity")
        match_id, slot = identities.pop()
        if match_id != game_id or slot in slots:
            raise ValueError(f"{path.name} different game or duplicate player slot")
        slots.add(slot)
    local = check(host, cache, "local")
    direct = check(host, guest, "direct")
    if not direct.get("matching_lineups") or local.get("matching_lineups") != direct["matching_lineups"]:
        raise ValueError("All three clients must report the same Team Play lineups")
    lineups = direct["matching_lineups"]
    names = [name.strip() for team in lineups for name in re.split(r"\s+\d+:", team)[2:]]
    expected = folder / "expected.json"
    if expected.exists() and names != json.loads(expected.read_text()):
        raise ValueError("The in-game names did not match the test roster in order")
    return dict(pending=pending, blocked_seconds=round((unlocked - locked).total_seconds(), 3),
                start_attempts=attempts, guest_sources=[local["source"], direct["source"]],
                bytes=direct["bytes"], version=direct["version"], match_load_stage=direct["match_load_stage"],
                players=sorted(players), matching_names=len(names), matching_lineups=lineups)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    print(json.dumps(verify(parser.parse_args().folder), indent=2))
