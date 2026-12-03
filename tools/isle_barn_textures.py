#!/usr/bin/env python3
"""Cut LighthouseIsle's barn textures out of its reference picture.

    python3 tools/isle_barn_textures.py REFERENCE.png [--scenery DIR]

tools/isle_barn.py builds the barn in the picture's own proportions, and CAMERA
below is the viewpoint that picture was solved to. So a patch of the picture can
be laid flat on the wall, beam or floor it shows: the broad sunlight baked into
it is evened out, it is made to repeat, and each material is brought to the tone
in TONE. The rug keeps its own place in the world, so it appears once, whole.
Stone and shingles come from CC0 ambientCG photos (as isle_building_textures.py).
"""
import argparse
import json
import math
import os
import random
import sys

import numpy as np
from PIL import Image, ImageFilter

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from isle_barn import MATS, ORIGIN_X, ORIGIN_Z, ROOT, RUG_BOX, TEXTURE_SCALE  # noqa: E402
from isle_building_textures import maps  # noqa: E402

SIZE = 512
# the solved viewpoint of the reference, in barn axes: position, yaw, pitch
# (radians) and focal length in pixels at 1388 x 1133
CAMERA = (3.043, 1.202, -4.826, -0.42901, 0.22267, 981.21)
PICTURE = (1388, 1133)

# mean colour of each texture (sRGB 0..255); tuned so that the lit renders match
TONE = {
    "plank": (132, 108, 84), "log": (112, 92, 74), "beam": (128, 106, 85),
    "post": (134, 111, 89), "warm_v": (128, 86, 52), "warm_h": (122, 81, 48),
    "floor": (136, 96, 62), "rubble": (122, 112, 98), "shingle": (124, 80, 55),
}


class Picture:
    def __init__(self, path):
        im = Image.open(path).convert("RGB").resize(PICTURE, Image.LANCZOS)
        self.a = np.asarray(im, np.float64)

    def sample(self, X, Y, Z):
        """Colours seen at barn points (arrays), bilinear."""
        cx, cy, cz, yaw, pitch, f = CAMERA
        fwd = (math.sin(yaw) * math.cos(pitch), math.sin(pitch), math.cos(yaw) * math.cos(pitch))
        right = (math.cos(yaw), 0.0, -math.sin(yaw))
        up = np.cross(fwd, right)
        d = np.stack([X - cx, Y - cy, Z - cz], axis=-1)
        z = d @ np.array(fwd)
        u = np.clip(PICTURE[0] / 2 + f * (d @ np.array(right)) / z, 0, PICTURE[0] - 1.001)
        v = np.clip(PICTURE[1] / 2 - f * (d @ up) / z, 0, PICTURE[1] - 1.001)
        i, j = u.astype(int), v.astype(int)
        s, t = (u - i)[..., None], (v - j)[..., None]
        a = self.a
        return ((a[j, i] * (1 - s) + a[j, i + 1] * s) * (1 - t) +
                (a[j + 1, i] * (1 - s) + a[j + 1, i + 1] * s) * t)


def blur(a, radius):
    img = Image.fromarray(np.clip(a, 0, 255).astype(np.uint8))
    return np.asarray(img.filter(ImageFilter.GaussianBlur(radius)), np.float64)


def even_light(a, radius, amount=0.85):
    """Take out light and shade broader than `radius` texels."""
    lum = a @ np.array([0.2126, 0.7152, 0.0722])
    broad = np.maximum(blur(lum, radius), 8.0)
    return np.clip(a * ((lum.mean() / broad) ** amount)[..., None], 0, 255)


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
    """Mean colour `tone`, the picture's own light and dark kept."""
    mean = a.reshape(-1, 3).mean(0)
    out = a * (np.array(tone) / np.maximum(mean, 1.0))
    m = out.reshape(-1, 3).mean(0)
    return np.clip(m + (out - m) * contrast, 0, 255)


def resize(a, w, h):
    return np.asarray(Image.fromarray(np.clip(a, 0, 255).astype(np.uint8)).resize(
        (w, h), Image.LANCZOS), np.float64)


def face_z(pic, x0, x1, y0, y1, z, w, h):
    """A patch of a face that looks at the viewer; row 0 is the top (largest y)."""
    X = x0 + (np.arange(w) + 0.5) / w * (x1 - x0)
    Y = y1 - (np.arange(h) + 0.5) / h * (y1 - y0)
    XX, YY = np.meshgrid(X, Y)
    return pic.sample(XX, YY, np.full_like(XX, z))


def plank(pic):
    """Vertical boards, from the wall below the lantern. Their joints keep their
    places along the wall: a column of the tile is a world x."""
    scale = TEXTURE_SCALE["plank"]
    m = 40
    n = SIZE + m
    x = math.floor((ORIGIN_X + 1.9) / scale) * scale + (np.arange(n) + 0.5) / SIZE * scale
    X = ORIGIN_X - x
    Y = 2.18 - (np.arange(n) + 0.5) / n * 1.72
    XX, YY = np.meshgrid(X, Y)
    a = pic.sample(XX, YY, np.zeros_like(XX))
    a = seamless(even_light(a, 34), m, m)
    return toned(resize(a, SIZE, SIZE), TONE["plank"], 1.08)


def strips(pic, boxes, z, horizontal):
    """Several runs of one beam or post face laid side by side into a tile."""
    each = SIZE // len(boxes)
    m = 18
    parts = []
    for x0, x1, y0, y1 in boxes:
        if horizontal:
            a = face_z(pic, x0, x1, y0, y1, z, SIZE + 40, each + m)
            a = seamless(even_light(a, 30), 40, 0)
        else:
            a = face_z(pic, x0, x1, y0, y1, z, each + m, SIZE + 40)
            a = seamless(even_light(a, 30), 0, 40)
        parts.append(a)
    axis = 0 if horizontal else 1
    parts = [np.moveaxis(p, axis, 0) for p in parts]
    t = np.linspace(0, 1, m)[:, None, None]
    for i, p in enumerate(parts):          # blend each strip's end into the next
        prev = parts[i - 1]
        p[:m] = p[:m] * t + prev[-m:] * (1 - t)
    out = np.concatenate([p[:each] for p in parts], axis=0)
    return resize(np.moveaxis(out, 0, axis), SIZE, SIZE)


def beam(pic):
    boxes = [(a, a + 1.55, 4.13, 4.52) for a in (-2.35, -0.75, 0.85)]
    boxes.append((0.6, 2.15, 4.14, 4.5))
    return toned(strips(pic, boxes, -0.12, True), TONE["beam"], 1.05)


def post(pic):
    boxes = [(3.27, 3.63, y, y + 1.25) for y in (0.12, 1.37, 2.62)]
    return toned(strips(pic, boxes, -0.27, False), TONE["post"], 1.05)


def log(base):
    """Horizontal logs: the beam grain with a dark joint every quarter tile."""
    a = base.copy()
    rows = np.arange(SIZE)
    for k in range(4):
        d = np.minimum(np.abs(rows - (k * SIZE / 4 + 10)), SIZE - np.abs(rows - (k * SIZE / 4 + 10)))
        shade = 1.0 - 0.68 * np.exp(-(d / 4.5) ** 2) + 0.12 * np.exp(-((d - 12) / 5.0) ** 2)
        a *= shade[:, None, None]
    return toned(a, TONE["log"], 1.0)


def boards(base, tone, vertical, count):
    """A warmer indoor version of a wood tile, with board joints."""
    a = base.copy()
    pos = np.arange(SIZE)
    for k in range(count):
        at = k * SIZE / count + 5
        d = np.minimum(np.abs(pos - at), SIZE - np.abs(pos - at))
        shade = 1.0 - 0.55 * np.exp(-(d / 2.6) ** 2)
        tint = 1.0 + 0.09 * math.sin(k * 2.7 + 0.6)
        band = (pos >= k * SIZE / count) & (pos < (k + 1) * SIZE / count)
        shade = np.where(band, shade * tint, shade)
        a *= shade[None, :, None] if vertical else shade[:, None, None]
    return toned(a, tone, 1.05)


def floor(base):
    """Floor boards from the beam grain: the hall floor is seen too flat in the
    picture to be cut out of it."""
    return boards(base, TONE["floor"], False, 5)


def rug():
    """A striped rag rug in one tile that holds it whole, where the barn has it:
    columns are world x, rows world z (a floor is projected from above). The
    colours are the picture's rug."""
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
    speck = np.random.default_rng(9)
    a = a * (0.82 + 0.36 * speck.random((SIZE, SIZE, 1)))
    edge = (X[None, :] - X0 < 0.07) | (X1 - X[None, :] < 0.07)
    edge = np.repeat(edge, SIZE, axis=0) | np.repeat(((Z - Z0 < 0.08) | (Z1 - Z < 0.08))[:, None], SIZE, axis=1)
    a[edge] *= 0.45
    return np.clip(a, 0, 255)


def photo(asset, tone, relief):
    m = maps(asset)
    a = np.asarray(m["color"], np.float64)
    if "ambientocclusion" in m:
        a *= (1 - relief * (1 - np.asarray(m["ambientocclusion"], np.float64)[..., :1] / 255))
    return toned(even_light(a, 70), tone, 1.1)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("reference")
    ap.add_argument("--scenery", default=os.path.join(ROOT, "scenery", "LighthouseIsle"))
    args = ap.parse_args()
    TONE.update(json.loads(os.environ.get("VF_BARN_TONE", "{}")))
    out = os.path.join(args.scenery, "textures")
    os.makedirs(out, exist_ok=True)
    pic = Picture(args.reference)
    b = beam(pic)
    p = plank(pic)
    tiles = {
        "plank": p,
        "beam": b,
        "post": post(pic),
        "log": log(b),
        "warm_v": boards(p, TONE["warm_v"], True, 6),
        "warm_h": boards(b, TONE["warm_h"], False, 6),
        "floor": floor(b),
        "rubble": photo("Bricks089", TONE["rubble"], 0.9),
        "shingle": photo("RoofingTiles014A", TONE["shingle"], 1.0),
        "rug": rug(),
        "glow": np.full((SIZE, SIZE, 3), (255.0, 184.0, 92.0)),
    }
    for name, a in tiles.items():
        assert name in MATS, name
        path = os.path.join(out, "isle_barn_%s.png" % name)
        image = Image.fromarray(np.clip(a, 0, 255).astype(np.uint8))
        if name in ("plank", "beam", "post", "log", "warm_v", "warm_h", "floor"):
            image = image.filter(ImageFilter.GaussianBlur(0.9))
        image.save(path, optimize=True)
        print("wrote", path)


if __name__ == "__main__":
    main()
