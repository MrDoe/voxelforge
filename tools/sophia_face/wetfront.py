#!/usr/bin/env python3
"""The wet close-up laid into the front picture's frame, for her wet face colour.

    python3 tools/sophia_face/wetfront.py FRONT.jpg WET.jpg SCALE X Y OUT.jpg

A wet-photo pixel p lies at (X, Y) + SCALE * p of the front picture. Strands
across the skin are taken from the dry front picture instead, so her face is not
painted with hair the model already carries. The output replaces front.jpg in a
VF_FACE_PHOTOS folder used for the wet model (beside left.jpg and right.jpg).
"""
import os
import sys

import numpy as np
from PIL import Image, ImageFilter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import project  # noqa: E402

front = Image.open(sys.argv[1]).convert("RGB")
wet = Image.open(sys.argv[2]).convert("RGB")
s, ox, oy = (float(v) for v in sys.argv[3:6])
W, H = front.size
place = (1 / s, 0, -ox / s, 0, 1 / s, -oy / s)
laid = np.asarray(wet.transform((W, H), Image.AFFINE, place, Image.BICUBIC), float)
cover = Image.new("L", wet.size, 255).transform((W, H), Image.AFFINE, place, Image.NEAREST)
cover = np.asarray(cover.filter(ImageFilter.MinFilter(9)).filter(ImageFilter.GaussianBlur(3)), float) / 255.0
dry = np.asarray(front, float)
lum = lambda a: a @ [0.299, 0.587, 0.114]
yy, xx = np.mgrid[0:H, 0:W].astype(float) + 0.5
view = project.VIEWS["front"]
skin = project.inside([tuple(p) for p in view["skin"]], xx, yy)
eyes = np.zeros_like(skin)
for eye in view["eyes"]:
    eyes |= project.inside([tuple(p) for p in eye], xx, yy)
gain = np.median((laid[skin & (cover > 0.99)] + 1) / (dry[skin & (cover > 0.99)] + 1), 0)
# a strand: much darker than the dry skin there (brows are dark in both)
strand = skin & ~eyes & (lum(dry * gain) - lum(laid) > 16)
m = Image.fromarray((strand * 255).astype(np.uint8)).filter(ImageFilter.MaxFilter(3)).filter(ImageFilter.GaussianBlur(1))
m = np.asarray(m, float)[..., None] / 255.0
face = laid * (1 - m) + np.clip(dry * gain, 0, 255) * m
out = face * cover[..., None] + dry * (1 - cover[..., None])
Image.fromarray(np.clip(out, 0, 255).astype(np.uint8)).save(sys.argv[6], quality=97)
print("wet face: gain", gain.round(3), "strand pixels taken from the dry picture:", int(strand.sum()))
