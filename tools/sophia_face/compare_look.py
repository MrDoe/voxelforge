#!/usr/bin/env python3
"""Measured still comparison for Sophia's hair and skin look-development.

This is an opt-in diagnostic: the reference photographs are not committed.
It never changes a model or a render.

    python3 tools/sophia_face/compare_look.py pair \
        --reference tools/sophia_face/refs/sfront3.jpg \
        --render out/sfront.png --render-nohair out/sfront_nohair.png \
        --reference-hair-mask out/sfront_hair.png --out out/front

Outputs metrics.json, report.md, pair.png and mask_overlay.png. The region
colour metrics use CIEDE2000 and signed Lab deltas so a warm/light hair or a
pale face cannot hide behind a whole-image average.
"""
import argparse
import json
import math
import os

import numpy as np
from PIL import Image, ImageFilter


def load_rgb(path):
    return np.asarray(Image.open(path).convert("RGB"), np.float32) / 255.0


def load_mask(path, shape=None):
    im = Image.open(path).convert("L")
    if shape is not None and (im.height, im.width) != shape:
        im = im.resize((shape[1], shape[0]), Image.Resampling.NEAREST)
    return np.asarray(im, np.float32) > 0.5


def srgb_to_lab(rgb):
    """RGB in 0..1, sRGB -> CIELAB D65."""
    a = np.asarray(rgb, np.float64)
    lin = np.where(a <= 0.04045, a / 12.92, ((a + 0.055) / 1.055) ** 2.4)
    m = np.array([[0.4124564, 0.3575761, 0.1804375],
                  [0.2126729, 0.7151522, 0.0721750],
                  [0.0193339, 0.1191920, 0.9503041]])
    xyz = lin.reshape(-1, 3) @ m.T
    white = np.array([0.95047, 1.0, 1.08883])
    v = xyz / white
    eps = 216.0 / 24389.0
    k = 24389.0 / 27.0
    f = np.where(v > eps, np.cbrt(v), (k * v + 16.0) / 116.0)
    lab = np.stack([116.0 * f[:, 1] - 16.0,
                    500.0 * (f[:, 0] - f[:, 1]),
                    200.0 * (f[:, 1] - f[:, 2])], 1)
    return lab.reshape(a.shape)


def ciede2000(lab1, lab2):
    """Vectorised CIEDE2000 between two N x 3 Lab arrays."""
    a, b = np.asarray(lab1, np.float64), np.asarray(lab2, np.float64)
    L1, a1, b1 = a[:, 0], a[:, 1], a[:, 2]
    L2, a2, b2 = b[:, 0], b[:, 1], b[:, 2]
    C1, C2 = np.hypot(a1, b1), np.hypot(a2, b2)
    Cbar = (C1 + C2) * 0.5
    G = 0.5 * (1.0 - np.sqrt(Cbar ** 7 / (Cbar ** 7 + 25.0 ** 7 + 1e-30)))
    a1p, a2p = (1.0 + G) * a1, (1.0 + G) * a2
    C1p, C2p = np.hypot(a1p, b1), np.hypot(a2p, b2)
    h1p = np.degrees(np.arctan2(b1, a1p)) % 360.0
    h2p = np.degrees(np.arctan2(b2, a2p)) % 360.0
    dLp = L2 - L1
    dCp = C2p - C1p
    dhp = h2p - h1p
    dhp = np.where(C1p * C2p == 0.0, 0.0,
                   np.where(dhp > 180.0, dhp - 360.0,
                            np.where(dhp < -180.0, dhp + 360.0, dhp)))
    dHp = 2.0 * np.sqrt(C1p * C2p) * np.sin(np.radians(dhp) * 0.5)
    Lbp = (L1 + L2) * 0.5
    Cbp = (C1p + C2p) * 0.5
    hsum = h1p + h2p
    hbp = np.where(C1p * C2p == 0.0, hsum,
                   np.where(np.abs(h1p - h2p) <= 180.0, hsum * 0.5,
                            np.where(hsum < 360.0, (hsum + 360.0) * 0.5,
                                     (hsum - 360.0) * 0.5)))
    T = (1.0 - 0.17 * np.cos(np.radians(hbp - 30.0))
         + 0.24 * np.cos(np.radians(2.0 * hbp))
         + 0.32 * np.cos(np.radians(3.0 * hbp + 6.0))
         - 0.20 * np.cos(np.radians(4.0 * hbp - 63.0)))
    dtheta = 30.0 * np.exp(-((hbp - 275.0) / 25.0) ** 2)
    Rc = 2.0 * np.sqrt(Cbp ** 7 / (Cbp ** 7 + 25.0 ** 7 + 1e-30))
    Sl = 1.0 + (0.015 * (Lbp - 50.0) ** 2) / np.sqrt(20.0 + (Lbp - 50.0) ** 2)
    Sc = 1.0 + 0.045 * Cbp
    Sh = 1.0 + 0.015 * Cbp * T
    Rt = -np.sin(np.radians(2.0 * dtheta)) * Rc
    return np.sqrt((dLp / Sl) ** 2 + (dCp / Sc) ** 2 + (dHp / Sh) ** 2
                   + Rt * (dCp / Sc) * (dHp / Sh))


def clean_mask(mask, minimum_pixels=8):
    im = Image.fromarray((mask * 255).astype(np.uint8))
    im = im.filter(ImageFilter.MedianFilter(3))
    a = np.asarray(im) > 127
    if a.sum() < minimum_pixels:
        return a
    return a


def difference_mask(shot, nohair, threshold=0.10):
    d = np.abs(shot - nohair).max(2)
    return clean_mask(d > threshold)


def mask_stats(ref, model):
    inter = int((ref & model).sum())
    union = int((ref | model).sum())
    rn, mn = int(ref.sum()), int(model.sum())
    return {
        "reference_pixels": rn,
        "model_pixels": mn,
        "intersection": inter,
        "union": union,
        "iou": (inter / union) if union else None,
        "missing_fraction": ((rn - inter) / rn) if rn else None,
        "excess_fraction": ((mn - inter) / mn) if mn else None,
    }


def hair_extent(mask):
    ys, xs = np.nonzero(mask)
    if len(ys) == 0:
        return {}
    cols = []
    for x in np.unique(xs):
        yy = np.nonzero(mask[:, x])[0]
        if len(yy):
            cols.append(int(yy.max()))
    cols = np.asarray(cols)
    return {
        "bbox": [int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())],
        "bottom_p75": float(np.percentile(cols, 75)),
        "bottom_p95": float(np.percentile(cols, 95)),
        "bottom_max": int(cols.max()),
    }


def color_stats(ref, render, mask):
    if mask is None or not mask.any():
        return None
    r = ref[mask].reshape(-1, 3)
    g = render[mask].reshape(-1, 3)
    lr, lg = srgb_to_lab(r), srgb_to_lab(g)
    d = lg - lr
    de = ciede2000(lr, lg)
    return {
        "pixels": int(len(r)),
        "median_Lab": [float(v) for v in np.median(lg, 0)],
        "reference_median_Lab": [float(v) for v in np.median(lr, 0)],
        "median_delta_Lab": [float(v) for v in np.median(d, 0)],
        "mean_deltaE00": float(de.mean()),
        "p95_deltaE00": float(np.percentile(de, 95)),
    }


def parse_rect(spec):
    name, sep, body = spec.partition(":")
    if not sep:
        name, body = f"region{spec}", spec
    vals = [int(v) for v in body.split(",")]
    if len(vals) != 4:
        raise argparse.ArgumentTypeError("rect must be name:x0,y0,x1,y1")
    return name, tuple(vals)


def rect_mask(shape, rect):
    x0, y0, x1, y1 = rect
    m = np.zeros(shape, bool)
    x0, x1 = max(0, x0), min(shape[1], x1)
    y0, y1 = max(0, y0), min(shape[0], y1)
    m[y0:y1, x0:x1] = True
    return m


def save_pair(path, ref, render):
    diff = np.clip(np.abs(render - ref) * 4.0, 0, 1)
    sheet = np.concatenate([ref, render, diff], axis=1)
    Image.fromarray((np.clip(sheet, 0, 1) * 255 + 0.5).astype(np.uint8)).save(path)


def save_overlay(path, refmask, modelmask, shape):
    out = np.zeros((*shape, 3), np.uint8)
    both = refmask & modelmask
    out[both] = (100, 100, 100)
    out[refmask & ~modelmask] = (0, 220, 0)       # reference only (missing)
    out[modelmask & ~refmask] = (230, 0, 230)     # model only (excess)
    Image.fromarray(out).save(path)


def cmd_pair(args):
    os.makedirs(args.out, exist_ok=True)
    ref = load_rgb(args.reference)
    render = load_rgb(args.render)
    if ref.shape != render.shape:
        raise SystemExit(f"pair: dimensions differ: ref {ref.shape} render {render.shape}")

    ref_mask = load_mask(args.reference_hair_mask, ref.shape[:2]) if args.reference_hair_mask else None
    if args.render_hair_mask:
        model_mask = load_mask(args.render_hair_mask, ref.shape[:2])
    elif args.render_nohair:
        nohair = load_rgb(args.render_nohair)
        if nohair.shape != render.shape:
            raise SystemExit("pair: render and render-nohair dimensions differ")
        model_mask = difference_mask(render, nohair, args.difference_threshold)
        Image.fromarray((model_mask * 255).astype(np.uint8)).save(os.path.join(args.out, "model_hair_mask.png"))
    else:
        model_mask = None

    metrics = {
        "reference": os.path.abspath(args.reference),
        "render": os.path.abspath(args.render),
        "size": [ref.shape[1], ref.shape[0]],
        "regions": {},
    }
    hair_color_mask = ref_mask if ref_mask is not None else model_mask
    metrics["hair_color_mask"] = ("reference" if ref_mask is not None
                                  else "model-approximate" if model_mask is not None else "none")
    if hair_color_mask is not None:
        metrics["regions"]["hair"] = color_stats(ref, render, hair_color_mask)
        metrics["regions"]["hair"]["color_mask"] = metrics["hair_color_mask"]
    if ref_mask is not None:
        metrics["regions"]["hair"]["extent"] = hair_extent(ref_mask)
    if model_mask is not None:
        metrics["regions"]["model_hair"] = {
            "extent": hair_extent(model_mask),
            "color": color_stats(ref, render, model_mask),
        }
    if ref_mask is not None and model_mask is not None:
        metrics["hair_mask"] = mask_stats(ref_mask, model_mask)
        save_overlay(os.path.join(args.out, "mask_overlay.png"), ref_mask, model_mask, ref.shape[:2])

    for name, rect in args.skin_rect:
        m = rect_mask(ref.shape[:2], rect)
        metrics["regions"][name] = color_stats(ref, render, m)

    if args.control:
        control = load_rgb(args.control)
        if control.shape == render.shape:
            metrics["control"] = {
                "mean_abs_diff": float(np.abs(control - render).mean()),
                "changed_fraction": float((np.abs(control - render).max(2) > 1e-4).mean()),
                "byte_identical": bool(np.array_equal(control, render)),
            }

    save_pair(os.path.join(args.out, "pair.png"), ref, render)
    with open(os.path.join(args.out, "metrics.json"), "w") as f:
        json.dump(metrics, f, indent=2)
    lines = [
        "# Sophia look comparison",
        "",
        f"- reference: `{metrics['reference']}`",
        f"- render: `{metrics['render']}`",
        f"- size: {metrics['size'][0]} x {metrics['size'][1]}",
        f"- hair colour mask: {metrics['hair_color_mask']}"
        + (" (no reference hair mask: colour includes reference non-hair pixels)"
           if metrics['hair_color_mask'] == "model-approximate" else ""),
        "",
    ]
    if model_mask is not None:
        e = metrics["regions"]["model_hair"]["extent"]
        lines.append(f"- model hair bbox {e.get('bbox')} bottom p75/p95 {e.get('bottom_p75', 0):.1f}/{e.get('bottom_p95', 0):.1f} px")
    if "hair_mask" in metrics:
        hm = metrics["hair_mask"]
        iou = "n/a" if hm["iou"] is None else f"{hm['iou']:.3f}"
        missing = "n/a" if hm["missing_fraction"] is None else f"{hm['missing_fraction']*100:.1f}%"
        excess = "n/a" if hm["excess_fraction"] is None else f"{hm['excess_fraction']*100:.1f}%"
        lines.append(f"- hair mask IoU {iou}; missing {missing}, excess {excess}")
    lines += ["", "| region | pixels | median dLab (dL, da, db) | mean dE00 | p95 dE00 |",
              "|---|---:|---|---:|---:|"]
    for name, st in metrics["regions"].items():
        if not isinstance(st, dict) or "median_delta_Lab" not in st:
            continue
        d = st["median_delta_Lab"]
        lines.append(f"| {name} | {st['pixels']} | ({d[0]:+.2f}, {d[1]:+.2f}, {d[2]:+.2f}) | "
                     f"{st['mean_deltaE00']:.2f} | {st['p95_deltaE00']:.2f} |")
    if "control" in metrics:
        c = metrics["control"]
        lines += ["", f"- control: mean |diff| {c['mean_abs_diff']:.4f}, byte identical {c['byte_identical']}"]
    with open(os.path.join(args.out, "report.md"), "w") as f:
        f.write("\n".join(lines) + "\n")
    print("\n".join(lines))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("pair", help="compare one registered reference/render pair")
    p.add_argument("--reference", required=True)
    p.add_argument("--render", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--render-nohair", help="same render without hair, for a hair coverage mask")
    p.add_argument("--render-hair-mask", help="explicit model hair mask PNG")
    p.add_argument("--reference-hair-mask", help="reference hair mask PNG in the same frame")
    p.add_argument("--difference-threshold", type=float, default=0.10)
    p.add_argument("--skin-rect", action="append", type=parse_rect, default=[],
                   help="name:x0,y0,x1,y1 in frame pixels")
    p.add_argument("--control", help="optional second render for noise-floor control")
    p.set_defaults(func=cmd_pair)
    args = ap.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
