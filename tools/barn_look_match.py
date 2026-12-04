#!/usr/bin/env python3
"""Barn reference look-match measurement (opt-in tool, not a CI gate).

The shipped reference photo is tests/screenshots/barn-2026-12-03/01-reference.jpg
and the solved camera renders this same view. Frame MEANS are not the target:
the photo's signature is its DISTRIBUTION (deep shade + near-clipping sunlit
dapple). Every region is therefore reported as mean + p5/p50/p95 + std.

Usage:
  tools/barn_look_match.py --render                 # pinned --shot, then measure
  tools/barn_look_match.py IMG [IMG2 ...]           # measure existing files
  tools/barn_look_match.py --render --out NAME.png  # keep the render
  --ref PATH        reference photo (default the shipped 01-reference.jpg)
  --sun ELEV AZIM   sun override for --render (default the app default 34 238)

Pinned render camera (solved 2026-12-03, do not change casually):
  --cam -9.543,3.802,-10.626, -5.486,6.011,-1.760 at 1392x1133.
The render runs with VF_NO_OVERLAY=1 and a VF_OVERLAY_PATH under the temp dir
so a look-match run can never touch the shipped session overlay.

Luma is Rec.709 on the 0..255 sRGB-encoded image, identical space for photo
and render (both are display-referred).
"""
import argparse
import os
import subprocess
import sys

import numpy as np
from PIL import Image

# Fractional rects (x0, x1, y0, y1) of the solved framing. Chosen to sit on
# clean samples of each lighting regime; do not compare a region across a
# camera change.
RECTS = {
    "sky":      (0.00, 0.16, 0.00, 0.16),  # upper-left wedge (has leaves)
    "woodWall": (0.09, 0.36, 0.38, 0.80),  # sunlit gable wall (dapple target)
    "interior": (0.60, 0.78, 0.50, 0.78),  # doorway interior (shade depth)
    "grass":    (0.00, 0.35, 0.84, 0.99),  # sunlit grass strip
    "floor":    (0.40, 0.62, 0.80, 0.95),  # threshold + porch floorboards
}

# Structure targets as measured on the shipped reference photo (2026-12-04).
# mean is only one of five numbers - see the module docstring.
TARGETS = {
    "sky":      dict(mean=176.4, p5=78,  p50=206, p95=230, std=None),
    "woodWall": dict(mean=125.6, p5=62,  p50=118, p95=228, std=46.3),
    "interior": dict(mean=61.9,  p5=21,  p50=46,  p95=174, std=None),
    "grass":    dict(mean=102.9, p5=49,  p50=94,  p95=195, std=None),
    "floor":    dict(mean=87.4,  p5=31,  p50=83,  p95=169, std=None),
    "whole":    dict(mean=97.3,  p5=35,  p50=None, p95=203, std=None),
}

CAM = "-9.543,3.802,-10.626,-5.486,6.011,-1.760"
W, H = 1392, 1133
DEFAULT_REF = "tests/screenshots/barn-2026-12-03/01-reference.jpg"
TMP = os.environ.get("VF_TMPDIR", "/tmp/opencode")


def luma(path):
    im = Image.open(path).convert("RGB")
    a = np.asarray(im).astype(np.float64)
    return a @ np.array([0.2126, 0.7152, 0.0722])


def stats(L, x0, x1, y0, y1):
    r = L[int(y0 * L.shape[0]):int(y1 * L.shape[0]),
          int(x0 * L.shape[1]):int(x1 * L.shape[1])]
    p = np.percentile(r, [5, 50, 95])
    return dict(mean=r.mean(), p5=p[0], p50=p[1], p95=p[2], std=r.std())


def measure(path):
    L = luma(path)
    out = {n: stats(L, *fr) for n, fr in RECTS.items()}
    out["whole"] = stats(L, 0, 1, 0, 1)
    return out


def render(sun):
    os.makedirs(TMP, exist_ok=True)
    out = os.path.join(TMP, "barn_look_match.ppm")
    env = dict(os.environ)
    env.update({
        "VF_SCENERY": "LighthouseIsle",
        "VF_NO_OVERLAY": "1",
        "VF_OVERLAY_PATH": os.path.join(TMP, "barn-lookmatch-overlay.DISABLED"),
    })
    cmd = ["./build/voxelforge", "--scenery", "LighthouseIsle", "--shot", out,
           "--cam", CAM, "--width", str(W), "--height", str(H),
           "--sun", str(sun[0]), str(sun[1])]
    subprocess.run(cmd, env=env, check=True, capture_output=True)
    return out


def row(name, s):
    return (f"{name:<9} mean {s['mean']:6.1f}  p5 {s['p5']:3.0f}"
            f"  p50 {s['p50']:3.0f}  p95 {s['p95']:3.0f}  std {s['std']:5.1f}")


def report(m, ref):
    print(f"{'region':<9} {'mean':>10} {'p5':>7} {'p50':>7} {'p95':>7} {'std':>7}"
          f"   target mean/p95/std")
    for name in list(RECTS) + ["whole"]:
        s = m[name]
        t = TARGETS.get(name, {})
        tgt = " ".join(str(t[k]) for k in ("mean", "p95", "std") if k in t)
        print(f"{name:<9} {s['mean']:10.1f} {s['p5']:7.0f} {s['p50']:7.0f}"
              f" {s['p95']:7.0f} {s['std']:7.1f}   {tgt}")
    if ref:
        r = measure(ref)
        print("\nreference (recomputed from photo):")
        for name in list(RECTS) + ["whole"]:
            print("  " + row(name, r[name]))
    print("\ngates: woodWall p95 >= 198 & std >= 38 | interior mean <= 78"
          " & p5 <= 40 | sky p50 >= 195 | whole mean 95.3..99.3")
    ww, it, sk, wh = m["woodWall"], m["interior"], m["sky"], m["whole"]
    ok = (ww["p95"] >= 198 and ww["std"] >= 38 and it["mean"] <= 78
          and it["p5"] <= 40 and sk["p50"] >= 195
          and 95.3 <= wh["mean"] <= 99.3)
    print("GATE: " + ("PASS" if ok else "FAIL"))
    return ok


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("images", nargs="*", help="png/jpg/ppm files to measure")
    ap.add_argument("--render", action="store_true")
    ap.add_argument("--out")
    ap.add_argument("--ref", default=DEFAULT_REF)
    ap.add_argument("--sun", nargs=2, type=float, metavar=("ELEV", "AZIM"))
    a = ap.parse_args()
    paths = list(a.images)
    if a.render:
        paths.append(render(a.sun or (34.0, 238.0)))
    if not paths:
        ap.error("give at least one image or --render")
    allok = True
    for p in paths:
        print(f"\n== {p}")
        allok &= report(measure(p),
                        a.ref if os.path.exists(a.ref) else None)
        if a.out and p == paths[-1]:
            os.makedirs(os.path.dirname(a.out) or ".", exist_ok=True)
            Image.open(p).convert("RGB").save(a.out)
            print(f"saved {a.out}")
    sys.exit(0 if allok else 1)


if __name__ == "__main__":
    main()
