#!/usr/bin/env python3
"""Draw the leaf and bark pictures of the trees' cards.

    python3 tools/make_tree_cards.py

Writes assets/textures/cards/card_62..66 and lists them in cards.json. Every
leaf in them is cut from the library's CC0 leaf atlases (card_59 oak, card_60
laurel). Each picture is one spray: its stem is at the TOP edge and it grows
downwards, as the card shaders expect.
"""
import json
import os
import random

import numpy as np
from PIL import Image, ImageFilter, ImageDraw, ImageEnhance

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CARDS = os.path.join(ROOT, "assets", "textures", "cards")
SIZE = 1024                              # drawn large, stored at 512


def leaves_of(name, least=2000):
    """The single leaves of a library atlas, each upright with its tip up."""
    image = Image.open(os.path.join(CARDS, name)).convert("RGBA")
    solid = np.array(image)[:, :, 3] > 100
    seen = np.zeros_like(solid)
    out = []
    height, width = solid.shape
    for y0 in range(height):
        for x0 in range(width):
            if not solid[y0, x0] or seen[y0, x0]:
                continue
            todo, cells = [(y0, x0)], []
            seen[y0, x0] = True
            while todo:
                y, x = todo.pop()
                cells.append((y, x))
                for dy, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                    a, b = y + dy, x + dx
                    if 0 <= a < height and 0 <= b < width and solid[a, b] and not seen[a, b]:
                        seen[a, b] = True
                        todo.append((a, b))
            if len(cells) < least:
                continue
            ys, xs = [c[0] for c in cells], [c[1] for c in cells]
            leaf = image.crop((min(xs), min(ys), max(xs) + 1, max(ys) + 1))
            if leaf.height > leaf.width * 1.2:
                out.append(leaf)
    if not out:
        raise SystemExit("no leaves found in " + name)
    return out


def place(canvas, leaf, at, length, angle, shade, wide=1.0):
    """The leaf with its stalk at `at`, pointing at `angle` (0 = down)."""
    w = max(2, int(leaf.width * length / leaf.height * wide))
    piece = leaf.resize((w, max(2, int(length))), Image.LANCZOS)
    piece = ImageEnhance.Brightness(piece).enhance(shade)
    piece = piece.rotate(180)                # tip down
    # pad so that the stalk is the middle, then turn about it
    pad = Image.new("RGBA", (piece.width, piece.height * 2), (0, 0, 0, 0))
    pad.paste(piece, (0, piece.height))
    pad = pad.rotate(angle, resample=Image.BICUBIC, expand=True)
    canvas.alpha_composite(pad, (int(at[0] - pad.width / 2), int(at[1] - pad.height / 2)))


def spray(leaves, rng, count, length, twig, spread, wide=1.0):
    """A twig with side twigs, hung with leaves."""
    canvas = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    draw = ImageDraw.Draw(canvas)
    stems = [((SIZE / 2, 0), (SIZE / 2 + rng.uniform(-40, 40), SIZE * 0.78))]
    for k in range(7):
        t = 0.12 + 0.1 * k
        base = (SIZE / 2, SIZE * t)
        side = -1 if k % 2 else 1
        stems.append((base, (base[0] + side * rng.uniform(0.2, spread) * SIZE,
                             base[1] + rng.uniform(0.06, 0.2) * SIZE)))
    for a, b in stems:
        draw.line([a, b], fill=twig, width=9)
    spots = []
    for _ in range(count):
        a, b = rng.choice(stems)
        t = rng.uniform(0.15, 1.05)
        x = a[0] + (b[0] - a[0]) * t + rng.gauss(0, length * 0.25)
        y = a[1] + (b[1] - a[1]) * t + rng.gauss(0, length * 0.2)
        margin = length * 0.75
        spots.append((min(max(x, margin), SIZE - margin), min(max(y, 20), SIZE - length * 1.05)))
    for n, (x, y) in enumerate(spots):
        # the leaves drawn first lie at the back, in the shade of the rest
        shade = 0.55 + 0.6 * n / count + rng.uniform(-0.1, 0.12)
        place(canvas, rng.choice(leaves), (x, y), length * rng.uniform(0.75, 1.15),
              rng.gauss((x - SIZE / 2) / SIZE * 90, 38), shade, wide)
    return canvas


def frond(leaves, rng):
    """A length of date-palm frond: the midrib down the middle and the long
    stiff leaflets fanning from it towards the tip."""
    canvas = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    for k in range(23):
        y = SIZE * (-0.04 + k / 24.0)
        for side in (-1, 1):
            angle = side * rng.uniform(40, 56)
            place(canvas, rng.choice(leaves), (SIZE / 2 + side * 6, y + rng.uniform(-12, 12)),
                  SIZE * rng.uniform(0.52, 0.63), angle, rng.uniform(0.7, 1.2), 0.4)
    draw = ImageDraw.Draw(canvas)
    draw.line([(SIZE / 2, 0), (SIZE / 2, SIZE)], fill=(150, 134, 62, 255), width=16)
    return canvas


def noise(rng, size, sx, sy):
    """Tiling noise stretched to `sx` by `sy` texels, zero mean, unit spread."""
    fx, fy = np.meshgrid(np.fft.fftfreq(size), np.fft.fftfreq(size))
    band = np.exp(-((fx * sx) ** 2 + (fy * sy) ** 2) * 6.0)
    band[0, 0] = 0
    out = np.fft.ifft2(np.fft.fft2(rng.standard_normal((size, size))) * band).real
    return out / out.std()


def photo(path, size=512):
    return np.array(Image.open(os.path.join(ROOT, "assets", "textures", path)).convert("RGB")
                    .resize((size, size), Image.LANCZOS)).astype(float)


def spread(a):
    """Stretched to 0..1 between its darkest and brightest per cent."""
    lo, hi = np.percentile(a, (1, 99))
    return np.clip((a - lo) / max(hi - lo, 1e-6), 0, 1)


def bark(name):
    """Furrowed oak bark, photographed; its height (furrows dark and deep) is
    carried in the alpha channel for the relief in leaf.frag."""
    rgb = photo("bark_light.png")
    height = spread(rgb @ np.array([0.30, 0.59, 0.11]))
    height = np.array(Image.fromarray((height * 255).astype(np.uint8))
                      .filter(ImageFilter.GaussianBlur(1.2))).astype(float)
    save_opaque(rgb * 0.92, name, height)


def palm_trunk(name):
    """The lattice of old leaf bases on a date palm: pointed scales, each lit
    along its upper lip and dark underneath, grained with photographed fibres.
    Alpha: the height of the scales."""
    size = 512
    across, up = 5, 7
    y, x = np.mgrid[0:size, 0:size] / size
    a = x * across + y * up / 2
    b = x * across - y * up / 2
    fa, fb = a % 1.0, b % 1.0
    edge = np.minimum(np.minimum(fa, 1 - fa), np.minimum(fb, 1 - fb))
    inside = np.clip(edge * 6, 0, 1)
    lip = np.clip(1 - ((fa - fb) % 1.0), 0, 1)
    fibre = spread(photo("brown_tree_bark_rough_vertical_ridges_1_seamless.png")
                   @ np.array([0.30, 0.59, 0.11]))
    out = np.array((136.0, 100, 66)) * (0.55 + 0.75 * lip ** 1.5)[..., None]
    out *= (0.4 + 0.6 * inside)[..., None]
    out *= (0.45 + 1.1 * fibre)[..., None]
    height = inside * (0.45 + 0.4 * lip) + 0.15 * fibre
    save_opaque(out, name, np.clip(height, 0, 1) * 255)


def save_opaque(rgb, name, height):
    a = np.dstack([np.clip(rgb, 0, 255), np.clip(height, 0, 255)])
    Image.fromarray(a.astype(np.uint8), "RGBA").save(os.path.join(CARDS, name), optimize=True)
    print(name)


def finish(canvas, tone, name):
    """Colour the leaves towards `tone`, and give the clear parts the leaves'
    colour, so that the mipmaps do not darken their edges."""
    a = np.array(canvas.resize((512, 512), Image.LANCZOS)).astype(float)
    rgb, alpha = a[:, :, :3], a[:, :, 3]
    solid = alpha > 128
    mean = rgb[solid].mean(axis=0)
    rgb[:] = np.clip(rgb * (np.array(tone) / mean), 0, 255)
    rgb[alpha < 8] = np.array(tone)
    Image.fromarray(a.astype(np.uint8), "RGBA").save(os.path.join(CARDS, name), optimize=True)
    print("%s: %.0f %% covered" % (name, 100 * solid.mean()))


def main():
    oak = leaves_of("card_59_oak.png")
    laurel = leaves_of("card_60_laurel.png")
    cards = {
        "leaves_broad": (62, "card_62_leaves_broad.png"),
        "leaves_olive": (63, "card_63_leaves_olive.png"),
        "palm_frond": (64, "card_64_palm_frond.png"),
        "bark_old": (65, "card_65_bark_old.png"),
        "bark_palm": (66, "card_66_bark_palm.png"),
    }
    bark(cards["bark_old"][1])
    palm_trunk(cards["bark_palm"][1])
    rng = random.Random(62)
    finish(spray(oak, rng, 70, 240, (86, 66, 44, 255), 0.36, 1.05), (92, 112, 44),
           cards["leaves_broad"][1])
    rng = random.Random(63)
    finish(spray(laurel, rng, 150, 180, (104, 92, 74, 255), 0.38, 1.1), (112, 128, 84),
           cards["leaves_olive"][1])
    rng = random.Random(64)
    finish(frond(laurel, rng), (112, 128, 48), cards["palm_frond"][1])

    path = os.path.join(CARDS, "cards.json")
    with open(path, encoding="utf-8") as fh:
        table = json.load(fh)
    for name, (layer, file) in cards.items():
        table["cards"][name] = layer
        table["files"][name] = file
    with open(path + ".tmp", "w", encoding="utf-8") as fh:
        json.dump(table, fh, indent=1)
        fh.write("\n")
    os.replace(path + ".tmp", path)


if __name__ == "__main__":
    main()
