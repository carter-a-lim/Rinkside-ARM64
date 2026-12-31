"""Build home and away school uniforms from local transparent crests."""

from pathlib import Path
from concurrent.futures import ProcessPoolExecutor
import csv
from functools import lru_cache
import json

from PIL import Image, ImageDraw, ImageFont, ImageOps, ImageFilter

import echl_pack as e
import uniform_lettering as lettering


def programs():
    return json.loads(Path(__file__).with_name("data").joinpath("ncaa.json").read_bytes())


def badge(label):
    mark = Image.new("RGBA", (512, 512))
    pen = ImageDraw.Draw(mark)
    pen.ellipse((10, 10, 502, 502), fill="#0b5597", outline="white", width=13)
    for y, size, line in [(214, 126, "NCAA"), (342, 58, label.upper())]:
        font = ImageFont.truetype("arialbd.ttf", size)
        pen.text((256, y), line, font=font, fill="white", anchor="mm")
    return mark


def leagues():
    clubs = programs()
    return [
        dict(
            id=i,
            name=name,
            teams=[c for c in clubs if c["league"] == i],
            badge=badge(label),
        )
        for i, name, label in [(18, "NCAA Men", "Men"), (19, "NCAA Women", "Women")]
    ]


def initialize(config, folder):
    global crests
    crests = folder
    e.init(*config)


def build(config, folder, groups, jobs):
    clubs = [team for group in groups for team in group["teams"]]
    if len(clubs) != 107 or len(set(c["art"] for c in clubs)) != len(clubs):
        raise ValueError("Expected 107 distinct school art IDs")
    for team in clubs:
        path = folder / f"{team['art']}.png"
        if not path.is_file():
            raise FileNotFoundError(path)
    (config[-1] / "previews").mkdir(exist_ok=True)
    with ProcessPoolExecutor(jobs, initializer=initialize, initargs=(config, folder)) as pool:
        list(pool.map(make, clubs))


# Measurements are in the flat 2048-pixel pattern, before Legacy UV projection.
# c = contrasting jersey color, a = school accent, b = shell.
STRIPES = {
    "rail": [(52, 73, "a"), (80, 146, "c"), (153, 174, "a")],
    "split": [(38, 77, "c"), (86, 151, "a"), (160, 199, "c")],
    "pair": [(49, 91, "c"), (121, 163, "c")],
    "triple": [(42, 71, "c"), (95, 124, "c"), (148, 177, "c")],
    "wide": [(66, 161, "c")],
    "band": [(42, 59, "a"), (59, 173, "c"), (173, 190, "a")],
    "cap": [(0, 104, "c"), (104, 143, "a")],
    "edge": [(0, 76, "a"), (76, 98, "c"), (119, 142, "c")],
    "maize": [(42, 67, "c"), (85, 171, "a"), (189, 214, "c")],
    "gopher": [(50, 93, "a"), (93, 154, "c"), (154, 197, "a")],
    "buckeye": [
        (50, 84, "a"),
        (84, 98, "black"),
        (98, 155, "c"),
        (155, 169, "black"),
        (169, 203, "a"),
    ],
    "tiger": [(32, 70, "a"), (89, 116, "c"), (135, 173, "a"), (192, 219, "c")],
    "gauntlet": [(0, 136, "c"), (158, 192, "c")],
}
STYLES = {
    "varsity": 2,
    "block": 5,
    "classic": 10,
    "book": 29,
    "italic": 13,
    "modern": 0,
    "slab": 11,
}
WHITE = "#f5f5f1"
BLACK = "#16171b"


@lru_cache
def designs():
    with Path(__file__).with_name("data").joinpath("ncaa_uniforms.csv").open() as f:
        rows = list(csv.DictReader(f))
    styles = {r["code"]: r for r in rows}
    if len(styles) != len(rows) or set(styles) != {t["code"] for t in programs()}:
        raise ValueError("Expected a single uniform design per school")
    return styles


def lettering_mask(word, diagonal=False):
    """Set upright collegiate letters on an arc or a descending diagonal."""
    if word.startswith("script:"):
        mask = Image.new("L", (1100, 360))
        d = ImageDraw.Draw(mask)
        d.text(
            (24, 3),
            word.split(":")[1],
            font=ImageFont.truetype("segoescb.ttf", 248),
            fill=255,
            stroke_width=5,
        )
        mask = mask.crop(mask.getbbox()).resize((373, 156), 1)
        return mask.rotate(9, Image.Resampling.BICUBIC, expand=True)
    alpha = lettering.stock_alpha(e.kit, 10)
    # Legacy reserves wider cells for M on the first row and W on the second.
    letters = {}
    for y, row, bounds in [
        (0, "ABCDEFGHIJKLMNO", [*range(0, 385, 32), 448, 480, 512]),
        (48, "PQRSTUVWXYZ", [*range(0, 225, 32), 288, 320, 352, 384]),
    ]:
        for ch, left, right in zip(row, bounds, bounds[1:]):
            glyph = alpha.crop((left, y, right, y + 48))
            letters[ch] = glyph.crop(glyph.getbbox())
    n = len(word)
    weights = [0.5 if ch in "I " else 1.09 if ch in "WM" else 1 for ch in word]
    step = min(84, (343 if diagonal else 385) / sum(weights))
    cursor = 264 - sum(weights) * step / 2
    height = 86 if diagonal else min(140, int(step * 1.88))
    result = Image.new("L", (528, 420))
    for i, ch in enumerate(word):
        center = cursor + weights[i] * step / 2
        cursor += step * weights[i]
        if ch == " ":
            continue
        t = (i - (n - 1) / 2) / max(1, (n - 1) / 2)
        w = int(step * (weights[i] - 0.18))
        glyph = (
            letters[ch].resize((w, height), 1).filter(ImageFilter.MaxFilter(5 if w > 35 else 3))
        )
        if ch == "I":
            bar = Image.new("L", (w + 8, height))
            pen = ImageDraw.Draw(bar)
            pen.rectangle((6, 0, bar.width - 7, height), fill=255)
            for y in [0, height - height // 7]:
                pen.rectangle((0, y, bar.width, y + height // 7), fill=255)
            glyph = bar
        if not diagonal:
            glyph = glyph.rotate(-14 * t, Image.Resampling.BICUBIC, expand=True)
        x = round(center) - glyph.width // 2
        y = 210 + round(143 * t if diagonal else 47 * t * t) - glyph.height // 2
        result.paste(glyph, (x, y), glyph)
    return result.crop(result.getbbox())


def chest(im, mark, design, ink, edge, contrast):
    if design == "crest":
        art = ImageOps.contain(mark.crop(mark.getbbox()), (366, 340), Image.Resampling.LANCZOS)
        mask = art.getchannel("A")
    else:
        diagonal = design.startswith("diagonal:")
        lines = design.removeprefix("diagonal:").split("|")
        parts = [lettering_mask(line, diagonal) for line in lines]
        if len(parts) > 1:
            parts = [m.resize((m.width, 118), 1) for m in parts]
        mask = Image.new(
            "L",
            (max(p.width for p in parts), sum(p.height for p in parts) + 12 * (len(parts) - 1)),
        )
        y = 0
        for part in parts:
            mask.paste(part, ((mask.width - part.width) // 2, y))
            y += part.height + 12
        art = Image.new("RGB", mask.size, ink)
    x = 1024 - mask.width // 2
    y = 1480 - mask.height // 2
    padded = ImageOps.expand(mask, 10)
    pos = (x - 10, y - 10, x + mask.width + 10, y + mask.height + 10)
    if design == "crest":
        im.paste(contrast, pos, padded.filter(ImageFilter.MaxFilter(13)))
    elif edge and edge != ink:
        im.paste(edge, pos, padded.filter(ImageFilter.MaxFilter(9)))
    im.paste(art, (x, y), mask)


def pattern(t, v, mark):
    design = designs()[t["code"]]
    primary, accent = ["#" + s for s in t["colors"]]
    base, contrast = (WHITE, primary) if v else (primary, WHITE)
    two_color = design["dark_ink"] == "plain"
    ink = accent if not v and design["dark_ink"] == "gold" else contrast
    edge = None if two_color else (WHITE if ink == accent else accent)
    im = Image.new("RGB", (2048, 2048), base)
    p = ImageDraw.Draw(im)
    sock = Image.new("RGB", (1024, 512), base)
    leg = ImageDraw.Draw(sock)
    colors = {"a": accent, "c": contrast, "black": BLACK}
    # Make the waist continuous at both side seams. Keep sleeve bands below
    # the sleeve numeral UVs. The socks repeat the arm pattern.
    for lo, hi, key in STRIPES[design["waist"]]:
        for a, b in [(lo, hi), (2047 - hi, 2047 - lo)]:
            p.rectangle((532, a, 1516, b), fill=colors[key])
    for lo, hi, key in STRIPES[design["sleeves"]]:
        for a, b in [(lo + 57, hi + 57), (1990 - hi, 1990 - lo)]:
            p.rectangle((a, 0, b, 2047), fill=colors[key])
        leg.rectangle((0, 381 - hi, 1023, 381 - lo), fill=colors[key])
    if design["shoulder"] != "plain":
        yoke = primary if design["shoulder"] == "primary" else accent
        piping = accent if yoke == primary else contrast
        for x in [721, 1327]:
            for pad, color in [(15, piping), (0, yoke)]:
                p.rounded_rectangle(
                    (x - 190 - pad, 823 - pad, x + 190 + pad, 1196 + pad),
                    radius=151 + pad,
                    fill=color,
                )
    collar = contrast if two_color else accent
    for width, depth, color in [
        (149, 226, contrast),
        (131, 209, collar),
        (106, 186, primary),
        (90, 163, BLACK),
    ]:
        p.polygon([(1024 - width, 974), (1024 + width, 974), (1024, 974 + depth)], fill=color)
    if design["neck"] == "tie":
        for y in [1138, 1158, 1178]:
            for sign in (-1, 1):
                x = 1024 + sign * 30
                p.ellipse((x - 6, y - 6, x + 6, y + 6), fill=BLACK, outline=WHITE, width=2)
                p.line((x, y, 1024 - sign * 30, y + 17), fill=WHITE, width=6)
    chest(im, mark, design["chest"], ink, edge, contrast)
    sheet = lettering.tackle_twill(e.kit, STYLES[design["digits"]], ink, edge, contrast)
    return im, sock, tuple(bytes.fromhex(t["colors"][0])), sheet


def make(t):
    u = e.u
    art = t["art"]
    mark = Image.open(crests / f"{art}.png").convert("RGBA")
    u.badge = lambda _: mark
    u.build(dict(t, uniforms=[]), e.out, {})
    e.puck(art, mark)
    for v in range(2):
        im, sock, pants, sheet = pattern(t, v, mark)
        jersey, preview = e.surfaces(im, sock, pants, False)
        lettering.write_uniform(u, e.out, art, v, sheet, jersey, sock, pants, preview)
