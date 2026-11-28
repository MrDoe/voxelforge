#!/usr/bin/env python3
"""Coat and skin textures of LighthouseIsle's goats and sheep.

A textured material ignores a cell's own colour (the fur cards take theirs from
the texture too), so every coat colour is its own texture. world.json binds
them to slots 31-34; tools/isle_micro.py paints the animals with those slots.
The images are noise filtered in the frequency domain, so they tile without a
seam, and a fixed seed makes every run write the same files.

    /usr/bin/python3 tools/isle_animal_textures.py     (needs numpy and Pillow)
"""
import os

import numpy as np
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "scenery", "LighthouseIsle", "textures")
SIZE = 512

# name: base colour, strand contrast, mottle contrast, seed
TEXTURES = {
    "isle_goat_tan": ((168, 124, 82), 0.09, 0.08, 11),
    "isle_goat_cream": ((218, 208, 190), 0.06, 0.05, 12),
    "isle_goat_brown": ((96, 72, 52), 0.10, 0.09, 13),
    "isle_sheep_skin": ((50, 40, 34), 0.08, 0.03, 14),
}


def band_noise(rng, along, across):
    """Tileable noise, unit spread, with features `along` x `across` pixels."""
    fy = np.fft.fftfreq(SIZE)[:, None]
    fx = np.fft.fftfreq(SIZE)[None, :]
    keep = np.exp(-((fx * across) ** 2 + (fy * along) ** 2))
    keep[0, 0] = 0.0
    noise = np.fft.ifft2(np.fft.fft2(rng.standard_normal((SIZE, SIZE))) * keep).real
    return noise / noise.std()


def coat(base, strand, mottle, seed):
    rng = np.random.default_rng(seed)
    light = (1.0 + strand * band_noise(rng, 60.0, 9.0)
             + 0.5 * strand * band_noise(rng, 24.0, 5.0)
             + mottle * band_noise(rng, 70.0, 70.0))
    rgb = np.array(base, dtype=float)[None, None, :] * light[:, :, None]
    return Image.fromarray(np.clip(rgb + 0.5, 0, 255).astype(np.uint8), "RGB")


def main():
    os.makedirs(OUT, exist_ok=True)
    for name, spec in TEXTURES.items():
        coat(*spec).save(os.path.join(OUT, name + ".png"), optimize=True)
        print("texture", name)


if __name__ == "__main__":
    main()
