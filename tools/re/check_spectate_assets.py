"""Checks the spectating movies the game wrote at launch (online/client/spectating/spectate_ui_assets.inc).

    python tools/re/check_spectate_assets.py <generated overlay root>

The root is where shared/frontend/branding_assets.cpp writes (the folder that holds fe/ion/...).
For each patched movie: the appended block is found by the names it must use, disassembles
with tools/re/apt_disasm.py without an unknown opcode, ends with End, and uses the names it
must. Exit status 1 on a failure. Read-only.
"""
import argparse
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from apt_disasm import Apt, big_entries  # noqa: E402

EXPECT = {
    "fe/ion/online/screens/matchmaking/gamebrowser.big": ["rsCanJoin0", "RS_SPECTATE", "RS_GB_LIVE", "RS_GB_MIDGAME"],
    "fe/ion/game/overlays/overlay_0.big": ["rsSpecHud", "rshud.swf"],
    "fe/ion/game/overlays/overlay_27.big": ["rsSpecHud", "rsstate.swf"],
    "fe/ion/game/menus/onlinepauselimited.big": ["rsCb0", "RS_CAMERA", "RS_STOP_SPECTATING", "RS_N_WATCHING", "RS_FORFEIT", "gMenuLoadedCb"],
    "fe/ion/game/menus/offlinepause.big": ["rsCb0", "RS_CAMERA", "RS_STOP_SPECTATING", "RS_N_WATCHING", "RS_FORFEIT", "gMenuLoadedCb"],
    "fe/ion/external/ion_online/main/zoneonlinemain.big": ["rsZoneTimer", "Joining game session...", "removeCriticalSection"],
    "fe/ion/game/rinkside/rsstate.big": ["rsSpec", "watchers"],
}


def check(path, names):
    e = big_entries(path)
    apt = Apt(e["0"], e["1"])
    apt.walk()
    for ptr, owner in reversed(apt.blocks):  # the appended block is the last item
        apt.pool = None
        out = []
        apt.disasm(ptr, out)
        text = "\n".join(out)
        if not all(n in text for n in names):
            continue
        bad = [line for line in out if any(m in line for m in (" op", "<pool", "<const", "<bad"))]
        if bad:
            return f"undecodable: {bad[:3]}"
        # EA's named call 0xB1 left no result in this game: the next SetMember read past the
        # stack and the copy crashed at boot. The game's own movies never use it.
        unused = [line for line in out if line.split()[1:2] == ["CallNamedFunction"]]
        if unused:
            return f"uses an op the game's movies never use: {unused[:2]}"
        if out[-1].split()[1] != "End":
            return "block does not end with End"
        return None
    return f"no block with {names}"


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("root", type=pathlib.Path)
    a = ap.parse_args()
    failed = 0
    for rel, names in EXPECT.items():
        path = a.root / rel
        problem = "missing" if not path.exists() else check(path, names)
        print(f"{'FAIL' if problem else 'ok  '} {rel}" + (f": {problem}" if problem else ""))
        failed += bool(problem)
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
