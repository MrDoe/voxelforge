#!/usr/bin/env python3
"""Make the textures of LighthouseIsle's house and barn from CC0 ambientCG
photos: python3 tools/isle_building_textures.py [--scenery DIR]

The renderer reads only the colour of a texture, so the relief that makes tile
courses, boards and stones readable is folded into the colour: ambient occlusion
and the hollows of the height map darken it. Downloads are cached in
~/.cache/vf_textures; the results are textures/isle_bld_*.png (512 px).
"""
import argparse
import io
import os
import urllib.request
import zipfile

import numpy as np
from PIL import Image, ImageFilter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CACHE = os.path.expanduser("~/.cache/vf_textures")
SIZE = 512

# name -> asset, quarter turn (boards upright), relief strength, gain, tint
TEXTURES = {
    "tiles":   ("RoofingTiles014A", False, 1.0, 1.00, (1.00, 0.94, 0.90)),
    "plaster": ("Plaster007",       False, 0.6, 0.97, (1.00, 0.95, 0.85)),
    "beam":    ("Planks037A",       True,  0.8, 0.95, (1.00, 0.92, 0.84)),
    "stone":   ("Bricks089",        False, 0.9, 0.92, (0.98, 0.98, 1.00)),
    "thatch":  ("ThatchedRoof001A", False, 0.9, 1.22, (1.10, 0.98, 0.76)),
    "boards":  ("Planks033B",       True,  0.9, 0.90, (1.00, 0.80, 0.66)),
    "floor":   ("WoodFloor043",     False, 0.7, 1.15, (1.00, 0.96, 0.90)),
    "trim":    ("Planks021",        True,  0.7, 0.86, (0.96, 0.92, 0.82)),
    "cloth":   ("Fabric030",        False, 0.7, 0.85, (1.00, 0.40, 0.34)),
}


def download(asset, size="1K"):
    os.makedirs(CACHE, exist_ok=True)
    path = os.path.join(CACHE, "%s_%s-JPG.zip" % (asset, size))
    if not (os.path.exists(path) and os.path.getsize(path) > 10000):
        url = "https://ambientcg.com/get?file=%s_%s-JPG.zip" % (asset, size)
        print("  downloading", url)
        req = urllib.request.Request(url, headers={"User-Agent": "texture-fetch/1.0"})
        with urllib.request.urlopen(req, timeout=180) as r:
            data = r.read()
        with open(path, "wb") as fh:
            fh.write(data)
    return path


def maps(asset):
    """The maps of an asset that matter here, by kind."""
    out = {}
    with zipfile.ZipFile(download(asset)) as z:
        for name in z.namelist():
            low = name.lower()
            for kind in ("color", "ambientocclusion", "displacement"):
                if low.endswith("_%s.jpg" % kind):
                    image = Image.open(io.BytesIO(z.read(name))).convert("RGB")
                    out[kind] = image.resize((SIZE, SIZE), Image.LANCZOS)
    if "color" not in out:
        raise SystemExit("no colour map in " + asset)
    return out


def wrapped_blur(a, radius):
    """Gaussian blur of a tile: its edges continue on the far side."""
    pad = radius * 3
    big = np.pad(a, pad, mode="wrap")
    img = Image.fromarray(np.clip(big * 255, 0, 255).astype(np.uint8))
    blurred = np.asarray(img.filter(ImageFilter.GaussianBlur(radius)), np.float64) / 255
    return blurred[pad:-pad, pad:-pad]


def even_light(a):
    """Take out broad light and dark patches; the tile still wraps."""
    lum = a @ np.array([0.2126, 0.7152, 0.0722])
    broad = wrapped_blur(lum, 70)
    return np.clip(a * (lum.mean() / np.maximum(broad, 1e-3))[..., None], 0, 1)


def cut_where_calm(a):
    """Shift a repeating tile so that its edges fall inside a board or stone,
    not along a joint (a repeating image may be cut anywhere)."""
    for axis in (0, 1):
        step = np.abs(a - np.roll(a, 1, axis=axis)).mean(axis=(1 - axis, 2))
        calm = np.argsort(step)[len(step) // 3]
        a = np.roll(a, -int(calm), axis=axis)
    return a


def build(asset, turn, relief, gain, tint):
    m = maps(asset)
    colour = np.asarray(m["color"], np.float64) / 255
    shade = np.ones(colour.shape[:2])
    if "ambientocclusion" in m:
        ao = np.asarray(m["ambientocclusion"], np.float64)[..., 0] / 255
        shade *= 1 - relief * (1 - ao)
    if "displacement" in m:
        h = np.asarray(m["displacement"], np.float64)[..., 0] / 255
        spread = max(h.std(), 1e-3)
        # lower than its surroundings: a joint or a gap; higher: a lit edge
        hollow = np.clip((h - wrapped_blur(h, 6)) / spread, -1.5, 0.8)
        shade *= 1 + 0.22 * relief * hollow
    out = colour * shade[..., None]
    # keep the photo's brightness, then the chosen gain and tint
    out *= colour.mean() / max(out.mean(), 1e-3)
    out = np.clip(out * gain * np.array(tint), 0, 1)
    out = cut_where_calm(even_light(out))
    image = Image.fromarray(np.round(out * 255).astype(np.uint8))
    return image.transpose(Image.ROTATE_90) if turn else image


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--scenery", default=os.path.join(ROOT, "scenery", "LighthouseIsle"))
    args = ap.parse_args()
    out = os.path.join(args.scenery, "textures")
    os.makedirs(out, exist_ok=True)
    for name, spec in TEXTURES.items():
        dest = os.path.join(out, "isle_bld_%s.png" % name)
        build(*spec).save(dest, optimize=True)
        print("wrote", dest)


if __name__ == "__main__":
    main()
