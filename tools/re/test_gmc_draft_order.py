"""Check the generated GM Connected Draft Order movie after a client launch."""
import argparse
from pathlib import Path

from frontend_asset_probe import unpack
from test_branding_assets import entries


def check_draft_order(game, cache):
    relative = "fe/ion/game/screens/mud/mudlegacydraftorder.big"
    original = entries(game / "_compiled" / relative)
    overlay = entries(cache / "generated" / relative)
    assert original.keys() == overlay.keys()
    for name in original.keys() - {"0"}:
        assert original[name] == overlay[name], (relative, name)
    before, after = unpack(original["0"]), unpack(overlay["0"])
    # MAX_TEAMS_PER_PANEL controls the row count and the right panel's rank offset.
    limit = bytes.fromhex("b901a23ab50f4f")
    assert before.count(limit) == 1 and after == before.replace(limit, bytes.fromhex("b901a23ab5104f"))
    print("PASS:", relative, "two 16-pick panels")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game-root", required=True, type=Path)
    parser.add_argument("--cache-root", required=True, type=Path)
    args = parser.parse_args()
    check_draft_order(args.game_root, args.cache_root)
