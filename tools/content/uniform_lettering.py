"""Legacy style-0 jersey lettering and placement for expansion teams."""

from functools import lru_cache

import numpy as np
from PIL import Image, ImageFilter

# The stock 108 placement map has an upper-back nameplate, back and
# sleeve digits and a captain patch. 324 had a chest number and no sleeves.
PLACEMENT = 108


@lru_cache(maxsize=16)
def stock_alpha(kit, style):
    path = kit.Kit(0, style, 0).path("jersey")
    obj = kit.ta.Rw4(kit.source(path), path)
    raster = next(t for t in obj.textures if kit.layer_name(t.name) == "font_cm")
    w, h, pixels = kit.tex_decode(obj, raster)
    return Image.frombytes("RGBA", (w, h), pixels).getchannel("A")


def tackle_twill(kit, style, fill, edge=None, name=None):
    """Retain the donor glyph bearings and cell bounds, including the narrow 1."""
    mask = stock_alpha(kit, style)
    sheet = Image.new("RGBA", mask.size, fill)
    if edge:
        # Stroke inwards so neighboring digits never bleed into each other.
        for box, width in [
            ((0, 98, 414, 368), 4),
            ((415, 78, 512, 310), 3),
            ((0, 368, 512, 512), 2),
        ]:
            glyphs = mask.crop(box)
            trim = Image.new("RGB", glyphs.size, edge)
            trim.paste(
                fill, (0, 0, *glyphs.size), glyphs.filter(ImageFilter.MinFilter(width * 2 + 1))
            )
            sheet.paste(trim, box)
    # M, N, O and the diacritics extend above the captain glyphs.
    sheet.paste(name or fill, (0, 0, 512, 78))
    sheet.paste(name or fill, (0, 78, 415, 97))
    sheet.putalpha(mask)
    return sheet


def echl_font(kit, folder, code, light):
    if code == "TRE":
        navy, white = "#0f2a4e", "#f5f5ef"
        return tackle_twill(kit, 11, navy if light else white, "#bf263a")

    # The extracted asset names are not authoritative. Some diffuse maps
    # are named "normal" or "coeff". Rapid City is in the hotspots group.
    pattern = "hotspots*.dds" if code == "RC" else "font*.dds"
    for path in sorted(folder.glob(pattern), key=lambda f: (-f.stat().st_size, f.name)):
        if "topscorer" in path.name:
            continue
        with Image.open(path) as source:
            if source.mode != "RGBA" or source.width != source.height or source.width < 1024:
                continue
            sheet = source.resize((512, 512), Image.Resampling.LANCZOS)
        alpha = np.asarray(sheet.getchannel("A"))
        if alpha[-1, -1] or not 10 < alpha.mean() < 175:
            continue
        if all(
            alpha[y : y + h, :390].max() > 200
            for y, h in [(0, 90), (116, 120), (245, 116), (375, 64)]
        ):
            return sheet
    raise ValueError(f"No lettering atlas found for {code} in {folder}")


def font_maps(sheet):
    """Relief and sheen follow the actual twill, not the old donor numbers."""
    alpha = sheet.getchannel("A")
    height = np.asarray(alpha.filter(ImageFilter.GaussianBlur(1)), dtype=np.float32) / 255
    dy, dx = np.gradient(height)
    normal = np.stack((128 - dx * 200, 128 - dy * 200, np.full_like(dx, 255)), axis=-1)
    gloss = alpha.point(lambda a: 16 + a * 0.095).convert("RGB")
    return dict(font_cm=sheet, font_sm=gloss, font_nm=Image.fromarray(normal.astype("uint8")))


@lru_cache(maxsize=2)
def jersey_cloth(kit, variant):
    """Remove the stock square badge from both the weave and the sheen."""
    path = kit.Kit(0, PLACEMENT, variant).path("jersey")
    obj = kit.ta.Rw4(kit.source(path), path)
    maps = {}
    # Unprinted fabric on the back has the same weave as the chest.
    # Feather outside the 108 badge, inside the raglan seams and laces.
    box = (416, 668, 612, 828)
    mask = Image.new("L", (196, 160))
    mask.paste(255, (8, 8, 188, 152))
    mask = mask.filter(ImageFilter.GaussianBlur(3))
    for tex in obj.textures:
        key = kit.layer_name(tex.name)
        if key not in {"jersey_nm", "jersey_sm"}:
            continue
        w, h, pixels = kit.tex_decode(obj, tex)
        cloth = Image.frombytes("RGBA", (w, h), pixels)
        cloth.paste(cloth.crop((416, 188, 612, 348)), box, mask)
        maps[key] = cloth
    return maps


def chest_maps(kit, variant, jersey):
    """Add a slight stitched edge along the new chest artwork."""
    box = (354, 620, 670, 908)
    colors = np.asarray(jersey.crop(box), dtype=np.int16)
    # Use each row's side fabric so wraparound bands stay continuous.
    ground = np.median(colors[:, :6], axis=1, keepdims=True)
    delta = np.max(abs(colors - ground), axis=2)
    y, x = np.indices(delta.shape)
    feather = np.clip(np.minimum.reduce([x, 315 - x, y, 287 - y]) / 22, 0, 1)
    alpha = Image.fromarray((np.clip((delta - 22) * 5, 0, 255) * feather).astype("uint8"))
    raised = np.asarray(alpha.filter(ImageFilter.GaussianBlur(1)), dtype=np.float32) / 255
    dy, dx = np.gradient(raised)
    layers = {}
    for key, cloth in jersey_cloth(kit, variant).items():
        result = cloth.copy()
        patch = np.array(cloth.crop(box), dtype=np.float32)
        if key == "jersey_nm":
            patch[:, :, 0] -= 80 * dx
            patch[:, :, 1] -= 80 * dy
        else:
            patch[:, :, :3] += 17 * raised[:, :, None]
        result.paste(Image.fromarray(np.clip(patch, 0, 255).astype("uint8")), box)
        layers[key] = result
    return layers


def write_uniform(u, out, art, variant, sheet, jersey, sock, pants, preview):
    dest = out.parent / "previews"
    dest.mkdir(exist_ok=True)
    preview.save(dest / f"{art}_{variant}.png")
    fe = Image.new("RGBA", (256, 256))
    fe.alpha_composite(preview.resize((132, 200), Image.Resampling.LANCZOS), (62, 9))
    images = dict(
        **chest_maps(u.kit, variant, jersey),
        jersey_cm=jersey,
        sock_cm=sock,
        pant_cm=Image.new("RGB", (512, 512), pants),
        fe=fe,
        **font_maps(sheet),
    )
    layers = {k: (*pic.size, pic.convert("RGBA").tobytes()) for k, pic in images.items()}
    kit = u.kit
    base = kit.Kit(0, PLACEMENT, variant)
    for rel, data in kit.build_kit(base, kit.Kit(0, art, variant), layers, log=None).items():
        u.write(out / rel, data)
