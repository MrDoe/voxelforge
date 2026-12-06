#!/usr/bin/env python3
"""Darker olive ground for the isle's meadow, with bare soil showing in patches.
PIL only. Seamless: the mask is value noise tiled 3x3, smoothed, and its middle tile cropped."""
import random
import sys
from PIL import Image, ImageChops, ImageFilter

root = sys.argv[1]
SIZE = 1024

def load(name):
    return Image.open(f"{root}/assets/textures/{name}").convert("RGB").resize((SIZE, SIZE), Image.LANCZOS)

def tile_noise(cells, seed):
    rnd = random.Random(seed)
    base = Image.new("L", (cells, cells))
    base.putdata([rnd.randrange(256) for _ in range(cells * cells)])
    big = Image.new("L", (cells * 3, cells * 3))
    for ty in range(3):
        for tx in range(3):
            big.paste(base, (tx * cells, ty * cells))
    big = big.resize((SIZE * 3, SIZE * 3), Image.BICUBIC)
    return big.crop((SIZE, SIZE, SIZE * 2, SIZE * 2))

def make(src, out, tone, soil_lo, soil_hi, seed):
    g, soil = load(src), load("soil_dark.png")
    soil = ImageChops.multiply(soil, Image.new("RGB", (SIZE, SIZE), (222, 214, 214)))
    a, b = tile_noise(6, seed), tile_noise(16, seed + 1)
    n = Image.blend(a, b, 0.4)
    # a soft threshold: below soil_lo none, above soil_hi all soil
    mask = n.point(lambda v: 0 if v <= soil_lo else 255 if v >= soil_hi else int((v - soil_lo) * 255 / (soil_hi - soil_lo)))
    img = Image.composite(soil, g, mask)
    img = ImageChops.multiply(img, Image.new("RGB", (SIZE, SIZE), tuple(int(t * 255) for t in tone)))
    img.save(out, optimize=True)
    px = list(img.resize((32, 32)).getdata())
    print(out, [round(sum(p[i] for p in px) / len(px)) for i in range(3)], "soil share", round(sum(1 for v in mask.resize((64, 64)).getdata() if v > 127) / 4096, 2))

make("dark_green_grass_dense_natural_meadow_topdown_vie_1_seamless.png",
     f"{root}/scenery/LighthouseIsle/textures/isle_meadow_ground.png", (0.46, 0.44, 0.64), 140, 170, 11)
make("coastal_grass_sandy_soil_sparse_green_tufts_beach__1_seamless.png",
     f"{root}/scenery/LighthouseIsle/textures/isle_meadow_coastal.png", (0.52, 0.50, 0.66), 150, 185, 23)
