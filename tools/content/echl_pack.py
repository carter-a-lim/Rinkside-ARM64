"""Build the ECHL overlay from an expanded save and local uniform sources."""

import argparse
from datetime import date
import hashlib
import json
import os
import struct
import sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

import uniform_lettering as lettering

DATABASE = "9760446376DB9A2550B24CC11F3848342C29ED17865E0C02F0B2492BDB3FB754"
SCREEN = "5f99d391ec1a403144b1b0ddd1f47f62ef40b5121890dc20a6af03ce471bb673"
clubs = json.loads(Path(__file__).with_name("data").joinpath("echl.json").read_bytes())


def init(game, workshop, assets, stage):
    """Initialize the owner's installed Workshop codecs once per worker."""
    global u, kit, W, out, pose, y, x, gray, light
    os.environ["RINKSIDE_GAME"] = str(game)
    sys.path[:0] = [str(workshop), str(workshop / "Reference")]
    import uniforms as u

    kit = u.kit
    u.R = stage
    W = assets
    out = stage / "art"
    pose = Image.open(W / "menu-preview.png").convert("RGBA")
    pose = pose.crop(
        pose.getchannel("A").point(lambda a: 255 if a > 30 else 0).getbbox()
    ).resize((759, 1145), 1)
    y, x = np.indices((1145, 759))
    gray = np.asarray(pose, dtype=float)[:, :, :3] @ [0.31, 0.52, 0.17]
    # Strip the mannequin's original crest from the cloth lighting. Keep
    # the folds on both sides and interpolate across the printed circle.
    blend = np.clip((x - 230) / 300, 0, 1)
    fabric = gray[:, 230:231] * (1 - blend) + gray[:, 530:531] * blend
    weight = np.clip((168 - np.hypot(x - 379, y - 248)) / 33, 0, 1)
    gray = gray * (1 - weight) + fabric * weight
    cloth = Image.fromarray(
        np.where((gray < 73) & (gray > 14), gray, 31).astype("uint8")
    ).filter(ImageFilter.GaussianBlur(7))
    light = np.clip(0.74 + np.array(cloth, dtype=float) / 117, 0.72, 1.25)[..., None]


def trenton(mark, v):
    dark = (15, 42, 78)
    white = (238, 239, 240)
    red = (181, 34, 49)
    base, shoulder = (white, dark) if v else (dark, white)
    im = Image.new("RGB", (2048, 2048), base)
    d = ImageDraw.Draw(im)
    for a, b, col in [
        (0, 155, shoulder),
        (155, 172, red),
        (890, 1120, red),
        (902, 1108, shoulder),
        (1900, 1916, red),
        (1916, 2048, shoulder),
    ]:
        d.rectangle((0, a, 2047, b), fill=col)
    for z in [389, 1659]:
        for width, color in [
            (77, red),
            (61, base),
            (48, shoulder),
            (16, (152, 163, 182)),
        ]:
            d.line((z, 155, z, 1690), color, width)
    d.ellipse((917, 938, 1131, 1215), fill=(12, 17, 30), outline=white, width=22)
    im = im.convert("RGBA")
    u.crest(im, mark, (1024, 1480), 334)
    return im.convert("RGB")


def gear(folder, base):
    for f in sorted(folder.glob("sock*.dds")):
        im = Image.open(f).convert("RGB").resize((512, 512), 1)
        probe = np.array(im.resize((12, 24)))
        if (
            np.abs(probe[3, 2].astype(int) - base).mean() < 38
            and np.max(np.ptp(probe[:, 2].astype(float), axis=0)) > 15
        ):
            return im.crop((0, 144, 512, 482)).resize((1024, 512), 1)
    return None


def sample(a, xx, yy):
    h, w = a.shape[:2]
    return a[
        np.clip((yy * h).astype(int), 0, h - 1), np.clip((xx * w).astype(int), 0, w - 1)
    ]


def jersey_atlas(im, wrap):
    """Map the supplied flat pattern onto the Legacy style-0 skater UVs."""
    a = np.asarray(im)
    v, u = np.indices((1024, 1024), dtype=np.float32) / 1024
    # Matched-height rows from the front and back of jersey_0_0_2_0_0_0.
    # Both sides share a hem, but the back neck sits higher than the front.
    side = np.abs(u - 0.5)
    edge = np.clip((side - 0.17) / 0.077, 0, 1)
    back = np.interp(
        v,
        [0.001, 0.043, 0.099, 0.15, 0.249, 0.317, 0.395, 0.446, 0.5],
        [0, 0.044, 0.102, 0.157, 0.256, 0.330, 0.405, 0.45, 0.49],
    )
    front = np.interp(
        v,
        [0.5, 0.579, 0.616, 0.672, 0.725, 0.816, 0.883, 0.955, 0.997],
        [0.49, 0.564, 0.599, 0.664, 0.724, 0.814, 0.882, 0.957, 1],
    )
    # At the side seam the front/back vertices meet at different V coordinates.
    back += edge * (
        np.interp(
            v,
            [0.001, 0.043, 0.101, 0.151, 0.204, 0.221, 0.232, 0.5],
            [0, 0.044, 0.102, 0.157, 0.216, 0.244, 0.256, 0.49],
        )
        - back
    )
    front += edge * (
        np.interp(
            v,
            [0.5, 0.753, 0.765, 0.786, 0.842, 0.891, 0.955, 0.997],
            [0.49, 0.744, 0.756, 0.784, 0.843, 0.898, 0.956, 1],
        )
        - front
    )
    y_src = np.where(v < 0.5, back, front)
    x_src = np.interp(u, [0.24, 0.5, 0.76], [0.287, 0.5, 0.713])
    if wrap:
        # On wraparound designs the new atlas tapers the bands into a V at
        # the armpit. Project the continuous portion onto the torso only.
        height = np.where(v < 0.5, back, 1 - front)
        band_height = height + 0.008 * np.clip((side - 0.12) / 0.09, 0, 1) * np.clip(
            1 - abs(height - 0.25) / 0.12, 0, 1
        )
        distance = np.interp(
            band_height,
            [0, 0.115, 0.178, 0.259, 0.355, 0.5],
            [0, 0.122, 0.228, 0.314, 0.367, 0.49],
        )
        y_src = np.where(v < 0.5, distance, 0.996 - distance)
        limit = np.interp(
            height, [0, 0.12, 0.17, 0.247, 0.32], [0.215, 0.215, 0.185, 0.125, 0.215]
        )
        x_src = np.clip(x_src, 0.5 - limit, 0.5 + limit)
        # Continue the stripe to the seam without crossing into folded sleeve triangles.
        pit = (
            (side > 0.164)
            & (np.minimum(v, 1 - v) > 0.248)
            & (np.minimum(v, 1 - v) < 0.344)
        )
        y_src = np.where(pit, np.where(v < 0.5, 0.353, 0.64), y_src)
    torso = sample(a, x_src, y_src)
    # Isolate the folded underarm islands instead of extending artwork at
    # either end of the sleeve to the edge of the atlas.
    arm_x = np.interp(
        u,
        [0, 0.124, 0.174, 0.217, 0.24, 0.5, 0.76, 0.783, 0.826, 0.876, 1],
        [0, 0.105, 0.19, 0.257, 0.301, 0.5, 0.699, 0.743, 0.81, 0.895, 1],
    )
    arm_y = np.clip((v - 0.282) * 1.22 + 0.17, 0.17, 0.684)
    arm_y = np.where((side < 0.32) | wrap, np.clip(arm_y, 0.348, 0.635), arm_y)
    arm = sample(a, arm_x, arm_y)
    seam = np.interp(
        np.minimum(v, 1 - v),
        [0, 0.206, 0.228, 0.251, 0.29, 0.36, 0.5],
        [0.268, 0.266, 0.266, 0.22, 0.197, 0.256, 0.256],
    )
    return Image.fromarray(np.where((side > seam)[..., None], arm, torso))


def stamp(image, mark, center, size, rotation=0):
    from PIL import ImageOps

    patch = ImageOps.contain(
        mark.crop(mark.getbbox()), (size, size), Image.Resampling.LANCZOS
    )
    if rotation:
        patch = patch.rotate(rotation, Image.Resampling.BICUBIC, expand=True)
    image.alpha_composite(
        patch, (center[0] - patch.width // 2, center[1] - patch.height // 2)
    )


def puck(art, mark):
    # Keep the embossed rubber, rim and underside of the original puck.
    name = "puck_324_cm.rx2"
    rw = u.ta.Rw4(u.source("rendering/puck/" + name), name)
    tex = rw.textures[0]
    w, h, data = kit.tex_decode(rw, tex)
    image = Image.frombytes("RGBA", (w, h), bytes(data))
    ImageDraw.Draw(image).ellipse((44, 88, 212, 256), fill=image.getpixel((51, 171)))
    stamp(image, mark, (128, 172), 126)
    u.replace_pixels(rw, tex, image.tobytes(), w, h)
    u.write(
        out / "rendering/puck" / name.replace("324", str(art)),
        rw.bytes().replace(b"324_cm", f"{art}_cm".encode()),
    )


def officials(lookups=(17, 0x01010101), logo=None):
    from PIL import ImageOps

    if logo is None:
        logo = Image.open(W / "league.png").convert("RGBA")
    for part, layer in (
        ("jersey", "cm"),
        ("jersey", "sm"),
        ("jersey", "nm"),
        ("helmet", "cm"),
    ):
        name = f"referee{part}_0_0_{layer}.rx2"
        rw = u.ta.Rw4(u.source("rendering/referee/" + name), name)
        tex = rw.textures[0]
        if layer != "nm":
            w, h, data = kit.tex_decode(rw, tex)
            image = Image.frombytes("RGBA", (w, h), bytes(data))
            if part == "helmet":
                for x, angle in [(212, -40), (357, 40)]:
                    ImageDraw.Draw(image).rectangle(
                        (x - 18, 279, x + 18, 317), fill=image.getpixel((x, 274))
                    )
                    stamp(image, logo, (x, 298), 31, angle)
            elif layer == "cm":
                image.paste(
                    ImageOps.mirror(image.crop((374, 598, 469, 711))), (555, 598)
                )
                stamp(image, logo, (603, 653), 96)
            else:
                image.paste(
                    ImageOps.mirror(image.crop((93, 149, 117, 178))), (139, 149)
                )
            u.replace_pixels(rw, tex, image.tobytes(), w, h)
        # The match loader requests 0x01010101 for league 17 on this build.
        for lookup in lookups:
            u.write(
                out / "rendering/referee" / f"referee{part}_0_{lookup}_{layer}.rx2",
                rw.bytes(),
            )


def surfaces(im, sock, pants, wrap):
    a = np.asarray(im)
    jersey = jersey_atlas(im, wrap)
    # Project the same fabric onto the Hometown Remix mannequin.
    left = np.minimum(x, 758 - x)
    arm = (left < 231 - np.maximum(y - 164, 0) * 0.12) & (y > 103) & (y < 432)
    hem = y + 10 * ((x - 379) / 230) ** 2
    front_x = np.clip(0.5 + (x - 379) / 1410, 0.30, 0.70)
    front_y = np.interp(
        hem,
        [0, 78, 145, 270, 396, 510, 542],
        [0.44, 0.585, 0.625, 0.725, 0.838, 0.959, 0.994],
    )
    palette = sample(a, front_x, front_y)
    arm_x = np.interp(
        y - 0.52 * left, [-20, 90, 190, 260, 390], [0.30, 0.25, 0.19, 0.127, 0.07]
    )
    palette[arm] = sample(
        a,
        np.where(x < 380, arm_x, 1 - arm_x),
        np.clip(0.49 - (left - 122) / 550, 0.325, 0.63),
    )[arm]
    palette[(y > 542) & (y < 800)] = pants
    legs = sample(np.asarray(sock), x / 759, np.clip((y - 795) / 350, 0, 1))
    palette[y >= 800] = legs[y >= 800]
    palette[(y < 62) & (x > 296) & (x < 462) & (gray < 14)] = [12, 15, 21]
    preview = Image.fromarray(np.clip(palette * light, 0, 255).astype("uint8"))
    preview.putalpha(pose.getchannel("A"))
    return jersey, preview


def make(team):
    art = team["art"]
    code = team["code"]
    mark = Image.open(W / "logos" / (code + ".png")).convert("RGBA")
    puck(art, mark)
    u.badge = lambda t: mark
    u.build(dict(team, uniforms=[]), out, {})
    for v, spec in enumerate(team["kits"]):
        source = W / "echl" / spec if spec else None
        folder = source.parent if spec else W / "echl"
        im = Image.open(source).convert("RGB") if source else trenton(mark, v)
        base = np.array(
            max(im.resize((100, 100)).crop((32, 60, 68, 89)).getcolors(1200))[1],
            dtype=int,
        )
        sock = gear(folder, base)
        if sock is None:
            sock = (
                im.crop(
                    (
                        int(im.width * 0.091),
                        int(im.height * 0.36),
                        int(im.width * 0.33),
                        int(im.height * 0.39),
                    )
                )
                .rotate(90, expand=True)
                .resize((1024, 512), 1)
            )
        pants = (15, 42, 78) if code == "TRE" else (24, 24, 28)
        for f in sorted(folder.glob("pant*.dds")):
            if Image.open(f).width < 1024:
                continue
            p = Image.open(f).convert("RGB").resize((8, 8))
            tone = np.array(p, dtype=int).reshape(-1, 3)
            m = np.median(tone, axis=0)
            if (
                m.mean() < 92
                and not (m[0] > 78 and m[1] > 78 and m[2] < 32)
                and m.max() > 10
                and m[1] < max(m[0], m[2]) + 36
                and np.median(np.abs(tone - m)) < 9
            ):
                pants = tuple(map(int, m))
                break
        jersey, preview = surfaces(
            im, sock, pants, code == "KC" or (code == "SAV" and v == 1)
        )
        sheet = lettering.echl_font(kit, folder, code, v)
        lettering.write_uniform(u, out, art, v, sheet, jersey, sock, pants, preview)
        print(code, v, base, pants, flush=True)


def screen(game, leagues):
    import menu, names

    path = game / "_mods/fe/ion/game/screens/playnow/01_selectteams08.big"
    if hashlib.sha256(path.read_bytes()).hexdigest() != SCREEN:
        raise ValueError("Unsupported Play Now screen")

    # Use the PWHL screen's existing array and pair the league label with
    # the same team list in the picker and random-team shortcut.
    def extend(d, ins):
        add = menu.Code(0x2DA6C, d)
        logo = menu.Code(0x2DC6C, d)
        teams = menu.Code(0x331A8, d)
        random = menu.Code(0x319BF, d)
        for league in leagues:
            key = menu.num(league["id"])
            add.emit(key + d[0x2DA6F:0x2DA74])
            add.string("push")
            add.emit(b"\x52\x17")
            logo.emit(d[0x2DC6C:0x2DC73] + key + b"\x49\x12")
            j = logo.jump(0x9D)
            logo.emit(b"\x74")
            logo.string(league["name"])
            logo.emit(key + d[0x2DC8B:0x2DC91])
            logo.jump(0x99, 0x2DCBC)
            logo.here(j)
            teams.emit(menu.reg(5) + key + b"\x49\x12")
            j = teams.jump(0x9D)
            for t in reversed(league["teams"]):
                teams.emit(menu.num(t["team"]))
            teams.emit(menu.num(len(league["teams"])) + b"\x42\x3e")
            teams.here(j)
            random.emit(d[0x319BF:0x319C0] + key + b"\x49")
            random.jump(0x9D, 0x319CC)
        return {a.o: a for a in (add, logo, teams, random)}

    menu.R = names.R = out.parent
    names.SOURCE = game / "_mods"
    names.build_names(leagues)
    badges = {f"league-{lg['id']}": lg["badge"] for lg in leagues}
    menu.badge = lambda team: badges[team["art"]]
    menu.logos(leagues)
    u.write(out / path.relative_to(game / "_mods"), menu.modify(path, extend))


def overlay(game, suite_dir, roster, roster_date, leagues):
    sys.path.insert(0, str(suite_dir))
    import workshop_leagues as wl
    from legacy import (
        LegacyDatabase,
        TEAM,
        ROSTER,
        BIO,
        SKATER,
        GOALIE,
        EQUIPMENT,
        GOALIE_EQUIPMENT,
        LINK,
        FREE_AGENTS,
    )
    from offline import OfflineRoster

    sys.path.remove(str(suite_dir))
    metadata = game / "_mods/db/nhlng-meta.xml"
    raw = (game / "_mods/db/nhlng.db").read_bytes()
    if hashlib.sha256(raw).hexdigest().upper() != DATABASE:
        raise ValueError("Unsupported base DB")
    payload = roster.read_bytes()
    q = LegacyDatabase(OfflineRoster(payload).db, metadata)
    d = LegacyDatabase(raw, metadata)
    q.verify()
    d.verify()
    added = {lg["id"] for lg in leagues}
    expected = {c["team"]: (lg["id"], c["art"]) for lg in leagues for c in lg["teams"]}
    ids = set(expected)
    mapping = {t: pair for t, pair in wl.clubs(q).items() if pair[0] in added}
    if mapping != expected or len(ids) != sum(len(lg["teams"]) for lg in leagues):
        raise ValueError("Unexpected expansion teams or art IDs")
    wl.validate(q, q)
    jerseys = "stockteamjerseys"
    for team, (_, art) in mapping.items():
        variants = sorted(
            tuple(
                q.get(jerseys, i, field)
                for field in ("teamartid", "variant", "fevariant", "islightcolor")
            )
            for i in q.rows(jerseys)
            if q.get(jerseys, i, "teamid") == team
        )
        if variants != [(art, 0, 0, 0), (art, 1, 1, 1)]:
            raise ValueError(f"Expected home and away only for team {team}")
    # Only append expansion records. Transfers, new ratings, contracts and
    # updated lines for existing players travel in the separate RosterFile.
    source = LegacyDatabase(raw, metadata)
    for t in [
        TEAM,
        "exhibitionteamstrategies",
        "stockteamjerseys",
        "stockteamequipmenttable",
    ]:
        start = len(list(d.rows(t)))
        used = len(list(q.rows(t)))
        extra = len(ids) * {jerseys: 2, "stockteamequipmenttable": 4}.get(t, 1)
        if used != start + extra or used > d.tables[t].capacity:
            raise ValueError(f"Unexpected expansion count for {t}")
        if any(q.record(t, i) != d.record(t, i) for i in d.rows(t)):
            raise ValueError(f"Roster was built against a different {t} baseline")
        for i in range(start, used):
            d.set(t, i, {}, template=q.record(t, i))
        struct.pack_into(">HHH", d.data, d.tables[t].start + 22, used, 0, 65535)
    assigned = {
        q.get(BIO, i, "game_id") for i in q.rows(BIO) if q.get(BIO, i, "team") in ids
    }
    if roster_date:
        import echl_menus

        shift = json.loads((suite_dir / "blues.json").read_bytes())["birth_year_shift"]
        births = {team: {} for team in ids}
        for player, i in q.index(BIO, "game_id").items():
            if player in assigned:
                births[q.get(BIO, i, "team")][player] = date(
                    1900 + shift + q.get(BIO, i, "year"),
                    1 + q.get(BIO, i, "month"),
                    1 + q.get(BIO, i, "day"),
                )
        echl_menus.roster_ages(game, out, roster_date, births)
    for t in [BIO, SKATER, GOALIE, EQUIPMENT, GOALIE_EQUIPMENT]:
        have = d.index(t, "game_id")
        for p, i in q.index(t, "game_id").items():
            if p in assigned and p not in have:
                d.append(t, {}, template=q.record(t, i))
    links = d.index(LINK, "index")
    updated = q.index(LINK, "index")
    already = {d.get(ROSTER, r, "playerindex") for r in d.rows(ROSTER)} | set(
        d.index(FREE_AGENTS, "playerindex")
    )
    alternate = iter(sorted(set(range(30000, 40000)) - links.keys() - updated.keys()))
    for i in q.rows(ROSTER):
        if q.get(ROSTER, i, "team") in ids:
            k = q.get(ROSTER, i, "playerindex")
            p = q.get(LINK, updated[k], "playerid")
            if p not in assigned:
                raise ValueError("Unassigned expansion player")
            if k not in links:
                links[k] = d.append(LINK, {}, template=q.record(LINK, updated[k]))
            if d.get(LINK, links[k], "playerid") != p:
                raise ValueError("Unrelated stock player link")
            if k in already:
                k = next(alternate)
                d.append(LINK, dict(index=k, playerid=p, table=0))
            d.append(ROSTER, dict(playerindex=k), template=q.record(ROSTER, i))
    for t in source.tables:
        if any(source.record(t, i) != d.record(t, i) for i in source.rows(t)):
            raise ValueError(f"Changed original {t} record")
    result = d.finish(source)
    wl.verify_save_layout(q, d)
    u.write(out / "db/nhlng.db", result)
    u.write(out.parent / "RosterFile", payload)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("game", "workshop", "suite", "assets", "roster", "out"):
        parser.add_argument(
            "--" + flag, required=True, type=lambda s: Path(s).resolve()
        )
    parser.add_argument(
        "--roster-date",
        type=date.fromisoformat,
        help="Show expansion ages as of YYYY-MM-DD in Player Info",
    )
    parser.add_argument(
        "--ncaa-crests",
        type=lambda v: Path(v).resolve(),
        help="Also build both Division I leagues from ARTID.png school crests",
    )
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    if args.out == args.game or args.game in args.out.parents:
        raise ValueError("Use a separate staging folder")
    args.out.mkdir(parents=True, exist_ok=False)
    config = (args.game, args.workshop, args.assets, args.out)
    init(*config)
    leagues = [
        dict(
            id=17,
            name="ECHL",
            teams=clubs,
            badge=Image.open(W / "league.png").convert("RGBA"),
        )
    ]
    if args.ncaa_crests:
        import ncaa_pack

        leagues.extend(ncaa_pack.leagues())
    overlay(args.game, args.suite, args.roster, args.roster_date, leagues)
    screen(args.game, leagues)
    import echl_menus

    echl_menus.league_label(args.game, out, leagues)
    echl_menus.build(args.game, out, leagues)
    officials()
    # Establish the shared path before workers resolve and validate their first write.
    (out / "rendering/puck").mkdir(parents=True, exist_ok=True)
    with ProcessPoolExecutor(args.jobs, initializer=init, initargs=config) as pool:
        list(pool.map(make, clubs))
    if args.ncaa_crests:
        for league in leagues[1:]:
            officials((league["id"],), league["badge"])
        ncaa_pack.build(config, args.ncaa_crests, leagues[1:], args.jobs)
    (args.out / "art").rename(args.out / "_mods")
    count = sum(len(league["teams"]) for league in leagues)
    print(f"Built {count} teams and {count*2} uniforms in {args.out}")


if __name__ == "__main__":
    main()
