"""The HUT store's pack pictures for the website's Packs page, from the game's own files.

The store (storefront.big getPackBackPath, getPackFrontPath) draws a pack as its wrapper, packs_backgrounds_<ArtId>, with a
random packs_players_<0-9> over it. Both are 256x512 pictures whose pack is the top left corner.

    python tools/content/hut_pack_art.py --game "<the game folder>"     (writes online/matchserver/web/packs)
"""
import argparse
import pathlib

import art_x360

PACK = (0, 0, 162, 266)

parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument("--game", required=True, type=pathlib.Path)
parser.add_argument("--out", type=pathlib.Path, default=pathlib.Path(__file__).parents[2] / "online/matchserver/web/packs")
args = parser.parse_args()
args.out.mkdir(parents=True, exist_ok=True)
for kind, name, count in (("backgrounds", "wrapper", 7), ("players", "player", 10)):
    for n in range(count):
        art = args.game / art_x360.ART.replace("fe/", "_compiled/fe/") / f"cards/packs_{kind}/packs_{kind}_{n}.big"
        art_x360.pixels(art.read_bytes()).crop(PACK).save(args.out / f"{name}-{n}.webp", quality=88)
print(f"{len(list(args.out.glob('*.webp')))} pictures in {args.out}")
