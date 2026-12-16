"""Bend Sophia's face profile onto the studio profile pictures' outline.

    python profile_fit.py in.glb out.glb [--report]

After tripo_shape.py her profile is the Tripo model's, blurred: the nose tip and
lips stand a few px in front of the studio profiles (sleft, sright), the nose
bridge behind, and the line under her chin is a soft slope where the pictures
show a sharp edge. This step measures her outline through the fitted profile
cameras (fit.json) against the outline in the pictures (refs/sleft.jpg,
refs/sright.jpg: warm skin against the dark stage) and moves the vertices that
form it:
  - nose bridge .. chin front: per image row, along her forward axis (x);
  - under the chin: per image column, along her up axis (z).
The moves are spread as a smooth field over a 3 mm grid (forward moves blurred
~6 mm, moves up ~12/9/18 mm along x/y/z so the throat stretches instead of
folding; both fade out within ~3 cm of her midline), so lips, teeth, tongue and
the roots of her hair move along; the forehead rows above the nose are held
where they are. Triangles the moves would turn over get their corners' moves
evened out (untangle), since a turned triangle is a hole in game.
Both profiles see the same midline: sleft (the picture Christoph compared)
counts fully, sright by half.

Needs torch with CUDA and nvdiffrast (~/.venvs/sophia-fit).
"""
import json
import os
import sys

import numpy as np
import torch
import nvdiffrast.torch as dr
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import fit  # noqa: E402
import hair_photo as hp  # noqa: E402

FIT = json.load(open(os.path.join(HERE, "fit.json")))
REFS = os.environ.get("VF_PROFILE_REFS", os.path.join(HERE, "refs"))
# per view: weight, rows held (forehead), rows fitted along x (bridge .. chin
# front), columns fitted along z (under the chin; from the chin front back to
# just before the throat), +1 if her front is to the image's left
VIEWS = {
    "sleft": dict(weight=1.0, hold=(430, 466), rows=(468, 620), cols=(306, 364), front=+1),
    "sright": dict(weight=0.5, hold=(430, 466), rows=(468, 620), cols=(500, 558), front=-1),
}
ROUNDS, STEP = 12, 0.7
CELL, MIDLINE = 0.003, 0.03   # grid (m), lateral fade (m)
BLUR_X = (2.0, 2.0, 2.0)       # blur (cells, along x, y, z) of the forward moves
BLUR_Z = tuple(float(b) for b in os.environ.get("VF_PROFILE_BLUR_Z", "4,3,6").split(","))  # of the moves up: long in z, the throat stretches rather than folds


def photo_outline(view, v):
    """Front edge per row and lowest chin pixel per column of the picture."""
    im = np.asarray(Image.open(os.path.join(REFS, f"{view}.jpg")).convert("RGB")).astype(int)
    warm = (im[..., 0] - im[..., 2] > 22) & (im[..., 0] > 70)
    run = warm[:, :-3] & warm[:, 1:-2] & warm[:, 2:-1] & warm[:, 3:]   # 4 warm in a row
    rows = {}
    for y in range(v["hold"][0], v["rows"][1] + 1):
        xs = np.nonzero(run[y, 150:700])[0]
        if len(xs):
            rows[y] = 150 + (xs[0] if v["front"] > 0 else xs[-1] + 3)
    vrun = warm[:-3] & warm[1:-2] & warm[2:-1] & warm[3:]
    cols = {}
    for x in range(v["cols"][0], v["cols"][1] + 1):
        ys = np.nonzero(~vrun[600:700, x])[0]   # first row below the chin that is not skin
        if len(ys):
            cols[x] = 600 + ys[0] + 3   # the run of 4 ends 3 rows before the last warm one
    return rows, cols


class Model:
    def __init__(self, path):
        self.j, self.binc = hp.glb_parts(open(path, "rb").read())
        self.prim = self.j["meshes"][0]["primitives"][0]
        self.po, G = hp.accessor(self.j, self.binc, self.prim["attributes"]["POSITION"])
        self.B = np.stack([G[:, 0], -G[:, 2], G[:, 1]], 1).astype(np.float64)
        tri = hp.accessor(self.j, self.binc, self.prim["indices"])[1].reshape(-1, 3).astype(np.int32)
        hair = hp.accessor(self.j, self.binc, self.prim["attributes"]["_HAIR"])[1][:, 0] > 0.1
        self.tri = tri
        self.skin = tri[~hair[tri].any(1)]
        self.ctx = dr.RasterizeCudaContext()
        self.T = torch.tensor(self.skin, device="cuda")

    def outline(self, view, v, B):
        """Model front edge per row / chin bottom per column, with the triangle there."""
        c = hp.clip_of(FIT["cameras"][view], torch.tensor(B, dtype=torch.float32, device="cuda"))[None].contiguous()
        rast, _ = dr.rasterize(self.ctx, c, self.T, (1152, 864))
        tid = (rast[0, ..., 3].flip(0).cpu().numpy().astype(np.int64)) - 1   # -1: nothing
        rows, cols = {}, {}
        for y in range(v["hold"][0], v["rows"][1] + 1):
            xs = np.nonzero(tid[y] >= 0)[0]
            if len(xs):
                x = xs[0] if v["front"] > 0 else xs[-1]
                rows[y] = (x, tid[y, x])
        for x in range(v["cols"][0], v["cols"][1] + 1):
            ys = np.nonzero(tid[600:700, x] < 0)[0]
            if len(ys) and ys[0] > 0:
                y = 600 + ys[0] - 1
                cols[x] = (y + 1, tid[y, x])
        return rows, cols

    def write(self, dst, B):
        G = np.stack([B[:, 0], B[:, 2], -B[:, 1]], 1).astype("<f4")
        self.binc[self.po:self.po + G.nbytes] = G.tobytes()
        a = self.j["accessors"][self.prim["attributes"]["POSITION"]]
        a["min"], a["max"] = G.min(0).tolist(), G.max(0).tolist()
        img, pil, mime = hp.base_image(self.j, self.binc)
        hp.write_glb(dst, self.j, self.binc, img, pil, mime)


def constraints(m, B, targets, report=None):
    """Points (vertices of the outline's triangles) and the moves they ask for."""
    P, D, W = [], [], []
    for view, v in VIEWS.items():
        prow, pcol = targets[view]
        pos, right, up, fwd, f = fit.camera(FIT["cameras"][view])
        mrow, mcol = m.outline(view, v, B)
        errs = {"rows": [], "cols": []}
        for y, (x, t) in mrow.items():
            if y not in prow:
                continue
            px = prow[y] - x
            hold = y < v["rows"][0]
            errs["rows"].append((y, v["front"] * -px))      # + = model in front of the picture
            for i in m.skin[t]:
                z = (B[i] - pos) @ fwd
                along = right[0]                            # right axis' share of her forward axis
                dx = (0.0 if hold else px * z / f / along)
                P.append(B[i]); D.append((dx, 0.0, 0.0)); W.append(v["weight"] * (2.0 if hold else 1.0))
        for x, (y, t) in mcol.items():
            if x not in pcol:
                continue
            py = pcol[x] - y                                # + = picture's chin lower
            errs["cols"].append((x, py))
            for i in m.skin[t]:
                z = (B[i] - pos) @ fwd
                dz = -py * z / f / up[2]
                P.append(B[i]); D.append((0.0, 0.0, dz)); W.append(v["weight"])
        if report is not None:
            report[view] = errs
    return np.array(P), np.array(D), np.array(W)


def field(B, P, D, W, blur):
    """Splat weighted moves on a grid, blur, read back at every vertex."""
    lo = P.min(0) - 0.05
    ijk = np.floor((P - lo) / CELL).astype(int)
    dims = ijk.max(0) + int(0.1 / CELL)
    lin = np.ravel_multi_index(ijk.T, dims)
    s = np.zeros((np.prod(dims), 3))
    n = np.zeros(np.prod(dims))
    np.add.at(s, lin, D * W[:, None])
    np.add.at(n, lin, W)
    vol = torch.cat([torch.tensor(s.reshape(*dims, 3)).permute(3, 0, 1, 2), torch.tensor(n.reshape(dims))[None]])[None]
    for ax in range(3):
        k = int(3 * blur[ax]) * 2 + 1
        g = torch.exp(-(torch.arange(k) - k // 2) ** 2 / (2 * blur[ax] ** 2)).double()
        g /= g.sum()
        sh = [1, 1, 1]
        sh[ax] = k
        pad = [0] * 6
        pad[2 * (2 - ax)] = pad[2 * (2 - ax) + 1] = k // 2
        vol = torch.nn.functional.conv3d(torch.nn.functional.pad(vol, pad), g.view(1, 1, *sh).repeat(4, 1, 1, 1, 1), groups=4)
    vol = vol[0].numpy()
    q = np.floor((B - lo) / CELL).astype(int)
    inside = (q >= 0).all(1) & (q < dims).all(1)
    qi = q[inside]
    w = vol[3][qi[:, 0], qi[:, 1], qi[:, 2]]
    d = np.zeros_like(B)
    # normalised where the outline is dense, fading to nothing away from it
    d[inside] = vol[:3, qi[:, 0], qi[:, 1], qi[:, 2]].T / np.maximum(w, 0.05)[:, None]
    d *= np.exp(-(B[:, 1] / MIDLINE) ** 2)[:, None]
    return d


def untangle(B0, B, tri, rounds=int(os.environ.get("VF_PROFILE_UNTANGLE", 30))):
    """Where a triangle turned over (normal > 90 degrees from before), even out the
    moves of its corners and their neighbours until none is left: no holes."""
    def flipped(P):
        n0 = np.cross(B0[tri[:, 1]] - B0[tri[:, 0]], B0[tri[:, 2]] - B0[tri[:, 0]])
        n1 = np.cross(P[tri[:, 1]] - P[tri[:, 0]], P[tri[:, 2]] - P[tri[:, 0]])
        return (n0 * n1).sum(1) < 0
    nb = [[] for _ in range(len(B))]
    for a, b, c in tri:
        nb[a] += (b, c); nb[b] += (a, c); nb[c] += (a, b)
    d = B - B0
    for r in range(rounds):
        f = flipped(B0 + d)
        if not f.any():
            break
        verts = set(tri[f].ravel())
        for _ in range(2):   # grow by two rings
            verts |= {n for v in list(verts) for n in nb[v]}
        for v in verts:
            if nb[v]:
                d[v] = 0.5 * d[v] + 0.5 * d[nb[v]].mean(0)
    return B0 + d, int(flipped(B0 + d).sum())


def summary(rep):
    out = []
    for view, e in rep.items():
        r = np.array([d for _, d in e["rows"]]) if e["rows"] else np.zeros(1)
        c = np.array([d for _, d in e["cols"]]) if e["cols"] else np.zeros(1)
        out.append(f"{view}: rows |d| {np.abs(r).mean():.2f} px (max {np.abs(r).max():.0f}), "
                   f"chin bottom |d| {np.abs(c).mean():.2f} px (max {np.abs(c).max():.0f})")
    return "; ".join(out)


def main():
    src, dst = sys.argv[1:3]
    m = Model(src)
    targets = {view: photo_outline(view, v) for view, v in VIEWS.items()}
    B = m.B.copy()
    for r in range(ROUNDS):
        rep = {}
        P, D, W = constraints(m, B, targets, rep)
        if r == 0:
            first = summary(rep)
            print(f"profile_fit: before - {first}")
        xs, zs = D[:, 0] != 0, D[:, 2] != 0
        xs |= ~zs   # held points (no move) belong to the forward field
        d = field(B, P[xs], D[xs], W[xs], BLUR_X) + field(B, P[zs], D[zs], W[zs], BLUR_Z)
        B = B + STEP * d
    B, left = untangle(m.B, B, m.tri)
    rep = {}
    constraints(m, B, targets, rep)
    print(f"profile_fit: {left} triangles still turned over")
    print(f"profile_fit: after  - {summary(rep)}")
    move = np.linalg.norm(B - m.B, axis=1)
    print(f"profile_fit: moved by up to {move.max() * 1000:.1f} mm ({(move > 0.0005).sum()} vertices > 0.5 mm)")
    if "--report" in sys.argv:
        json.dump(rep, open(dst + ".report.json", "w"), default=int)
    m.write(dst, B)
    print(f"profile_fit: wrote {dst}")


if __name__ == "__main__":
    main()
