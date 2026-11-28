#!/usr/bin/env python3
"""Give LighthouseIsle's mesh-made props the colours of their source meshes.

    python3 tools/isle_prop_colors.py compass radio torch gascan

tools/mesh_to_micro.cpp writes every cell with one material, and on this isle
those materials are textured, so the props came out snow white, stone grey or
(the torch) glowing. This repaints each cell of micro/isle_<name>.vxw with the
colour of the nearest point of assets/models/micro_<name>.obj, on material 24,
which the isle leaves unbound so a cell's own colour shows. Shapes and
placement are unchanged.
"""
import importlib.util
import os
import struct
import subprocess
import sys
import tempfile

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MICRO = os.path.join(ROOT, "scenery", "LighthouseIsle", "micro")
MODELS = os.path.join(ROOT, "assets", "models")
TOOL = os.path.join(ROOT, "build", "vf_microvox")
PLAIN = 24
# parts repainted by hand: the torch is unlit until the player carries it
OVERRIDES = {("torch", "Yellow"): (62, 46, 34), ("torch", "LightGrey"): (104, 82, 58)}


def read_records(path):
    spec = importlib.util.spec_from_file_location("vxw_dump", os.path.join(ROOT, "tools", "vxw_dump.py"))
    assert spec and spec.loader
    vd = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(vd)
    raw = open(path, "rb").read()
    return vd.read_records(raw)[0], struct.unpack_from("<f", raw, 12)[0]


def mesh_samples(name):
    """Points spread over the mesh's faces, each with its material's colour."""
    colours, current = {}, None
    for line in open(os.path.join(MODELS, "micro_%s.mtl" % name)):
        p = line.split()
        if p[:1] == ["newmtl"]:
            current = p[1]
        elif p[:1] == ["Kd"]:
            # linear colour to the display-encoded values cells carry
            colours[current] = tuple(int(round(255 * float(v) ** (1 / 2.2))) for v in p[1:4])
    verts, tris, mat = [], [], None
    for line in open(os.path.join(MODELS, "micro_%s.obj" % name)):
        p = line.split()
        if p[:1] == ["v"]:
            verts.append([float(v) for v in p[1:4]])
        elif p[:1] == ["usemtl"]:
            mat = p[1]
        elif p[:1] == ["f"]:
            idx = [int(q.split("/")[0]) for q in p[1:]]
            idx = [i - 1 if i > 0 else len(verts) + i for i in idx]
            for k in range(1, len(idx) - 1):
                tris.append((idx[0], idx[k], idx[k + 1], mat))
    v = np.array(verts)
    lo, hi = v.min(0), v.max(0)
    rng = np.random.default_rng(7)
    area = np.array([np.linalg.norm(np.cross(v[b] - v[a], v[c] - v[a])) for a, b, c, _ in tris])
    count = np.maximum(1, (30000 * area / area.sum()).astype(int))
    pts, col = [], []
    for (a, b, c, m), n in zip(tris, count):
        r1, r2 = np.sqrt(rng.random(n)), rng.random(n)
        pts.append((1 - r1)[:, None] * v[a] + (r1 * (1 - r2))[:, None] * v[b] + (r1 * r2)[:, None] * v[c])
        col += [OVERRIDES.get((name, m), colours.get(m, (128, 128, 128)))] * n
    return np.concatenate(pts), np.array(col), lo, hi


def repaint(name):
    path = os.path.join(MICRO, "isle_%s.vxw" % name)
    records, voxel = read_records(path)
    cells = np.array([(r["x"], r["y"], r["z"]) for r in records])
    pts, col, lo, hi = mesh_samples(name)
    # the importer scaled the mesh uniformly and moved its min corner to cell 0
    size = (cells.max(0) - cells.min(0) + 1) * voxel
    scale = np.max(size) / np.max(hi - lo)
    pts = (pts - lo) * scale + cells.min(0) * voxel
    centres = (cells + 0.5) * voxel
    nearest = np.empty(len(cells), dtype=np.int64)
    for start in range(0, len(cells), 1500):
        block = centres[start:start + 1500]
        d = ((block[:, None, :] - pts[None, :, :]) ** 2).sum(2)
        nearest[start:start + 1500] = d.argmin(1)
    with tempfile.NamedTemporaryFile("w", suffix=".cells", delete=False) as f:
        for (x, y, z), c in zip(cells, col[nearest]):
            f.write("%d %d %d %d %d %d %d\n" % (x, y, z, PLAIN, *c))
        listing = f.name
    env = dict(os.environ, VF_SCENERY="LighthouseIsle")
    p = subprocess.run([TOOL, "--cells", listing, "--voxel", repr(float(voxel)), "--out", "isle_" + name],
                       capture_output=True, text=True, cwd=ROOT, env=env, check=False)
    os.unlink(listing)
    if p.returncode:
        raise SystemExit(p.stdout + p.stderr)
    used, n = np.unique(col[nearest], axis=0, return_counts=True)
    print(name, len(cells), "cells:", ", ".join("%s x%d" % (tuple(int(q) for q in u), k)
                                                  for u, k in zip(used, n)))


if __name__ == "__main__":
    for prop in sys.argv[1:]:
        repaint(prop)
