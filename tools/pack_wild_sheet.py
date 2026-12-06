#!/usr/bin/env python3
"""Compose the "wild" plant sheet: a second 512x512 RGBA layer holding four
plants of very different heights, cut from CC0 Poly Haven plant textures
(https://polyhaven.com, fetched into plantcards-polyhaven/ by tools/fetch_polyhaven_plants.py).

    cell 0 (top left)      tall wild grass, long slender blades
    cell 1 (top right)     short grass, a low dense tuft
    cell 2 (bottom left)   dandelion: toothed leaf rosette, two yellow heads on stalks
    cell 3 (bottom right)  wildflowers: orange daisies and yellow celandine on stalks

The renderer sizes each cell differently (see grass_cards.cpp), so the same
sheet gives a meadow of tall grass, short grass and flowers at their own heights.
Usage: python3 tools/pack_wild_sheet.py [--src DIR] [--out DIR]
"""
import argparse
import json
import os
import random
from collections import deque

import numpy as np
from PIL import Image, ImageDraw

LAYER = 68
CELL = 256


def load(src, name):
    d = Image.open(os.path.join(src, name + "_diff.jpg")).convert("RGB")
    a = Image.open(os.path.join(src, name + "_alpha.jpg")).convert("L")
    return Image.merge("RGBA", (*d.split(), a))


def components(im, minpx=900):
    """Cut-outs of every separate object in the atlas, masked to the object
    itself (neighbours' pixels inside its bounding box are cleared)."""
    a = np.asarray(im.getchannel("A")) > 128
    h, w = a.shape
    s = 2
    m = a[::s, ::s]
    lab = np.zeros(m.shape, np.int32)
    n = 0
    out = []
    for y0, x0 in zip(*np.nonzero(m & (lab == 0))):
        if lab[y0, x0]:
            continue
        n += 1
        q = deque([(y0, x0)])
        lab[y0, x0] = n
        ys, xs = [y0], [x0]
        while q:
            y, x = q.popleft()
            for dy, dx in ((1, 0), (-1, 0), (0, 1), (0, -1), (1, 1), (-1, -1), (1, -1), (-1, 1)):
                yy, xx = y + dy, x + dx
                if 0 <= yy < m.shape[0] and 0 <= xx < m.shape[1] and m[yy, xx] and not lab[yy, xx]:
                    lab[yy, xx] = n
                    q.append((yy, xx))
                    ys.append(yy)
                    xs.append(xx)
        if len(ys) * s * s < minpx:
            continue
        x0_, x1_, y0_, y1_ = min(xs) * s, max(xs) * s + s, min(ys) * s, max(ys) * s + s
        full = np.kron(lab == n, np.ones((s, s), bool))
        crop = im.crop((x0_, y0_, x1_, y1_))
        mask = Image.fromarray((full[y0_:y1_, x0_:x1_] * 255).astype(np.uint8))
        r, g, b, al = crop.split()
        out.append(Image.merge("RGBA", (r, g, b, Image.composite(al, Image.new("L", al.size, 0), mask))))
    return out


def mean_rgb(c):
    px = np.asarray(c).reshape(-1, 4)
    px = px[px[:, 3] > 128][:, :3]
    return px.mean(0) if len(px) else np.zeros(3)


def tone(im, k, grade=(1.0, 1.0, 1.0)):
    r, g, b, a = im.split()
    f = lambda c, m: c.point(lambda v: max(0, min(255, int(v * k * m))))
    return Image.merge("RGBA", (f(r, grade[0]), f(g, grade[1]), f(b, grade[2]), a))


def stand(cell, im, height, foot_x, angle, foot_y=None):
    w = max(2, int(im.width * height / im.height))
    im = im.resize((w, int(height)), Image.LANCZOS)
    pad = int(height)
    big = Image.new("RGBA", (w + 2 * pad, int(height) + pad), (0, 0, 0, 0))
    big.paste(im, (pad, 0))
    big = big.rotate(-angle, resample=Image.BICUBIC, center=(pad + w / 2, height))
    fy = CELL - 6 if foot_y is None else foot_y
    cell.alpha_composite(big, (int(foot_x - pad - w / 2), int(fy - height)))


def head(cell, im, size, cx, cy):
    s = size / max(im.size)
    im = im.resize((max(2, int(im.width * s)), max(2, int(im.height * s))), Image.LANCZOS)
    cell.alpha_composite(im, (int(cx - im.width / 2), int(cy - im.height / 2)))


def stalk(cell, x0, y0, x1, y1, col=(88, 118, 52), w=3):
    d = ImageDraw.Draw(cell)
    n = 12
    pts = [(x0 + (x1 - x0) * t + 6 * (t * (1 - t)) * (x1 - x0 > 0 or -1),
            y0 + (y1 - y0) * t) for t in (i / n for i in range(n + 1))]
    d.line(pts, fill=col + (255,), width=w, joint="curve")


def thin(im, k):
    """The same blade, narrower: fine meadow grass is slimmer than the photo."""
    return im.resize((max(2, int(im.width * k)), im.height), Image.LANCZOS)


def _ss(size, draw):
    """Draw at 4x and shrink, so small flowers keep clean edges."""
    big = Image.new("RGBA", (size * 4, size * 4), (0, 0, 0, 0))
    draw(ImageDraw.Draw(big), size * 4, big)
    return big.resize((size, size), Image.LANCZOS)


def daisy(rng, size, kind):
    """White ox-eye daisy (kind 0) or a small yellow flower (kind 1)."""
    import math

    def draw(d, S, img):
        n = 15 if kind == 0 else 7
        for i in range(n):
            a = 2 * math.pi * (i + rng.uniform(-.15, .15)) / n
            rx, ry = S * 0.24, S * (0.075 if kind == 0 else 0.13)
            cx, cy = S / 2 + S * 0.27, S / 2
            petal = Image.new("RGBA", (S, S), (0, 0, 0, 0))
            pd = ImageDraw.Draw(petal)
            col = (246, 246, 240, 255) if kind == 0 else (250, 214, 40, 255)
            pd.ellipse((cx - rx, cy - ry, cx + rx, cy + ry), fill=col)
            pd.line((S / 2, S / 2, cx, cy), fill=(205, 205, 195, 255) if kind == 0 else (225, 175, 20, 255),
                    width=max(1, S // 90))
            img.alpha_composite(petal.rotate(-math.degrees(a), resample=Image.BICUBIC))
        r = S * 0.12
        d.ellipse((S / 2 - r, S / 2 - r, S / 2 + r, S / 2 + r), fill=(232, 180, 20, 255))
        r2 = r * 0.55
        d.ellipse((S / 2 - r2, S / 2 - r2, S / 2 + r2, S / 2 + r2), fill=(190, 130, 10, 255))
    return _ss(size, draw)


def clover_head(rng):
    """A red-clover head: a dome of small violet florets."""
    import math

    def draw(d, S, img):
        for _ in range(46):
            a = rng.uniform(0, 2 * math.pi)
            r = S * 0.34 * math.sqrt(rng.uniform(0, 1))
            cx, cy = S / 2 + math.cos(a) * r, S / 2 + math.sin(a) * r * 0.9
            k = 0.78 + 0.5 * (1 - r / (S * 0.34))
            col = (int(150 * k), int(70 * k), int(170 * k), 255)
            fr = S * 0.075
            d.ellipse((cx - fr, cy - fr * 1.3, cx + fr, cy + fr * 1.3), fill=col)
    return _ss(64, draw)


def spike(cell, rng, x, y, length):
    """A pink flower spike: small florets climbing the top of a stalk."""
    d = ImageDraw.Draw(cell)
    for i in range(34):
        t = i / 33
        fx = x + rng.uniform(-5, 5) * (1 - t * 0.6)
        fy = y + t * length
        r = 3.4 - 1.6 * t
        k = rng.uniform(0.85, 1.1)
        d.ellipse((fx - r, fy - r, fx + r, fy + r),
                  fill=(min(255, int(214 * k)), int(80 * k), min(255, int(150 * k)), 255))


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--src", default="/home/christoph/code/plantcards-polyhaven")
    ap.add_argument("--out", default=None)
    ap.add_argument("--layer", type=int, default=68)
    ap.add_argument("--name", default="wild")
    ap.add_argument("--seed", type=int, default=11,
                    help="another seed gives another arrangement of the same plants")
    a = ap.parse_args()
    out = a.out or os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                                "assets", "textures", "cards")
    rng = random.Random(a.seed)

    grass = components(load(a.src, "grass_medium_02"))
    blades = [c for c in grass if c.height > 5 * c.width and c.height > 500
              and mean_rgb(c)[1] > mean_rgb(c)[0] - 12]
    dand = components(load(a.src, "dandelion_01"))
    heads_d = [c for c in dand if 0.8 < c.width / c.height < 1.25 and c.width > 250
               and mean_rgb(c)[0] > 170 and mean_rgb(c)[2] < 90]
    leaves_d = [c for c in dand if c.height > 400 and mean_rgb(c)[1] > mean_rgb(c)[0] - 5
                and mean_rgb(c)[0] < 150 and c.height > 1.4 * c.width]
    gaz = components(load(a.src, "flower_gazania"))
    daisies = [c for c in gaz if 0.8 < c.width / c.height < 1.25 and c.width > 300
               and mean_rgb(c)[0] > 140]
    cel = components(load(a.src, "celandine_01"))
    yel = [c for c in cel if 0.7 < c.width / c.height < 1.4 and 120 < c.width < 500
           and mean_rgb(c)[0] > 170 and mean_rgb(c)[2] < 90]
    hearts = [c for c in cel if 0.7 < c.width / c.height < 1.4 and c.width > 250
              and mean_rgb(c)[1] > mean_rgb(c)[0] and mean_rgb(c)[1] < 140]
    print("blades %d dandelion heads %d leaves %d daisies %d celandine %d hearts %d" %
          (len(blades), len(heads_d), len(leaves_d), len(daisies), len(yel), len(hearts)))
    assert blades and heads_d and leaves_d and daisies and yel

    sheet = Image.new("RGBA", (2 * CELL, 2 * CELL), (0, 0, 0, 0))
    fine = [thin(bl, rng.uniform(0.35, 0.55)) for bl in blades for _ in range(2)]
    green = (0.52, 0.95, 0.34)

    def fan(cell, parts, n, hlo, hhi, spread, xs, lo, hi):
        for i in range(n):
            t = (i + rng.uniform(-.3, .3)) / max(1, n - 1) - 0.5
            stand(cell, tone(rng.choice(parts), rng.uniform(lo, hi), green),
                  rng.uniform(hlo, hhi) * (1 - 0.3 * abs(t)),
                  CELL / 2 + t * xs, t * 2 * spread + rng.uniform(-6, 6),
                  foot_y=CELL - 6 - rng.uniform(0, 28))  # staggered feet: no straight base line

    # 0: tall fine grass with a few seed stalks
    c = Image.new("RGBA", (CELL, CELL), (0, 0, 0, 0))
    fan(c, fine, 34, 150, 240, 26, 62, 0.4, 0.62)
    for i in range(4):
        x = CELL / 2 + rng.uniform(-40, 40)
        stalk(c, CELL / 2 + (x - CELL / 2) * 0.4, CELL - 8, x, rng.uniform(40, 80), col=(150, 150, 85), w=2)
    sheet.alpha_composite(c, (0, 0))

    # 1: short fine grass, dense
    c = Image.new("RGBA", (CELL, CELL), (0, 0, 0, 0))
    fan(c, fine, 48, 60, 125, 52, 112, 0.42, 0.66)
    sheet.alpha_composite(c, (CELL, 0))

    # 2: daisies and small yellow flowers on thin stalks, among grass
    c = Image.new("RGBA", (CELL, CELL), (0, 0, 0, 0))
    fan(c, fine, 22, 60, 130, 44, 80, 0.4, 0.62)
    spots = [(70, 96, 0), (166, 70, 0), (112, 170, 0), (206, 150, 1), (40, 140, 1)]
    for x, top, kind in spots:
        stalk(c, CELL / 2 + (x - CELL / 2) * 0.3, CELL - 8, x, top + 6, w=2)
        sz = rng.randint(26, 34) if kind == 0 else rng.randint(18, 24)
        head(c, daisy(rng, sz, kind), sz, x, top)
    sheet.alpha_composite(c, (0, CELL))

    # 3: purple clover heads, pink spikes, yellow flowers
    c = Image.new("RGBA", (CELL, CELL), (0, 0, 0, 0))
    fan(c, fine, 22, 60, 130, 44, 80, 0.4, 0.62)
    for x, top in ((64, 100), (176, 84), (130, 160)):
        stalk(c, CELL / 2 + (x - CELL / 2) * 0.3, CELL - 8, x, top + 8, w=2)
        head(c, clover_head(rng), rng.randint(22, 28), x, top)
    for x, top in ((110, 52),):
        stalk(c, CELL / 2 + (x - CELL / 2) * 0.3, CELL - 8, x, top, w=2)
        spike(c, rng, x, top + 4, 60)
    for x, top in ((210, 170), (36, 176)):
        stalk(c, CELL / 2 + (x - CELL / 2) * 0.3, CELL - 8, x, top + 6, w=2)
        head(c, tone(rng.choice(yel), 1.0), 22, x, top)
    sheet.alpha_composite(c, (CELL, CELL))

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
