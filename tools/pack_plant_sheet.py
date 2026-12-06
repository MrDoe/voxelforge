#!/usr/bin/env python3
"""Compose the "meadow" plant sheet: one 512x512 RGBA card layer holding four
plants in a 2x2 grid (256 px each), cut from the CC0 3DTexel photo atlases.

    cell 0 (top left)      grass tuft: a fan of tall blades
    cell 1 (top right)     clover: a low patch of three-lobed leaves
    cell 2 (bottom left)   broad-leaf weed rosette
    cell 3 (bottom right)  fern-like frond with yellow flower sprigs

Plants stand with their foot at the bottom centre of their cell, facing up
the picture, with a few pixels of clear margin on every side so the mip
chain and the sampler never pull in the neighbour. The renderer picks a cell
per card (grass.vert / grass.frag); see AGENTS.md "meadow sheet".

Usage: python3 tools/pack_plant_sheet.py [--src DIR] [--out DIR]
"""
import argparse
import json
import math
import os
import random

from PIL import Image

LAYER = 67
CELL = 256
SRC_DEFAULT = "/home/christoph/code/plantcards-texel/maps"
# preview-sheet coordinates (a 512 px tile = one 2048 px atlas) -> boxes
F = 4


def load(src, stem):
    base = Image.open(os.path.join(src, "T_%s_basecolor_Jpeg.webp" % stem)
                      if os.path.exists(os.path.join(src, "T_%s_basecolor_Jpeg.webp" % stem))
                      else os.path.join(src, "T_%s_BaseColor.webp" % stem)).convert("RGB")
    op = Image.open(os.path.join(src, "T_%s_Opacity_Jpeg.webp" % stem)).convert("L")
    return Image.merge("RGBA", (*base.split(), op))


def cut(atlas, box, ox=0, oy=0):
    x0, y0, x1, y1 = [v * F for v in box]
    im = atlas.crop((x0 - ox * F, y0 - oy * F, x1 - ox * F, y1 - oy * F))
    bb = im.getchannel("A").point(lambda a: 255 if a > 40 else 0).getbbox()
    return im.crop(bb) if bb else im


def tone(im, k):
    r, g, b, a = im.split()
    f = lambda c: c.point(lambda v: max(0, min(255, int(v * k))))
    return Image.merge("RGBA", (f(r), f(g), f(b), a))


def stand(cell, im, height, foot_x, angle, rng, foot_y=None):
    """Scale `im` to `height` px tall, rotate about its bottom centre by
    `angle` degrees (clockwise), and paste it with the foot at (foot_x, bottom)."""
    w = max(2, int(im.width * height / im.height))
    im = im.resize((w, int(height)), Image.LANCZOS)
    pad = int(height)  # room to swing about the foot
    big = Image.new("RGBA", (w + 2 * pad, int(height) + pad), (0, 0, 0, 0))
    big.paste(im, (pad, 0))
    big = big.rotate(-angle, resample=Image.BICUBIC, center=(pad + w / 2, height))
    fy = CELL - 6 if foot_y is None else foot_y
    cell.alpha_composite(big, (int(foot_x - pad - w / 2), int(fy - height)))


def fan(cell, parts, n, hlo, hhi, spread, rng, xspread=34):
    for i in range(n):
        im = rng.choice(parts)
        t = (i + rng.uniform(-0.3, 0.3)) / max(1, n - 1) - 0.5
        ang = t * 2 * spread + rng.uniform(-6, 6)
        h = rng.uniform(hlo, hhi) * (1 - 0.35 * abs(t))
        stand(cell, tone(im, rng.uniform(0.62, 0.9)), h, CELL / 2 + t * xspread, ang, rng,
              foot_y=CELL - 6 - rng.uniform(0, 28))  # staggered feet: no straight base line


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--src", default=SRC_DEFAULT)
    ap.add_argument("--out", default=None)
    ap.add_argument("--layer", type=int, default=67)
    ap.add_argument("--name", default="meadow")
    ap.add_argument("--seed", type=int, default=7,
                    help="another seed gives another arrangement of the same plants")
    a = ap.parse_args()
    out = a.out or os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                                "assets", "textures", "cards")
    rng = random.Random(a.seed)

    grass = load(a.src, "Wild_Grass_01")
    clov2 = load(a.src, "Clover_02")
    clovl = load(a.src, "Clover_Leaf")
    weed = load(a.src, "Weed_Leaf")
    mim = load(a.src, "Mimosa")

    blades = [cut(grass, b) for b in [(5, 80, 55, 510), (95, 115, 145, 500),
                                      (200, 75, 245, 510), (275, 70, 310, 510),
                                      (345, 95, 415, 510), (430, 345, 505, 510)]]
    blades.append(cut(clov2, (570, 275, 640, 500), 512, 0))
    leaves = [cut(clov2, (535, 45, 750, 190), 512, 0), cut(clov2, (780, 45, 970, 225), 512, 0),
              cut(clov2, (765, 315, 955, 465), 512, 0),
              cut(clovl, (1080, 325, 1290, 480), 1024, 0), cut(clovl, (1305, 325, 1510, 480), 1024, 0)]
    weeds = [cut(weed, b, 0, 512) for b in [(20, 725, 115, 1015), (190, 730, 295, 1015),
                                           (360, 735, 450, 1015)]]
    fronds = [cut(mim, b, 512, 512) for b in [(535, 720, 665, 990), (705, 720, 840, 955),
                                              (870, 740, 995, 990)]]
    sprigs = [cut(mim, b, 512, 512) for b in [(590, 550, 640, 620), (690, 540, 725, 665),
                                              (930, 565, 975, 690)]]

    sheet = Image.new("RGBA", (2 * CELL, 2 * CELL), (0, 0, 0, 0))

    # 0: grass tuft - two rows of blades, the back row taller
    c = Image.new("RGBA", (CELL, CELL), (0, 0, 0, 0))
    fan(c, blades, 15, 150, 236, 34, rng, 46)
    fan(c, blades, 12, 110, 200, 40, rng, 40)
    sheet.alpha_composite(c, (0, 0))

    # 1: clover - leaves lying in a low mat, each on its own short stem
    c = Image.new("RGBA", (CELL, CELL), (0, 0, 0, 0))
    for i in range(9):
        t = (i + rng.uniform(-.3, .3)) / 8 - 0.5
        lf = tone(rng.choice(leaves), rng.uniform(0.85, 1.15))
        h = rng.uniform(48, 74)
        stand(c, lf, h, CELL / 2 + t * 120, t * 70 + rng.uniform(-12, 12), rng)
    sheet.alpha_composite(c, (CELL, 0))

    # 2: weed rosette - long leaves fanned up and out
    c = Image.new("RGBA", (CELL, CELL), (0, 0, 0, 0))
    fan(c, weeds, 6, 150, 230, 52, rng, 24)
    sheet.alpha_composite(c, (0, CELL))

    # 3: fern frond with yellow flower sprigs
    c = Image.new("RGBA", (CELL, CELL), (0, 0, 0, 0))
    fan(c, fronds, 5, 130, 210, 42, rng, 26)
    for i in range(2):
        t = (i - 0.5)
        stand(c, tone(rng.choice(sprigs), 0.9), rng.uniform(60, 85),
              CELL / 2 + t * 70, t * 32, rng)
    sheet.alpha_composite(c, (CELL, CELL))

    # opaque where the plant is: the photo's own edge softness is kept, but a
    # cutout from the atlas reads thin once it is scaled down
    r, g, b, al = sheet.split()
    al = al.point(lambda v: 0 if v < 20 else min(255, int(v * 1.35)))
    sheet = Image.merge("RGBA", (r, g, b, al))

    name = "card_%d_%s.png" % (a.layer, a.name)
    sheet.save(os.path.join(out, name))
    path = os.path.join(out, "cards.json")
    m = json.load(open(path))
    m["cards"][a.name] = a.layer
    m["files"][a.name] = name
    json.dump(m, open(path, "w"), indent=1, sort_keys=True)
    print("wrote", name)


if __name__ == "__main__":
    main()
