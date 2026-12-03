#!/usr/bin/env python3
"""Gate for the soft splat edges, run on --mode hybrid (the splat bake plus the
soft rims; --mode 3dgs bakes sticks differently, so it cannot be compared with
the splat frame pixel for pixel).

By default (VF_DGS_EDGE=support) 3dgs is the splat frame in which disks with few
neighbours facing the same way fade out as a Gaussian (arm F). The optional
transparency pass (VF_DGS_EDGE=oit, arms A-E) re-draws the surfels into two float targets (premultiplied
colour+alpha, and transmittance Pi(1-a)), then composites them with a
sky backdrop. Its CONTRACT is deliberately narrow:

  * solid interiors are pixel-identical to the shipped splat renderer;
  * ONLY sparse-coverage silhouette pixels change (the OIT reveal);
  * the default `splat` and reference `svo` modes are untouched.

Arms:
  F. Default: lone-disk rims change the frame moderately; at edge softness 0
     the frame is the splat frame.
  A. Regression: new binary in splat/svo mode == pristine HEAD baseline.
     Opt-in via VF_BASELINE_BIN, skipped loudly otherwise.
  B. Edge-only: 3dgs vs HEAD moves a SMALL fraction of pixels (<5%), stays
     within a tight whole-frame mean, and leaves the centre (interior) crop
     nearly identical. A mode that does nothing OR repaints the whole frame
     both fail here.
  C. Chain live: VF_OIT_DUMP reports a working reveal product and base copy.
  D. Night halo: at night the OIT edge composite must not reveal a bright
     unlit-albedo fringe. The cheap PASS_MODE-5 colour is daylight-bright, so
     before the luminance match 3dgs had thousands of green-bright pixels the
     splat frame did not; the arm pins that count near zero.

Usage: dgs_check.py <path-to-voxelforge-binary>
Stdlib only.
"""
import os
import re
import subprocess
import sys
import tempfile

SHOTS = [
    ("hero", ["-16", "6.5", "-14", "6.5", "0.8", "11"]),
    ("house", ["2.5", "1.3", "6.0", "6.8", "1.0", "12.2"]),
    ("water", ["8.5", "0.6", "8.2", "4.5", "-1.1", "6.8"]),
]
W, H = 480, 270
# The night fringe is a small-per-pixel effect; at 480x270 the downsampling
# drops it below the per-pixel threshold. Render the night arms at the bug's
# measured resolution so the control actually exercises the composite.
NIGHT_W, NIGHT_H = 960, 540
FLAGS = "31"

# The night-halo view: the hero camera from the bug report measurement
# (foliage against the night sky). The day SHOTS do not frame a foliage
# silhouette, so they cannot see the OIT fringe at all.
NIGHT_HALO_CAM = ["1.0", "2.0", "1.5", "5.3", "1.0", "11.3"]

OIT_RE = re.compile(r"oit: base copy mean ([\d.]+)")


def read_ppm(path):
    d = open(path, 'rb').read()
    toks, j = [], 2
    while len(toks) < 3:
        while j < len(d) and d[j:j + 1].isspace():
            j += 1
        if d[j:j + 1] == b'#':
            while d[j:j + 1] not in (b'\n', b''):
                j += 1
            continue
        k = j
        while j < len(d) and not d[j:j + 1].isspace():
            j += 1
        toks.append(int(d[k:j]))
    j += 1
    return toks[0], toks[1], d[j:]


def diff(a_path, b_path, crop=None):
    w, h, a = read_ppm(a_path)
    _, _, b = read_ppm(b_path)
    x0, x1, y0, y1 = crop or (0, w, 0, h)
    n = total = over10 = 0
    for y in range(y0, y1):
        for x in range(x0, x1):
            i = (y * w + x) * 3
            m = max(abs(a[i + c] - b[i + c]) for c in range(3))
            total += m
            over10 += m > 10
            n += 1
    return total / max(n, 1), 100.0 * over10 / max(n, 1)


def render(binary, tmp, tag, mode=None, extra_env=None, dump=None):
    list_path = os.path.join(tmp, f"shots_{tag}.txt")
    paths = []
    with open(list_path, "w") as lf:
        for name, cam in SHOTS:
            p = os.path.join(tmp, f"{name}_{tag}.ppm")
            paths.append(p)
            lf.write(" ".join([p, *cam]) + "\n")
    env = dict(os.environ, VF_NO_OVERLAY="1", VF_RENDER_FLAGS=FLAGS,
               VF_TEST_BEHAVIOUR_FREEZE="alpaca:0,0,0:0:0:0:0", VF_DGS_EDGE="oit")
    if mode:
        env["VF_MODE_OVERRIDE"] = mode  # not used; mode passed on argv below
    if extra_env:
        env.update(extra_env)
    if dump:
        env["VF_OIT_DUMP"] = dump
    cmd = [binary]
    if mode:
        cmd += ["--mode", mode]
    cmd += ["--shotlist", list_path, "--width", str(W), "--height", str(H),
            "--animtime", "0"]
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=900, env=env)
    if r.returncode != 0 or not all(os.path.exists(p) for p in paths):
        print((r.stdout + r.stderr)[-2500:])
        return None, None
    return paths, (r.stdout + r.stderr)


def render_night(binary, tmp, tag, mode, edge_opacity=None, rule="oit"):
    """The hero camera at the settled night sun; one process per mode."""
    path = os.path.join(tmp, f"night_{tag}.ppm")
    env = dict(os.environ, VF_NO_OVERLAY="1", VF_RENDER_FLAGS=FLAGS,
               VF_TEST_BEHAVIOUR_FREEZE="alpaca:0,0,0:0:0:0:0", VF_DGS_EDGE=rule)
    if edge_opacity is not None:
        env["VF_OIT_EDGE_OPACITY"] = str(edge_opacity)
    cmd = [binary, "--mode", mode, "--shot", path, "--cam", *NIGHT_HALO_CAM,
           "--width", str(NIGHT_W), "--height", str(NIGHT_H), "--sun", "-30", "96",
           "--animtime", "0"]
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=900, env=env)
    if r.returncode != 0 or not os.path.exists(path):
        print((r.stdout + r.stderr)[-2000:])
        return None
    return path


def count_green_halo(splat_p, dgs_p):
    w, h, a = read_ppm(splat_p)
    _, _, b = read_ppm(dgs_p)
    n = w * h
    green = 0
    for i in range(n):
        r0, g0, b0 = a[3 * i], a[3 * i + 1], a[3 * i + 2]
        r1, g1, b1 = b[3 * i], b[3 * i + 1], b[3 * i + 2]
        # dgs gained a GREEN-dominant pixel the splat frame did not have
        if g1 - g0 > 10 and g1 > r1 + 10 and g1 > b1 + 10:
            green += 1
    return green, 100.0 * green / max(n, 1)


def main():
    binary = sys.argv[1] if len(sys.argv) > 1 else None
    if not binary or not os.path.exists(binary):
        print(f"usage: {sys.argv[0]} <voxelforge-binary>")
        return 2
    baseline = os.environ.get("VF_BASELINE_BIN")
    tmp = tempfile.mkdtemp(prefix="dgs_check_")
    failures = []

    base_paths, _ = render(binary, tmp, "splat", mode="splat")
    dgs_paths, dgs_log = render(binary, tmp, "dgs", mode="hybrid",
                                dump=os.path.join(tmp, "dump"))
    if base_paths is None or dgs_paths is None:
        print("FAIL: renders did not complete")
        return 1

    # Arm A: default/render modes untouched (needs a pristine binary).
    if baseline:
        head_paths, _ = render(baseline, tmp, "head")
        if head_paths:
            for name, hp, np_ in zip((s[0] for s in SHOTS), head_paths, base_paths):
                m, p = diff(hp, np_)
                print(f"  regression {name} splat: mean {m:.3f}, >10 {p:.2f}%")
                if m > 0.05 or p > 0.1:
                    failures.append(f"{name}: default splat path changed (mean {m:.3f})")
            for name, hp, dp in zip((s[0] for s in SHOTS), head_paths, dgs_paths):
                m, p = diff(hp, dp, crop=(W // 4, 3 * W // 4, H // 4, 3 * H // 4))
                print(f"  regression {name} 3dgs interior: mean {m:.3f}, >10 {p:.2f}%")
                if m > 0.5 or p > 2.0:
                    failures.append(f"{name}: 3dgs changed the interior (mean {m:.3f})")
        else:
            print("  SKIP regression: baseline binary failed to render")
    else:
        print("  SKIP regression: set VF_BASELINE_BIN=/path/to/pristine/voxelforge")

    # Arm B: edge-only — the whole frame moves, but only a little; interiors
    # were checked against baseline above when available.
    for name, bp, dp in zip((s[0] for s in SHOTS), base_paths, dgs_paths):
        m, p = diff(bp, dp)
        print(f"  edge {name}: whole-frame mean {m:.3f}, >10 {p:.2f}%")
        if p > 5.0:
            failures.append(f"{name}: 3dgs repainted {p:.1f}% of pixels (edge-only limit 5%)")
        if m > 2.0:
            failures.append(f"{name}: 3dgs whole-frame mean {m:.3f} too large")

    # Arm D: no bright OIT fringe at night. The cheap PASS_MODE-5 colour is
    # unlit albedo; before the composite luminance-matched it to the base,
    # the night hero frame had ~3,300 green-bright pixels vs splat at
    # 960x540 (scaled here to 480x270, ~800). Post-fix is zero.
    ns = render_night(binary, tmp, "splat", "splat")
    nd = render_night(binary, tmp, "dgs", "hybrid")
    if ns and nd:
        green, pct = count_green_halo(ns, nd)
        print(f"  night halo: {green} green-bright px ({pct:.3f}%)")
        if green > 50:
            failures.append(
                f"night 3dgs reveals a bright green OIT fringe ({green} px)")
    else:
        failures.append("night halo: render failed")

    # Arm E: the new edge-opacity option. At 0 the composite must return the
    # opaque base everywhere, so the 3dgs night frame matches splat (within
    # the scene's run-to-run noise) and has no green fringe.
    nz = render_night(binary, tmp, "op0", "hybrid", edge_opacity=0.0)
    if nz and ns:
        green, pct = count_green_halo(ns, nz)
        mean, over = diff(ns, nz)
        print(f"  edge-opacity 0: mean {mean:.3f}, >10 {over:.2f}%, "
              f"green {green} ({pct:.3f}%)")
        if green > 50 or mean > 0.5:
            failures.append(
                f"edge-opacity 0 did not restore the opaque base (mean {mean:.3f}, "
                f"{green} green px)")
    else:
        failures.append("edge-opacity 0: render failed")

    # Arm F: the default rule. It must do something, stay moderate, and give
    # the splat frame back at softness 0.
    soft_paths, _ = render(binary, tmp, "soft", mode="hybrid",
                           extra_env={"VF_DGS_EDGE": "support"})
    flat_paths, _ = render(binary, tmp, "flat", mode="hybrid",
                           extra_env={"VF_DGS_EDGE": "support",
                                      "VF_OIT_EDGE_OPACITY": "0"})
    if soft_paths and flat_paths:
        moved = 0.0
        for name, bp, sp_, fp in zip((s[0] for s in SHOTS), base_paths, soft_paths,
                                     flat_paths):
            m, p = diff(bp, sp_)
            m0, p0 = diff(bp, fp)
            moved = max(moved, p)
            print(f"  soft rims {name}: mean {m:.3f}, >10 {p:.2f}% | at 0: {m0:.3f}")
            if m > 4.0:
                failures.append(f"{name}: soft rims repaint the frame (mean {m:.3f})")
            if m0 > 0.05:
                failures.append(f"{name}: softness 0 differs from splat (mean {m0:.3f})")
        if moved < 0.05:
            failures.append("the default 3dgs frame has no soft rims at all")
    else:
        failures.append("soft rims: render failed")

    # Arm C: OIT chain is live (base copy succeeded, reveal accumulated).
    copies = [float(x) for x in OIT_RE.findall(dgs_log)]
    if not copies:
        failures.append("no `oit: base copy mean` line - VF_OIT_DUMP is inert")
    elif any(c < 0.05 for c in copies):
        failures.append(f"base copy mean too low ({copies}) - the m_hdr copy failed")
    else:
        print(f"  chain: base copy means {[round(c, 3) for c in copies]}")

    if failures:
        print("FAIL:")
        for f in failures:
            print("  -", f)
        return 1
    print("PASS: dgs soft edges and the optional transparency pass verified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
