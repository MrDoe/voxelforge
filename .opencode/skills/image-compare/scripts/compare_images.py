#!/usr/bin/env python3
"""Numeric image comparison for renders and screenshots.

Subcommands
-----------
  stats A B [--thresh N] [--region x0,y0,x1,y1] [--map]
        Per-channel mean |diff|, RMS, tail percentiles, % pixels over
        1/4/10/24 codes, bounding box of changed pixels, and a coarse
        localisation table (which part of the frame moved).
  diff A B OUT.png [--gain 8] [--region ...]
        Amplified |difference| as a grayscale PNG (hot = changed).
  sbs A B OUT.png [--gap 4] [--labels "A|B"]
        Side-by-side sheet at equal height (for a human or describe_image).
  crop IN OUT x0 y0 x1 y1 [--scale N]
        Crop and optionally upscale a region (zoom it for the vision model).
  mask IN [--kind sky|dark|bright] [--region ...] [--save PATH]
        Coverage percentage of a pixel class; optionally write the mask PNG.
  grid IN [--cols 8] [--rows 6] [--ascii 100]
        Mean-luma table and an ASCII luminance map of one image.

All loading goes through PIL (PNG/JPG/PPM), so PPM shots from `--shot` work
directly. Images must have the same size for stats/diff unless --resize-b.

The discipline that makes the numbers mean something lives in SKILL.md:
same camera, same binary, same resolution, and a measured noise floor.
"""
import argparse
import sys

import numpy as np
from PIL import Image, ImageDraw


def load(path):
    img = Image.open(path).convert("RGB")
    return np.asarray(img, dtype=np.float32), img.size  # (h,w,3), (w,h)


def parse_region(text):
    if not text:
        return None
    x0, y0, x1, y1 = (int(v) for v in text.split(","))
    return x0, y0, x1, y1


def apply_region(arr, region):
    if region is None:
        return arr
    x0, y0, x1, y1 = region
    h, w = arr.shape[:2]
    return arr[max(0, y0):min(h, y1), max(0, x0):min(w, x1)]


def luma(arr):
    return 0.2126 * arr[..., 0] + 0.7152 * arr[..., 1] + 0.0722 * arr[..., 2]


def cmd_stats(args):
    a, sa = load(args.a)
    b, sb = load(args.b)
    if sa != sb:
        if not args.resize_b:
            sys.exit(f"size mismatch {sa} vs {sb} (use --resize-b)")
        b = np.asarray(Image.fromarray(b.astype(np.uint8)).resize(sa, Image.LANCZOS),
                       dtype=np.float32)
    a = apply_region(a, parse_region(args.region))
    b = apply_region(b, parse_region(args.region))
    d = np.abs(b - a)
    dm = d.max(axis=2)
    print(f"# A {args.a}\n# B {args.b}")
    print(f"# region {args.region or 'full'}  size {a.shape[1]}x{a.shape[0]}")
    for c, name in enumerate("RGB"):
        print(f"# mean|d{name}| {d[..., c].mean():6.2f}   ", end="")
        if c == 2:
            print()
    print(f"# RMS {np.sqrt((d ** 2).mean()):6.2f}   "
          f"p50 {np.percentile(dm, 50):5.1f}  p90 {np.percentile(dm, 90):5.1f}  "
          f"p99 {np.percentile(dm, 99):5.1f}  max {dm.max():5.0f}")
    for t in (1, 4, 10, 24):
        pct = 100.0 * (dm > t).mean()
        print(f"# >{t:2d} codes: {pct:7.3f}%", end="")
        if t == 24:
            print()
    nz = dm > args.thresh
    if nz.any():
        ys, xs = np.nonzero(nz)
        print(f"# changed>{args.thresh}: bbox x[{xs.min()}..{xs.max()}] "
              f"y[{ys.min()}..{ys.max()}]  ({nz.sum()} px)")
        # pixelmatch's windowSize idea: a real regression changes a COMPACT
        # area; GPU dithering / AA scatters single pixels everywhere.
        if args.window:
            m = nz.astype(np.int32)
            ii = np.pad(m, ((1, 0), (1, 0))).cumsum(0).cumsum(1)
            h, w = m.shape
            k = min(args.window, h, w)
            if k >= 2:
                sums = (ii[k:, k:] - ii[:-k, k:] - ii[k:, :-k] + ii[:-k, :-k])
                iy, ix = np.unravel_index(int(np.argmax(sums)), sums.shape)
                print(f"# max changed in one {k}x{k} window: {int(sums[iy, ix])} "
                      f"at x[{ix}..{ix + k}] y[{iy}..{iy + k}]")
    else:
        print(f"# no pixel moves more than {args.thresh} codes")
    if args.map:
        rows, cols = 6, 10
        h, w = dm.shape
        print("# mean|d| map (rows top->bottom):")
        for r in range(rows):
            y0, y1 = r * h // rows, (r + 1) * h // rows
            cells = []
            for c in range(cols):
                x0, x1 = c * w // cols, (c + 1) * w // cols
                cells.append(f"{dm[y0:y1, x0:x1].mean():5.1f}")
            print("   " + " ".join(cells))


def cmd_diff(args):
    a, sa = load(args.a)
    b, sb = load(args.b)
    if sa != sb:
        sys.exit(f"size mismatch {sa} vs {sb}")
    a = apply_region(a, parse_region(args.region))
    b = apply_region(b, parse_region(args.region))
    d = np.clip(np.abs(b - a).max(axis=2) * args.gain, 0, 255).astype(np.uint8)
    Image.fromarray(d, "L").save(args.out)
    print(f"# wrote {args.out} (gain {args.gain}); "
          f"max {np.abs(b - a).max():.0f} codes")


def cmd_sbs(args):
    a, _ = load(args.a)
    b, _ = load(args.b)
    ha, hb = a.shape[0], b.shape[0]
    if ha != hb:
        h = min(ha, hb)
        aw = int(a.shape[1] * h / ha)
        bw = int(b.shape[1] * h / hb)
        a = np.asarray(Image.fromarray(a.astype(np.uint8)).resize((aw, h), Image.LANCZOS),
                       dtype=np.float32)
        b = np.asarray(Image.fromarray(b.astype(np.uint8)).resize((bw, h), Image.LANCZOS),
                       dtype=np.float32)
    gap = np.full((a.shape[0], args.gap, 3), 255, np.float32)
    sheet = np.concatenate([a, gap, b], axis=1)
    out = Image.fromarray(sheet.astype(np.uint8))
    if args.labels:
        left, right = (args.labels.split("|") + ["", ""])[:2]
        dr = ImageDraw.Draw(out)
        dr.text((4, 4), left, fill=(255, 0, 0))
        dr.text((a.shape[1] + args.gap + 4, 4), right, fill=(255, 0, 0))
    out.save(args.out)
    print(f"# wrote {args.out} ({out.width}x{out.height})")


def cmd_crop(args):
    img = Image.open(args.inp).convert("RGB")
    w, h = img.size
    x0, y0, x1, y1 = (max(0, min(v, s)) for v, s in
                      zip((args.x0, args.y0, args.x1, args.y1), (w, h, w, h)))
    if x1 <= x0 or y1 <= y0:
        sys.exit("empty crop rectangle")
    c = img.crop((x0, y0, x1, y1))
    if args.scale > 1:
        c = c.resize((c.width * args.scale, c.height * args.scale), Image.NEAREST)
    c.save(args.out)
    print(f"# wrote {args.out}: {c.width}x{c.height} from ({x0},{y0})-({x1},{y1})")


def cmd_mask(args):
    a, _ = load(args.inp)
    a = apply_region(a, parse_region(args.region))
    r, g, b = a[..., 0], a[..., 1], a[..., 2]
    y = luma(a)
    if args.kind == "sky":
        m = (b > r + 12) & (g > r + 4) & (b > 120)
    elif args.kind == "dark":
        m = y < 24
    elif args.kind == "bright":
        m = y > 240
    else:
        sys.exit("unknown mask kind")
    print(f"# {args.kind} covers {100.0 * m.mean():.2f}% "
          f"({int(m.sum())} px of {m.size})")
    if args.save:
        Image.fromarray((m * 255).astype(np.uint8), "L").save(args.save)
        print(f"# wrote {args.save}")


def cmd_grid(args):
    a, _ = load(args.inp)
    y = luma(a)
    h, w = y.shape
    print(f"# {args.inp}  {w}x{h}  mean luma {y.mean():.1f}")
    rows, cols = args.rows, args.cols
    for r in range(rows):
        y0, y1 = r * h // rows, (r + 1) * h // rows
        cells = []
        for c in range(cols):
            x0, x1 = c * w // cols, (c + 1) * w // cols
            cells.append(f"{y[y0:y1, x0:x1].mean():5.1f}")
        print("   " + " ".join(cells))
    if args.ascii:
        aw = args.ascii
        ah = max(1, int(aw * h / w * 0.5))
        img = Image.fromarray(y.astype(np.uint8), "L").resize((aw, ah), Image.BILINEAR)
        ramp = " .:-=+*#%@"
        print(f"# ascii {aw}x{ah} (dark ' ' -> bright '@')")
        g = np.asarray(img, dtype=np.float32)
        lo, hi = g.min(), max(1.0, g.max())
        for row in g:
            print("   " + "".join(
                ramp[min(len(ramp) - 1, int((v - lo) / (hi - lo) * len(ramp)))]
                for v in row))


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("stats", help="numeric diff between two images")
    p.add_argument("a")
    p.add_argument("b")
    p.add_argument("--thresh", type=int, default=10,
                   help="change threshold in colour codes for the bbox (default 10)")
    p.add_argument("--window", type=int, default=16,
                   help="report the largest number of changed pixels in any "
                        "NxN window (0 disables, default 16)")
    p.add_argument("--region", help="x0,y0,x1,y1 in pixels")
    p.add_argument("--resize-b", action="store_true",
                   help="resize B to A when the sizes differ")
    p.add_argument("--map", action="store_true", default=True,
                   help="print the coarse localisation table (default on)")
    p.set_defaults(fn=cmd_stats)

    p = sub.add_parser("diff", help="write an amplified difference image")
    p.add_argument("a")
    p.add_argument("b")
    p.add_argument("out")
    p.add_argument("--gain", type=float, default=8.0)
    p.add_argument("--region")
    p.set_defaults(fn=cmd_diff)

    p = sub.add_parser("sbs", help="side-by-side sheet")
    p.add_argument("a")
    p.add_argument("b")
    p.add_argument("out")
    p.add_argument("--gap", type=int, default=4)
    p.add_argument("--labels")
    p.set_defaults(fn=cmd_sbs)

    p = sub.add_parser("crop", help="crop (+optionally upscale) for vision")
    p.add_argument("inp")
    p.add_argument("out")
    p.add_argument("x0", type=int)
    p.add_argument("y0", type=int)
    p.add_argument("x1", type=int)
    p.add_argument("y1", type=int)
    p.add_argument("--scale", type=int, default=1)
    p.set_defaults(fn=cmd_crop)

    p = sub.add_parser("mask", help="coverage of sky/dark/bright pixels")
    p.add_argument("inp")
    p.add_argument("--kind", choices=["sky", "dark", "bright"], default="sky")
    p.add_argument("--region")
    p.add_argument("--save")
    p.set_defaults(fn=cmd_mask)

    p = sub.add_parser("grid", help="luma table + ascii map of one image")
    p.add_argument("inp")
    p.add_argument("--cols", type=int, default=10)
    p.add_argument("--rows", type=int, default=6)
    p.add_argument("--ascii", type=int, default=100)
    p.set_defaults(fn=cmd_grid)

    args = ap.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
