#!/usr/bin/env python3
"""Make LighthouseIsle's barn textures from CC0 ambientCG photos.

    python3 tools/isle_barn_textures.py [--scenery DIR]

The renderer reads only the colour of a texture, so the grain, cracks and
joints have to be in it: each tile is cut from a 2K photo, the photo's ambient
occlusion and height hollows are folded into the colour, and every material is
brought to the tone in TONE (read off the barn's reference picture). Stone and
shingles are built the same way; the rug and the lamp glow are made here.
Downloads are cached in ~/.cache/vf_textures (as isle_building_textures.py).
"""
import argparse
import io
import json
import math
import os
import random
import sys
import zipfile

import numpy as np
from PIL import Image, ImageFilter

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from isle_barn import MATS, ORIGIN_X, ORIGIN_Z, ROOT, RUG_BOX, TEXTURE_SCALE  # noqa: E402
from isle_building_textures import download, even_light, wrapped_blur  # noqa: E402

SIZE = 512

# mean colour of each texture (sRGB 0..255); tuned so that the lit renders match
TONE = {
    "plank": (148, 112, 83), "log": (121, 90, 66), "beam": (118, 86, 60),
    "post": (154, 118, 87), "warm_v": (128, 86, 52), "warm_h": (122, 81, 48),
    "floor": (136, 96, 62), "rubble": (122, 112, 98), "shingle": (124, 80, 55),
}


def photo(asset, size="2K", relief=0.9, hollows=0.22):
    """The photo's colour (0..1) with its relief shaded in, at full size."""
    maps = {}
    with zipfile.ZipFile(download(asset, size)) as z:
        for name in z.namelist():
            low = name.lower()
            for kind in ("color", "ambientocclusion", "displacement"):
                if low.endswith("_%s.jpg" % kind):
                    maps[kind] = Image.open(io.BytesIO(z.read(name))).convert("RGB")
    colour = np.asarray(maps["color"], np.float64) / 255
    shade = np.ones(colour.shape[:2])
    if "ambientocclusion" in maps:
        ao = np.asarray(maps["ambientocclusion"], np.float64)[..., 0] / 255
        shade *= 1 - relief * (1 - ao)
    if "displacement" in maps:
        h = np.asarray(maps["displacement"], np.float64)[..., 0] / 255
        hollow = np.clip((h - wrapped_blur(h, 6)) / max(h.std(), 1e-3), -1.5, 0.8)
        shade *= 1 + hollows * relief * hollow
    return colour * shade[..., None]


def resize(a, w, h):
    image = Image.fromarray(np.clip(a * 255, 0, 255).astype(np.uint8))
    return np.asarray(image.resize((w, h), Image.LANCZOS), np.float64) / 255


def seamless(a, mx, my):
    """`a` is (h + my, w + mx): fold the margins back so the tile repeats."""
    h, w = a.shape[0] - my, a.shape[1] - mx
    if mx:
        t = np.linspace(0, 1, mx)[None, :, None]
        head = a[:, :mx] * t + a[:, w:w + mx] * (1 - t)
        a = np.concatenate([head, a[:, mx:w]], axis=1)
    if my:
        t = np.linspace(0, 1, my)[:, None, None]
        head = a[:my] * t + a[h:h + my] * (1 - t)
        a = np.concatenate([head, a[my:h]], axis=0)
    return a


def toned(a, tone, contrast=1.0):
    """0..255, mean colour `tone`, the photo's light and dark kept."""
    mean = a.reshape(-1, 3).mean(0)
    out = a * (np.array(tone) / 255 / np.maximum(mean, 1e-3))
    m = out.reshape(-1, 3).mean(0)
    return np.clip((m + (out - m) * contrast) * 255, 0, 255)


def without_holes(a):
    """Fill the photo's nail and bolt holes from the wood further along the
    grain: each would otherwise come round again with every repeat."""
    lum = a @ np.array([0.2126, 0.7152, 0.0722])
    # a hole is small and round: dark at its centre AND still dark a little
    # around it, which a crack (thin) is not
    hole = (wrapped_blur(lum, 3) < 0.55 * wrapped_blur(lum, 24))
    mask = Image.fromarray((hole * 255).astype(np.uint8)).filter(ImageFilter.MaxFilter(21))
    mask = np.asarray(mask.filter(ImageFilter.GaussianBlur(4)), np.float64)[..., None] / 255
    return a * (1 - mask) + np.roll(a, 90, axis=1) * mask


def boards_photo(asset, crop, plain=False):
    """A square of `crop` source pixels, made to repeat, boards lying flat."""
    a = photo(asset)
    if plain:
        a = without_holes(a)
    m = crop // 10
    part = a[:crop + m, :crop + m]
    return resize(seamless(even_light(part), m, m), SIZE, SIZE)


def timber():
    """Rough sawn, cracked timber, grain running across: clean runs of the two
    sound boards of one photo, laid side by side without the gaps between."""
    a = photo("Planks039", relief=1.0, hollows=0.3)
    h, w = a.shape[:2]
    m = 40
    runs = ((0.02, 0.31, 0.00), (0.36, 0.64, 0.52), (0.02, 0.31, 0.48))
    rows = []
    for y0, y1, x0 in runs:
        part = a[int(h * y0):int(h * y1), int(w * x0):int(w * x0) + w // 2]
        rows.append(even_light(resize(part, SIZE, SIZE // 3 + m)))
    t = np.linspace(0, 1, m)[:, None, None]
    for i, row in enumerate(rows):          # fade each run into the one above
        row[:m] = row[:m] * t + rows[i - 1][-m:] * (1 - t)
    stacked = np.concatenate([row[:SIZE // 3] for row in rows], axis=0)
    wide = np.concatenate([stacked, stacked[:, :m]], axis=1)
    return resize(seamless(wide, m, 0), SIZE, SIZE)


def greyer(a, keep):
    """Weathered wood: the photo's colour patches calmed towards grey."""
    lum = (a @ np.array([0.2126, 0.7152, 0.0722]))[..., None]
    return lum + (a - lum) * keep


def upright(a):
    return np.transpose(a, (1, 0, 2))


def joints(a, count, depth, width, vertical=False):
    """Soft shaded seams `count` to a tile."""
    pos = np.arange(SIZE)
    shade = np.ones(SIZE)
    for k in range(count):
        at = (k + 0.5) * SIZE / count
        d = np.minimum(np.abs(pos - at), SIZE - np.abs(pos - at))
        shade *= 1.0 - depth * np.exp(-(d / width) ** 2)
    return a * (shade[None, :, None] if vertical else shade[:, None, None])


def rug():
    """A striped rag rug in one tile that holds it whole, where the barn has it:
    columns are world x, rows world z (a floor is projected from above). The
    colours are the reference picture's rug."""
    scale = TEXTURE_SCALE["rug"]
    X0, X1, Z0, Z1 = RUG_BOX
    rng = random.Random(9)
    t = (np.arange(SIZE) + 0.5) / SIZE * scale
    x_lo, z_lo = ORIGIN_X - X1 - 0.1, ORIGIN_Z + Z0 - 0.1
    X = ORIGIN_X - (x_lo + np.mod(t - x_lo, scale))
    Z = (z_lo + np.mod(t - z_lo, scale)) - ORIGIN_Z
    colours = ((34, 38, 48), (118, 52, 40), (150, 126, 98), (52, 60, 72), (92, 70, 54),
               (28, 30, 36), (134, 78, 50))
    line = np.zeros((SIZE, 3))
    z = Z0
    n = 0
    while z < Z1 + 0.2:
        width = rng.choice((0.03, 0.05, 0.08, 0.12))
        colour = colours[(n * 3 + rng.randrange(2)) % len(colours)]
        line[(Z >= z) & (Z < z + width)] = colour
        z += width
        n += 1
    a = np.repeat(line[:, None, :], SIZE, axis=1)
    weave = photo("Fabric030", "1K", relief=0.8)
    weave = resize(weave, SIZE, SIZE).mean(2)
    speck = np.random.default_rng(9).random((SIZE, SIZE, 1))
    a = a * (0.86 + 0.28 * speck) * (weave / weave.mean())[..., None] ** 0.8
    edge = (X[None, :] - X0 < 0.07) | (X1 - X[None, :] < 0.07)
    edge = np.repeat(edge, SIZE, axis=0) | np.repeat(((Z - Z0 < 0.08) | (Z1 - Z < 0.08))[:, None], SIZE, axis=1)
    a[edge] *= 0.45
    return np.clip(a, 0, 255)


def whole(asset, tone, relief, size="1K"):
    return toned(even_light(resize(photo(asset, size, relief), SIZE, SIZE)), tone, 1.1)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--scenery", default=os.path.join(ROOT, "scenery", "LighthouseIsle"))
    args = ap.parse_args()
    TONE.update(json.loads(os.environ.get("VF_BARN_TONE", "{}")))
    out = os.path.join(args.scenery, "textures")
    os.makedirs(out, exist_ok=True)
    weathered = boards_photo("Wood080", 440, plain=True)
    indoor = boards_photo("Planks037A", 900)
    rough = timber()
    tiles = {
        "plank": toned(greyer(upright(weathered), 0.85), TONE["plank"], 1.6),
        "beam": toned(rough, TONE["beam"], 1.45),
        "post": toned(upright(rough), TONE["post"], 1.45),
        "log": joints(toned(rough, TONE["log"], 1.45), 4, 0.35, 4.0),
        "warm_v": toned(upright(indoor), TONE["warm_v"], 1.15),
        "warm_h": toned(indoor, TONE["warm_h"], 1.15),
        "floor": toned(boards_photo("Planks012", 1100), TONE["floor"], 1.15),
        "rubble": whole("Bricks089", TONE["rubble"], 0.9),
        "shingle": whole("RoofingTiles014A", TONE["shingle"], 1.0),
        "rug": rug(),
        "glow": np.full((SIZE, SIZE, 3), (255.0, 184.0, 92.0)),
    }
    for name, a in tiles.items():
        assert name in MATS, name
        path = os.path.join(out, "isle_barn_%s.png" % name)
        Image.fromarray(np.clip(a, 0, 255).astype(np.uint8)).save(path, optimize=True)
        print("wrote", path)


if __name__ == "__main__":
    main()
