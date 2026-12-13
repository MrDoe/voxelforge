#!/usr/bin/env python3
"""LighthouseIsle's cut wood as photo-textured models (micro/isle_*.glb).

    python3 tools/isle_logs.py [--out DIR] [NAME...]

Sawn ends are photographs of real log ends (ambientCG TreeEnd001-004, CC0,
cached like the building textures), the bark is assets/textures/bark_light.png.
A model may carry one colour and one normal picture, so each is an atlas of
four tiles: bark | end A / end B | split wood. tools/blender_logs.py shapes
the logs with the outline of the photographed ends.
"""
import argparse
import io
import json
import math
import os
import subprocess
import sys
import tempfile
import zipfile

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from isle_building_textures import download  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ANGLES = 96
TILE = 1024  # px per atlas tile


def end_photo(asset):
    """Colour, normal and outline of one photographed log end."""
    with zipfile.ZipFile(download(asset, "2K")) as z:
        read = {kind: Image.open(io.BytesIO(z.read("%s_2K-JPG_%s.jpg" % (asset, kind))))
                for kind in ("Color", "NormalGL", "Opacity")}
    mask = np.asarray(read["Opacity"].convert("L")) > 128
    ys, xs = np.nonzero(mask)
    cx, cy = xs.mean(), ys.mean()
    h, w = mask.shape
    radii = []
    for k in range(ANGLES):  # anticlockwise from the picture's right
        a = 2 * math.pi * k / ANGLES
        dx, dy = math.cos(a), -math.sin(a)
        r = 0.0
        while r < w:
            x, y = int(cx + dx * (r + 1)), int(cy + dy * (r + 1))
            if not (0 <= x < w and 0 <= y < h) or not mask[y, x]:
                break
            r += 1.0
        radii.append(r)
    radii = np.array(radii)
    # crop to the log, so the tile is filled with wood
    reach = int(radii.max()) + 6
    box = (int(cx) - reach, int(cy) - reach, int(cx) + reach, int(cy) + reach)
    colour = read["Color"].convert("RGB").crop(box).resize((TILE, TILE), Image.LANCZOS)
    normal = read["NormalGL"].convert("RGB").crop(box).resize((TILE, TILE), Image.LANCZOS)
    mean = radii.mean()
    return colour, normal, {"radii": list(radii / mean), "tile": float(mean / (2 * reach))}


def normal_from(grey, strength):
    """A tangent-space (OpenGL) normal map from brightness taken as height."""
    h = grey.astype(np.float32) / 255.0
    dx = (np.roll(h, -1, 1) - np.roll(h, 1, 1)) * strength
    dy = (np.roll(h, 1, 0) - np.roll(h, -1, 0)) * strength
    n = np.dstack((-dx, -dy, np.ones_like(h)))
    n /= np.linalg.norm(n, axis=2, keepdims=True)
    return Image.fromarray(((n * 0.5 + 0.5) * 255).astype(np.uint8))


def bark_tile():
    bark = Image.open(os.path.join(ROOT, "assets", "textures", "bark_light.png")).convert("RGB")
    bark = bark.resize((TILE, TILE), Image.LANCZOS)
    return bark, normal_from(np.asarray(bark.convert("L")), 5.0)


def split_tile():
    """Freshly split wood: the long fibres of a bark photo in the pale colour of
    the inside of the trunk."""
    src = Image.open(os.path.join(ROOT, "assets", "textures",
                                  "brown_tree_bark_rough_vertical_ridges_1_seamless.png"))
    grey = np.asarray(src.convert("L").resize((TILE, TILE), Image.LANCZOS), dtype=np.float32)
    fibre = (grey - grey.mean()) / (grey.std() + 1e-6)
    rng = np.random.default_rng(7)
    streak = np.repeat(rng.normal(0, 1, (1, TILE)), TILE, 0)  # the grain runs up
    tone = 1.0 + 0.085 * fibre + 0.035 * streak + rng.normal(0, 0.025, (TILE, TILE))
    rgb = np.clip(np.dstack([tone * c for c in (193.0, 150.0, 101.0)]), 0, 255)
    return (Image.fromarray(rgb.astype(np.uint8)),
            normal_from(np.asarray(Image.fromarray(rgb.astype(np.uint8)).convert("L")), 3.0))


def atlas(ends, size, path):
    """Writes PATH_color.jpg and PATH_normal.png; returns the ends' outlines."""
    a, b = end_photo(ends[0]), end_photo(ends[1])
    tiles = [(bark_tile(), (0, 0)), ((a[0], a[1]), (1, 0)), ((b[0], b[1]), (0, 1)),
             (split_tile(), (1, 1))]
    colour = Image.new("RGB", (2 * TILE, 2 * TILE))
    normal = Image.new("RGB", (2 * TILE, 2 * TILE), (128, 128, 255))
    for (c, n), (i, j) in tiles:
        colour.paste(c, (i * TILE, j * TILE))
        normal.paste(n, (i * TILE, j * TILE))
    colour.resize((size, size), Image.LANCZOS).save(path + "_color.jpg", quality=92)
    normal.resize((size, size), Image.LANCZOS).save(path + "_normal.png")
    return [a[2], b[2]]


MODELS = {  # name: (end photos, atlas px)
    "isle_round": (("TreeEnd004", "TreeEnd002"), 1024),
    "isle_round_half": (("TreeEnd004", "TreeEnd002"), 1024),
    "isle_woodpile": (("TreeEnd002", "TreeEnd003"), 2048),
    "isle_chopblock": (("TreeEnd003", "TreeEnd002"), 2048),
    "isle_benchlog": (("TreeEnd002", "TreeEnd003"), 2048),
}


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--out", default=os.path.join(ROOT, "scenery", "LighthouseIsle", "micro"))
    ap.add_argument("names", nargs="*", default=list(MODELS))
    args = ap.parse_args()
    work = tempfile.mkdtemp(prefix="vf_logs_")
    for name in args.names or list(MODELS):
        ends, size = MODELS[name]
        base = os.path.join(work, name)
        info = {"ends": atlas(ends, size, base)}
        with open(base + ".json", "w") as f:
            json.dump(info, f)
        out = os.path.join(os.path.abspath(args.out), name + ".glb")
        env = dict(os.environ, PATH="/usr/bin:/bin")  # or Blender takes the wrong python
        p = subprocess.run(["blender", "-b", "--python", os.path.join(ROOT, "tools", "blender_logs.py"),
                            "--", name, base, out], env=env, capture_output=True, text=True)
        lines = [l for l in p.stdout.splitlines() if l.startswith("logs:")]
        if p.returncode or not lines:
            raise SystemExit(p.stdout[-3000:] + p.stderr[-3000:])
        print("\n".join(lines))


if __name__ == "__main__":
    main()
