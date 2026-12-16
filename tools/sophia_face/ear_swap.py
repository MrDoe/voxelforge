"""Give Sophia real ears: the scan's left ear in place of the built ear shells.

    python ear_swap.py in.glb out.glb

The ear shells blender_drystyle.py builds from four fitted points (an oval with
a rim and a hollow) do not read as ears in profile. ear_scan.npz holds a left
ear cut out of the T-pose model (assets/models/female_survivor_tpose.glb, see
ear_cut.py): helix, antihelix, concha, tragus, lobe. For each side it is
  - fitted in 2D to the ear outline of that side's studio profile picture
    (ear_outline.json, cameras sleft / sright of fit.json): a similarity from
    the outlines' moments, refined on their overlap, then a smooth radial
    correction so the outlines meet; the right ear is the left one mirrored;
  - lifted off her head along that camera's ray: depth of her head there
    (without hair and old shells) minus the ear's own relief, scaled like the
    outline, its deepest point 1.5 mm inside the head;
  - given a back side (the same surface 0.4 mm further in, facing the head);
  - painted from the picture: its UVs map the picture's ear box into the old
    shell's texture cell, which gets the picture's ear (flat normals there).
Skin weights and the other vertex attributes come from the nearest old shell
vertex. Prints each ear's centre (hair_photo.py keeps its scalp paint off it).

Needs torch with CUDA and nvdiffrast (~/.venvs/sophia-fit).
"""
import io
import json
import math
import os
import struct
import sys

import numpy as np
import torch
import nvdiffrast.torch as dr
from PIL import Image, ImageDraw, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import fit  # noqa: E402
import hair_photo as hp  # noqa: E402

FIT = json.load(open(os.path.join(HERE, "fit.json")))
OUTLINE = json.load(open(os.path.join(HERE, "ear_outline.json")))
SCAN = np.load(os.path.join(HERE, "ear_scan.npz"))
REFS = os.environ.get("VF_EAR_REFS", os.path.join(HERE, "refs"))
SCAN_PX = 0.28 / 1024       # metres per pixel of the scan view the ear was cut in
SINK, BACK = 0.0015, 0.0004
W, H = 864, 1152


def read_prim(j, binc):
    pr = j["meshes"][0]["primitives"][0]
    att = {k: hp.accessor(j, binc, i)[1].copy() for k, i in pr["attributes"].items()}
    idx = hp.accessor(j, binc, pr["indices"])[1].reshape(-1, 3).astype(np.int64)
    return pr, att, idx


def image_of(j, binc, index):
    bv = j["bufferViews"][j["images"][index]["bufferView"]]
    o = bv.get("byteOffset", 0)
    return Image.open(io.BytesIO(bytes(binc[o:o + bv["byteLength"]])))


def write(path, j, binc, pr, att, idx, images):
    """Repack the buffer: the primitive's accessors and the given images new, the rest as it was."""
    new = {}
    for k, i in pr["attributes"].items():
        new[j["accessors"][i]["bufferView"]] = (i, att[k])
    new[j["accessors"][pr["indices"]]["bufferView"]] = (pr["indices"], idx.reshape(-1, 1).astype("<u4"))
    for img_i, (pil, mime) in images.items():
        buf = io.BytesIO()
        pil.save(buf, "PNG" if "png" in mime else "JPEG", quality=95)
        new[j["images"][img_i]["bufferView"]] = (None, buf.getvalue())
    out = bytearray()
    for bi, bv in enumerate(j["bufferViews"]):
        if bi in new:
            acc, data = new[bi]
            if acc is not None:
                a = j["accessors"][acc]
                dt = {5126: "<f4", 5123: "<u2", 5125: "<u4", 5121: "u1"}[a["componentType"]]
                arr = np.ascontiguousarray(data.astype(dt))
                a["count"] = int(arr.shape[0])
                if "min" in a:
                    a["min"] = arr.reshape(arr.shape[0], -1).min(0).tolist()
                    a["max"] = arr.reshape(arr.shape[0], -1).max(0).tolist()
                data = arr.tobytes()
        else:
            o = bv.get("byteOffset", 0)
            data = bytes(binc[o:o + bv["byteLength"]])
        bv["byteOffset"] = len(out)
        bv["byteLength"] = len(data)
        out += data + b"\0" * ((4 - len(data) % 4) % 4)
    j["buffers"][0]["byteLength"] = len(out)
    js = json.dumps(j, separators=(",", ":")).encode()
    js += b" " * ((4 - len(js) % 4) % 4)
    blob = (b"glTF" + struct.pack("<II", 2, 12 + 8 + len(js) + 8 + len(out))
            + struct.pack("<II", len(js), 0x4E4F534A) + js + struct.pack("<II", len(out), 0x004E4942) + bytes(out))
    tmp = path + ".tmp"
    open(tmp, "wb").write(blob)
    os.replace(tmp, path)


def components(tri, verts):
    """Connected pieces among triangles whose corners are all in `verts` (a bool mask)."""
    t = tri[verts[tri].all(1)]
    par = {}

    def find(x):
        root = x
        while par.get(root, root) != root:
            root = par[root]
        while par.get(x, x) != root:
            par[x], x = root, par.get(x, x)
        return root
    for a, b, c in t:
        for p, q in ((a, b), (b, c)):
            rp, rq = find(p), find(q)
            if rp != rq:
                par[rp] = rq
    lab = {}
    for v in np.unique(t):
        lab.setdefault(find(v), []).append(v)
    return [np.array(v) for v in lab.values()]


def old_shell(B, uv, tri, mid):
    """Vertices of the built ear shell near `mid`: its two sheets (pieces of
    >= 500 vertices within one texture cell) and every vertex in that cell."""
    near = np.linalg.norm(B - mid, axis=1) < 0.035
    sheets = [c for c in components(tri, near) if len(c) >= 500 and np.ptp(uv[c], 0).max() < 0.02]
    assert len(sheets) >= 2, f"ear shell not found near {mid}"
    cell = np.concatenate(sheets)
    lo, hi = uv[cell].min(0) - 1e-4, uv[cell].max(0) + 1e-4
    shell = near & (uv >= lo).all(1) & (uv <= hi).all(1)
    front = max(sheets, key=lambda c: np.ptp(uv[c], 0).prod())
    return shell, uv[front].min(0), uv[front].max(0)


def mask_of(poly, size=(W, H)):
    m = Image.new("L", size, 0)
    ImageDraw.Draw(m).polygon([tuple(p) for p in poly], fill=255)
    return np.asarray(m) > 0


def ear_mask(xy, tri):
    m = Image.new("L", (W, H), 0)
    d = ImageDraw.Draw(m)
    for t in tri:
        d.polygon([tuple(xy[i]) for i in t], fill=255)
    return np.asarray(m) > 0


def fit2d(src, tri, poly):
    """Map the scan ear's 2D points `src` onto the picture outline `poly`."""
    target = mask_of(poly)
    ty, tx = np.nonzero(target)
    tc = np.array([tx.mean(), ty.mean()])

    def moments(x, y):
        c = np.array([x.mean(), y.mean()])
        cov = np.cov(np.stack([x - c[0], y - c[1]]))
        w, v = np.linalg.eigh(cov)
        return c, math.atan2(v[1, 1], v[0, 1]), len(x)
    sm = ear_mask(np.clip(src - src.mean(0) + tc, 0, [W - 1, H - 1]), tri)
    sy, sx = np.nonzero(sm)
    _, ang_t, area_t = moments(tx, ty)
    _, ang_s, area_s = moments(sx, sy)
    scale = math.sqrt(area_t / area_s)
    rot = ang_t - ang_s
    rot = (rot + math.pi / 2) % math.pi - math.pi / 2   # the long axes, either way round
    c0 = src.mean(0)

    def place(p, s, r, off):
        R = np.array([[math.cos(r), -math.sin(r)], [math.sin(r), math.cos(r)]])
        return (p - c0) @ R.T * s + tc + off

    def iou(s, r, off):
        m = ear_mask(place(src, s, r, off), tri)
        return (m & target).sum() / max((m | target).sum(), 1)
    best = (iou(scale, rot, np.zeros(2)), scale, rot, np.zeros(2))
    for step in (4.0, 2.0, 1.0, 0.5):
        better = True
        while better:
            better = False
            _, s, r, off = best
            for ds, dr_, dx, dy in ((1.03, 0, 0, 0), (1 / 1.03, 0, 0, 0), (1, 0.03, 0, 0), (1, -0.03, 0, 0),
                                    (1, 0, step, 0), (1, 0, -step, 0), (1, 0, 0, step), (1, 0, 0, -step)):
                cand = (s * ds, r + dr_, off + np.array([dx, dy]))
                v = iou(*cand)
                if v > best[0] + 1e-4:
                    best, better = (v,) + cand, True
    v, s, r, off = best
    xy = place(src, s, r, off)
    # radial correction: per direction from the target's centre, the outline radius
    # of the target over the ear's, smoothed, applied to every point
    m = ear_mask(xy, tri)
    angs = np.linspace(-math.pi, math.pi, 72, endpoint=False)

    def radius(mask):
        yy, xx = np.nonzero(mask)
        a = np.arctan2(yy - tc[1], xx - tc[0])
        rr = np.hypot(xx - tc[0], yy - tc[1])
        k = ((a + math.pi) / (2 * math.pi) * 72).astype(int) % 72
        out = np.zeros(72)
        np.maximum.at(out, k, rr)
        return out
    rt, rm = radius(target), radius(m)
    f = np.where(rm > 1, rt / np.maximum(rm, 1), 1.0)
    f = np.clip(f, 0.7, 1.4)
    for _ in range(3):
        f = (np.roll(f, 1) + 2 * f + np.roll(f, -1)) / 4
    a = np.arctan2(xy[:, 1] - tc[1], xy[:, 0] - tc[0])
    fa = np.interp(a, angs + math.pi / 72, f, period=2 * math.pi)
    xy = tc + (xy - tc) * fa[:, None]
    after = ear_mask(xy, tri)
    print(f"ear_swap: outline IoU {v:.3f} after the similarity, "
          f"{(after & target).sum() / (after | target).sum():.3f} after the radial correction; scale {s:.3f}")
    return xy, s


def main():
    src, dst = sys.argv[1:3]
    j, binc = hp.glb_parts(open(src, "rb").read())
    pr, att, tri = read_prim(j, binc)
    G = att["POSITION"]
    B = np.stack([G[:, 0], -G[:, 2], G[:, 1]], 1).astype(np.float64)
    uv = att["TEXCOORD_0"].astype(np.float64)
    hair = att["_HAIR"][:, 0] > 0.1
    base_i = j["textures"][j["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"]["index"]]["source"]
    norm_i = j["textures"][j["materials"][0]["normalTexture"]["index"]]["source"] if "normalTexture" in j["materials"][0] else None
    base = np.asarray(image_of(j, binc, base_i).convert("RGB")).copy()
    normal = np.asarray(image_of(j, binc, norm_i).convert("RGB")).copy() if norm_i is not None else None
    ctx = dr.RasterizeCudaContext()

    shells, cells = {}, {}
    for tag in "lr":
        mid = np.mean([FIT["points"][k + "_" + tag] for k in ("eartop", "lobe", "tragus", "earback")], 0)
        shells[tag], lo, hi = old_shell(B, uv, tri, mid)
        cells[tag] = (lo, hi)
        print(f"ear_swap: {tag}: old shell {shells[tag].sum()} vertices, texture cell {lo.round(4)}..{hi.round(4)}")
    gone = shells["l"] | shells["r"]
    keep_tri = tri[~gone[tri].any(1)]
    # her head without hair and old shells, for the depth under each ear
    head_tri = keep_tri[~hair[keep_tri].any(1)]
    Pt = torch.tensor(B, dtype=torch.float32, device="cuda")
    HT = torch.tensor(head_tri.astype(np.int32), device="cuda")

    newP, newT, newUV, newN, newTan, newSrc = [], [], [], [], [], []
    count = len(B)
    for tag, view in (("l", "sleft"), ("r", "sright")):
        cam = FIT["cameras"][view]
        pos, right, up, fwd, f = fit.camera(cam)
        c = hp.clip_of(cam, Pt)[None].contiguous()
        rast, _ = dr.rasterize(ctx, c, HT, (H, W))
        z, _ = dr.interpolate(c[..., 3:4].contiguous(), rast, HT)
        depth = torch.where(rast[..., 3:4] > 0, z, torch.zeros_like(z))[0, ..., 0].flip(0).cpu().numpy()
        sxy = np.stack([SCAN["px"], SCAN["py"]], 1).astype(np.float64)
        T = SCAN["T"].astype(np.int64)
        if tag == "r":                       # her right ear: the left one mirrored
            sxy[:, 0] = 1024 - sxy[:, 0]
        poly = np.array(OUTLINE[view], float)
        xy, s = fit2d(sxy, T, poly)
        xi = np.clip(np.round(xy[:, 0]).astype(int), 0, W - 1)
        yi = np.clip(np.round(xy[:, 1]).astype(int), 0, H - 1)
        zh = depth[yi, xi]
        if (zh <= 0).any():                  # off her head: the nearest head depth
            ok = zh > 0
            zh[~ok] = np.median(zh[ok])
        zc = float(np.median(zh))
        world = s * (zc / f) / SCAN_PX       # scan metres -> her metres
        lift = SCAN["lift"].astype(np.float64)
        rel = (lift - np.percentile(lift, 10)) * world
        zz = zh - rel + SINK
        d = (right[None] * ((xy[:, 0] - W / 2) * zz / f)[:, None] - up[None] * ((xy[:, 1] - H / 2) * zz / f)[:, None]
             + fwd[None] * zz[:, None])
        P = pos[None] + d
        # front faces toward the camera
        n = np.cross(P[T[:, 1]] - P[T[:, 0]], P[T[:, 2]] - P[T[:, 0]])
        if (n @ (-fwd) > 0).mean() < 0.5:
            T = T[:, ::-1]
            n = -n
        vn = np.zeros_like(P)
        for k in range(3):
            np.add.at(vn, T[:, k], n)
        vn /= np.maximum(np.linalg.norm(vn, axis=1), 1e-12)[:, None]
        tan = right - vn * (vn @ right)[:, None]
        tan /= np.maximum(np.linalg.norm(tan, axis=1), 1e-12)[:, None]
        # UVs: the picture's ear box into the old shell's texture cell
        lo, hi = cells[tag]
        bx0, by0 = poly.min(0) - 6
        bx1, by1 = poly.max(0) + 6
        tuv = np.stack([lo[0] + (xy[:, 0] - bx0) / (bx1 - bx0) * (hi[0] - lo[0]),
                        lo[1] + (xy[:, 1] - by0) / (by1 - by0) * (hi[1] - lo[1])], 1)
        # nearest old shell vertex: skin weights and the rest
        shell_idx = np.nonzero(shells[tag])[0]
        SB = torch.tensor(B[shell_idx], device="cuda")
        near = shell_idx[torch.cdist(torch.tensor(P, device="cuda"), SB).argmin(1).cpu().numpy()]
        n_v = len(P)
        Pb = P + fwd[None] * BACK
        newP += [P, Pb]
        newN += [vn, -vn]
        newTan += [np.concatenate([tan, np.ones((n_v, 1))], 1), np.concatenate([tan, -np.ones((n_v, 1))], 1)]
        newUV += [tuv, tuv]
        newSrc += [near, near]
        newT += [T + count, T[:, ::-1] + count + n_v]
        count += 2 * n_v
        # paint the cell from the picture
        pic = np.asarray(Image.open(os.path.join(REFS, f"{view}.jpg")).convert("RGB")).astype(np.float64)
        th, tw = base.shape[:2]
        c0, c1 = int(math.floor(lo[0] * tw)), int(math.ceil(hi[0] * tw))
        r0, r1 = int(math.floor(lo[1] * th)), int(math.ceil(hi[1] * th))
        cc, rr = np.meshgrid(np.arange(c0, c1), np.arange(r0, r1))
        fx = bx0 + ((cc + 0.5) / tw - lo[0]) / (hi[0] - lo[0]) * (bx1 - bx0)
        fy = by0 + ((rr + 0.5) / th - lo[1]) / (hi[1] - lo[1]) * (by1 - by0)
        x0, y0 = np.clip(np.floor(fx).astype(int), 0, W - 2), np.clip(np.floor(fy).astype(int), 0, H - 2)
        ax, ay = (fx - x0)[..., None], (fy - y0)[..., None]
        col = ((pic[y0, x0] * (1 - ax) + pic[y0, x0 + 1] * ax) * (1 - ay)
               + (pic[y0 + 1, x0] * (1 - ax) + pic[y0 + 1, x0 + 1] * ax) * ay)
        inside = mask_of(poly)[np.clip(np.round(fy).astype(int), 0, H - 1), np.clip(np.round(fx).astype(int), 0, W - 1)]
        inside = np.asarray(Image.fromarray((inside * 255).astype(np.uint8)).filter(ImageFilter.MinFilter(3))) > 0
        fill = col.copy()
        have = inside.copy()
        for _ in range(64):                  # outside her ear: grow the ear's colours outwards
            if have.all():
                break
            acc = np.zeros_like(fill)
            n_ = np.zeros(have.shape)
            for dy, dx in ((0, 1), (0, -1), (1, 0), (-1, 0)):
                sh = np.roll(np.roll(have, dy, 0), dx, 1)
                acc += np.roll(np.roll(fill * have[..., None], dy, 0), dx, 1) * sh[..., None]
                n_ += sh
            grow = (~have) & (n_ > 0)
            fill[grow] = acc[grow] / n_[grow][:, None]
            have |= grow
        base[r0:r1, c0:c1] = np.clip(fill, 0, 255).astype(np.uint8)
        if normal is not None:
            normal[r0:r1, c0:c1] = (128, 128, 255)
        centre = P.mean(0)
        print(f"ear_swap: {tag}: {n_v} vertices from the scan ear, centre {centre.round(4).tolist()}, "
              f"spans {np.ptp(P, 0).round(4).tolist()} m")

    # the new vertex arrays: copies of the nearest old shell vertex, then the new geometry
    src_all = np.concatenate(newSrc)
    P_all = np.concatenate(newP)
    for k in att:
        att[k] = np.concatenate([att[k], att[k][src_all]])
    n0 = len(B)
    att["POSITION"][n0:] = np.stack([P_all[:, 0], P_all[:, 2], -P_all[:, 1]], 1)
    N_all = np.concatenate(newN)
    att["NORMAL"][n0:] = np.stack([N_all[:, 0], N_all[:, 2], -N_all[:, 1]], 1)
    Tn = np.concatenate(newTan)
    att["TANGENT"][n0:] = np.stack([Tn[:, 0], Tn[:, 2], -Tn[:, 1], Tn[:, 3]], 1)
    att["TEXCOORD_0"][n0:] = np.concatenate(newUV)
    if "_HAIR" in att:
        att["_HAIR"][n0:] = 0.0
    idx = np.concatenate([keep_tri] + newT)
    images = {base_i: (Image.fromarray(base), j["images"][base_i]["mimeType"])}
    if normal is not None:
        images[norm_i] = (Image.fromarray(normal), j["images"][norm_i]["mimeType"])
    write(dst, j, binc, pr, att, idx, images)
    print(f"ear_swap: wrote {dst}")


if __name__ == "__main__":
    main()
