"""Cut the scan's left ear out for ear_swap.py: writes ear_scan.npz.

    python ear_cut.py DECODED_TPOSE.glb [out.npz] [check.png]

The source is assets/models/female_survivor_tpose.glb, meshopt-compressed
(gltfpack). Decode it first with the meshoptimizer npm package: for every
bufferView with EXT_meshopt_compression, MeshoptDecoder.decodeGltfBuffer(target,
count, byteStride, source, mode, filter), then drop the extension and repack.

Its head is looked at from its left side (orthographic, 1024 px for 0.28 m). The
ear is everything inside a polygon round it (pixels of that view) that is skin
coloured in its texture and either seen from that side, or from tilted views
round it (up, down, toward the face: the folds under the helix; not from behind,
which would take the head skin behind the ear), or raised above the head (a
plane through a ring just outside the polygon). Pieces smaller than 2 % of the
largest are dropped (a strand of hair colour cut the front of the helix off).
Saved: positions P (scan units), triangles T, the view's pixel coordinates
px/py and each point's height above that plane (lift).

Needs torch with CUDA and nvdiffrast (~/.venvs/sophia-fit).
"""
import io
import math
import os
import sys

import numpy as np
import torch
import nvdiffrast.torch as dr
from matplotlib.path import Path
from PIL import Image, ImageDraw, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import hair_photo as hp  # noqa: E402

N, HALF = 1024, 0.14                     # the side view: pixels, half its width (scan units)
POLY = [(510, 372), (542, 375), (562, 386), (576, 404), (588, 430), (582, 455), (572, 478), (556, 494),
        (543, 503), (531, 509), (515, 512), (500, 505), (496, 480), (492, 440), (492, 402), (500, 382)]
RAISED, LIFT_MIN, SEEN_TOL = 0.001, -0.004, 0.0008
TILTS = ((0, 0), (25, 0), (-25, 0), (0, -25), (20, -20), (-20, -20), (0, 15))   # pitch, yaw (degrees)


def main():
    src = sys.argv[1]
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(HERE, "ear_scan.npz")
    j, b = hp.glb_parts(open(src, "rb").read())
    pr = j["meshes"][0]["primitives"][0]
    P = hp.accessor(j, b, pr["attributes"]["POSITION"])[1].astype(np.float64)
    tri = hp.accessor(j, b, pr["indices"])[1].reshape(-1, 3).astype(np.int64)
    uv = hp.accessor(j, b, pr["attributes"]["TEXCOORD_0"])[1] % 1.0
    pbr = j["materials"][pr["material"]]["pbrMetallicRoughness"]
    img = j["images"][j["textures"][pbr["baseColorTexture"]["index"]]["source"]]
    bv = j["bufferViews"][img["bufferView"]]
    o = bv.get("byteOffset", 0)
    tex = np.asarray(Image.open(io.BytesIO(bytes(b[o:o + bv["byteLength"]]))).convert("RGB")).astype(float) / 255

    # the side view (looking from +z, her left side), with a position buffer
    c = np.array([0.0, P.max(0)[1] - 0.11, 0.0])
    px = ((P[:, 0] - c[0]) / HALF * -1 + 1) / 2 * N
    py = (1 - (P[:, 1] - c[1]) / HALF) / 2 * N
    ctx = dr.RasterizeCudaContext()
    Pt = torch.tensor(P, dtype=torch.float32, device="cuda")
    Tt = torch.tensor(tri.astype(np.int32), device="cuda")
    clip = torch.stack([-(Pt[:, 0] - c[0]) / HALF, (Pt[:, 1] - c[1]) / HALF, -Pt[:, 2] / 4.0, torch.ones_like(Pt[:, 0])], 1)[None].contiguous()
    rast, _ = dr.rasterize(ctx, clip, Tt, (N, N))
    pos, _ = dr.interpolate(Pt[None], rast, Tt)
    pos = pos[0].flip(0).cpu().numpy()
    hit = (rast[0, ..., 3] > 0).flip(0).cpu().numpy()

    inside = Path(POLY).contains_points(np.stack([px, py], 1))
    # the head behind the ear: a plane through the visible surface on a ring outside the polygon
    m = Image.new("L", (N, N), 0)
    ImageDraw.Draw(m).polygon(POLY, fill=255)
    band = (np.asarray(m.filter(ImageFilter.MaxFilter(41))) > 0) & ~(np.asarray(m.filter(ImageFilter.MaxFilter(11))) > 0)
    yy, xx = np.nonzero(band & hit)
    coef = np.linalg.lstsq(np.stack([xx, yy, np.ones_like(xx)], 1).astype(float), pos[yy, xx, 2], rcond=None)[0]
    lift = P[:, 2] - (coef[0] * px + coef[1] * py + coef[2])

    xi = np.clip(np.round(px).astype(int), 0, N - 1)
    yi = np.clip(np.round(py).astype(int), 0, N - 1)
    seen = np.linalg.norm(P - pos[yi, xi], axis=1) < SEEN_TOL
    ec = P[inside & seen].mean(0)
    Pc = torch.tensor(P - ec, dtype=torch.float32, device="cuda")
    for pitch, yaw in TILTS:
        a, bb = math.radians(pitch), math.radians(yaw)
        Ry = torch.tensor([[math.cos(bb), 0, math.sin(bb)], [0, 1, 0], [-math.sin(bb), 0, math.cos(bb)]], dtype=torch.float32, device="cuda")
        Rx = torch.tensor([[1, 0, 0], [0, math.cos(a), -math.sin(a)], [0, math.sin(a), math.cos(a)]], dtype=torch.float32, device="cuda")
        Q = Pc @ (Rx @ Ry).T
        clip = torch.stack([-Q[:, 0] / 0.05, Q[:, 1] / 0.05, -Q[:, 2] / 0.5, torch.ones_like(Q[:, 0])], 1)[None].contiguous()
        r, _ = dr.rasterize(ctx, clip, Tt, (2048, 2048))
        vis = torch.unique(r[0, ..., 3].long() - 1)
        vis = vis[vis >= 0].cpu().numpy()
        sv = np.zeros(len(P), bool)
        sv[tri[vis].ravel()] = True
        if (pitch, yaw) != (0, 0):
            sv &= lift > LIFT_MIN        # not the head skin behind the lobe, seen from below
        seen |= sv

    th, tw = tex.shape[:2]
    vc = tex[np.clip((uv[:, 1] * th).astype(int), 0, th - 1), np.clip((uv[:, 0] * tw).astype(int), 0, tw - 1)]
    skin = (vc[:, 0] > 0.22) & (vc[:, 0] - vc[:, 2] > 0.09) & (vc[:, 0] > vc[:, 1] * 1.12)
    keep = inside & skin & (seen | (lift > RAISED))

    # every connected piece of some size
    kt = tri[keep[tri].all(1)]
    par = {}

    def find(x):
        while par.get(x, x) != x:
            par[x] = par.get(par[x], par[x])
            x = par[x]
        return x
    for a, bb, cc in kt:
        for p, q in ((a, bb), (bb, cc)):
            rp, rq = find(p), find(q)
            if rp != rq:
                par[rp] = rq
    labs = np.array([find(v) for v in kt[:, 0]])
    ul, inv = np.unique(labs, return_inverse=True)
    size = np.bincount(inv)
    ok = ul[size >= max(40, 0.02 * size.max())]
    keep = np.zeros(len(P), bool)
    keep[kt[np.isin(labs, ok)].ravel()] = True

    kt = tri[keep[tri].all(1)]
    used = np.unique(kt)
    remap = -np.ones(len(P), int)
    remap[used] = np.arange(len(used))
    np.savez_compressed(out, P=P[used].astype(np.float32), T=remap[kt].astype(np.int32),
                        px=px[used].astype(np.float32), py=py[used].astype(np.float32), lift=lift[used].astype(np.float32))
    print(f"ear_cut: {len(used)} vertices, {len(kt)} triangles in {len(ok)} pieces; wrote {out}")
    if len(sys.argv) > 3:
        im = Image.fromarray((np.where(hit[..., None], 0.6, 0.1) * 255).astype(np.uint8).repeat(3, 2))
        d = ImageDraw.Draw(im)
        d.line(POLY + [POLY[0]], fill=(0, 255, 0))
        for x, y in zip(px[used][::3], py[used][::3]):
            d.point((x, y), fill=(255, 0, 255))
        im.crop((440, 340, 640, 560)).resize((600, 660)).save(sys.argv[3])


if __name__ == "__main__":
    main()
