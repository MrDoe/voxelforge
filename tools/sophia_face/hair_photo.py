"""Colour Sophia's dry hair strands from the studio target pictures.

    python hair_photo.py in.glb out.glb PHOTOS_DIR [views]

Every strand of the dry hair (vertices with _HAIR) gets its own strip of the
texture, 2 texels wide and L long, in a block of the atlas no triangle uses.
Along the strip, each texel takes the colour the pictures show where that part
of the strand is: projected through the fitted cameras of fit.json, only where
the strand is the first surface the camera meets (depth test with nvdiffrast),
weighted by how squarely it faces the camera. A strand no picture sees (under
the outer ones) takes the colour of what covers it, darkened. Pixels of skin or
shirt (a strand passing in front of the ear) are not taken.

The engine's fur cards read the strands' texture at their vertices
(voxel/fur_cards.cpp), so they follow.

Needs torch with CUDA and nvdiffrast (here: ~/.venvs/sophia-fit, its torch
linked in from another venv by a .pth file).
"""
import io
import json
import os
import struct
import sys

import numpy as np
import torch
import nvdiffrast.torch as dr
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import fit  # noqa: E402

FIT = json.load(open(os.path.join(HERE, "fit.json")))
L = 16  # texels along a strand


def glb_parts(raw):
    jl = struct.unpack("<I", raw[12:16])[0]
    j = json.loads(raw[20:20 + jl])
    off = 20 + jl + 8
    bl = struct.unpack("<I", raw[20 + jl:24 + jl])[0]
    return j, bytearray(raw[off:off + bl])


def accessor(j, binc, i):
    a = j["accessors"][i]
    bv = j["bufferViews"][a["bufferView"]]
    n = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}[a["type"]]
    dt = np.dtype({5126: "<f4", 5123: "<u2", 5125: "<u4", 5121: "u1"}[a["componentType"]])
    o = bv.get("byteOffset", 0) + a.get("byteOffset", 0)
    assert bv.get("byteStride", n * dt.itemsize) == n * dt.itemsize
    return o, np.frombuffer(bytes(binc[o:o + a["count"] * n * dt.itemsize]), dt).reshape(a["count"], n)


def base_image(j, binc):
    tex = j["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"]["index"]
    img = j["textures"][tex]["source"]
    bv = j["bufferViews"][j["images"][img]["bufferView"]]
    o = bv.get("byteOffset", 0)
    return img, Image.open(io.BytesIO(bytes(binc[o:o + bv["byteLength"]]))), j["images"][img]["mimeType"]


def write_glb(path, j, binc, img, pil, mime):
    """The GLB with its base-colour image replaced (the buffer views after it shift)."""
    bv = j["bufferViews"][j["images"][img]["bufferView"]]
    buf = io.BytesIO()
    pil.save(buf, "PNG" if "png" in mime else "JPEG", quality=95)
    new = buf.getvalue()
    o, n = bv.get("byteOffset", 0), bv["byteLength"]
    newp = new + b"\0" * ((4 - len(new) % 4) % 4)
    oldp = n + (4 - n % 4) % 4
    binc = bytes(binc[:o]) + newp + bytes(binc[o + oldp:])
    bv["byteLength"] = len(new)
    for other in j["bufferViews"]:
        if other is not bv and other.get("byteOffset", 0) > o:
            other["byteOffset"] += len(newp) - oldp
    j["buffers"][0]["byteLength"] = len(binc)
    js = json.dumps(j, separators=(",", ":")).encode()
    js += b" " * ((4 - len(js) % 4) % 4)
    out = (b"glTF" + struct.pack("<II", 2, 12 + 8 + len(js) + 8 + len(binc))
           + struct.pack("<II", len(js), 0x4E4F534A) + js + struct.pack("<II", len(binc), 0x004E4942) + binc)
    tmp = path + ".tmp"
    open(tmp, "wb").write(out)
    os.replace(tmp, path)


def clip_of(cam, P, W=864, H=1152, near=0.05, far=5.0):
    pos, right, up, fwd, f = fit.camera(cam)
    t = lambda x: torch.as_tensor(np.asarray(x), dtype=P.dtype, device=P.device)
    d = P - t(pos)
    z = d @ t(fwd)
    return torch.stack([f * (d @ t(right)) / (W / 2), f * (d @ t(up)) / (H / 2),
                        z * (far + near) / (far - near) - 2 * far * near / (far - near), z], 1)


def strands(hair, tri, n):
    """Connected components of the hair triangles: one label per strand."""
    ht = tri[hair[tri].all(1)]
    lab = np.arange(n)
    for _ in range(200):
        old = lab.copy()
        m = lab[ht].min(1)
        for k in range(3):
            np.minimum.at(lab, ht[:, k], m)
        lab = lab[lab]
        if (lab == old).all():
            break
    return lab


def free_block(uv, tri, W, H, need, cell=64):
    used = np.zeros((H // cell, W // cell), bool)
    t = uv[tri] % 1.0
    lo = np.floor(t.min(1) * [W, H] / cell).astype(int)
    hi = np.floor(t.max(1) * [W, H] / cell).astype(int)
    small = (hi - lo).max(1) < 40  # (triangles that wrap the atlas are not real coverage)
    for (x0, y0), (x1, y1) in zip(lo[small], hi[small]):
        used[y0:y1 + 1, x0:x1 + 1] = True
    for s in range(2, 33):
        if (s * cell) ** 2 < need:
            continue
        for gy in range(1, used.shape[0] - s - 1):
            for gx in range(1, used.shape[1] - s - 1):
                if not used[gy:gy + s, gx:gx + s].any():
                    return gx * cell, gy * cell, s * cell
    raise SystemExit("hair_photo: no free room in the atlas")


def under_hair(ctx, tex, B, UV, tri, hair, Qa, Ca, cell=0.004, reach=4):
    """What shows between the strands takes their colour.

    The scalp under the strands is painted a near-black brown (blender_drystyle)
    and the neck behind the ears is bare skin: between the strands both showed
    as dark streaks over the side of her head and a pale patch behind the ear,
    where the pictures have hair only. Every texel of her head and neck that
    lies under her hair (strands within reach*cell, ~16 mm) and is not her face
    takes the strands' mean colour there, a shade darker (the light that gets
    between the strands is less). VF_HAIR_UNDER_DIAG=1 paints them magenta.
    """
    skin_t = tri[~hair[tri].any(1)]
    uv = torch.tensor(UV[skin_t].reshape(-1, 2), dtype=torch.float32, device="cuda")
    clip = torch.cat([uv * 2 - 1, torch.zeros_like(uv[:, :1]), torch.ones_like(uv[:, :1])], 1)[None].contiguous()
    T = torch.arange(len(skin_t) * 3, dtype=torch.int32, device="cuda").reshape(-1, 3)
    res = tex.shape[0]
    rast, _ = dr.rasterize(ctx, clip, T, (res, res))
    pos = torch.tensor(B[skin_t].reshape(-1, 3), dtype=torch.float32, device="cuda")[None].contiguous()
    P, _ = dr.interpolate(pos, rast, T)
    m = (rast[0, ..., 3] > 0).cpu().numpy()
    yy, xx = np.nonzero(m)
    p = P[0].cpu().numpy()[yy, xx]
    near = np.all((p > Qa.min(0) - reach * cell) & (p < Qa.max(0) + reach * cell), 1)
    yy, xx, p = yy[near], xx[near], p[near]
    # the strands' colours in cells, spread over `reach` cells around them
    lo = np.minimum(Qa.min(0), p.min(0)) - (reach + 2) * cell
    ijk = np.floor((Qa - lo) / cell).astype(int)
    dims = np.floor((np.maximum(Qa.max(0), p.max(0)) - lo) / cell).astype(int) + reach + 3
    lin = np.ravel_multi_index(ijk.T, dims)
    sums = np.zeros((np.prod(dims), 3))
    cnt = np.zeros(np.prod(dims))
    np.add.at(sums, lin, Ca)
    np.add.at(cnt, lin, 1)
    sums, cnt = sums.reshape(*dims, 3), cnt.reshape(dims)
    for axis in range(3):
        s, c = sums.copy(), cnt.copy()
        for k in range(1, reach + 1):
            s = s + np.roll(sums, k, axis) + np.roll(sums, -k, axis)
            c = c + np.roll(cnt, k, axis) + np.roll(cnt, -k, axis)
        sums, cnt = s, c
    # read trilinearly between the cells (nearest-cell reads showed as 4 mm blocks)
    f = (p - lo) / cell - 0.5
    i0 = np.floor(f).astype(int)
    f -= i0
    S3, N1 = np.zeros((len(p), 3)), np.zeros(len(p))
    for c in range(8):
        o = np.array([(c >> 2) & 1, (c >> 1) & 1, c & 1])
        wt = np.prod(np.where(o, f, 1 - f), 1)
        qlin = np.ravel_multi_index((i0 + o).T, dims)
        S3 += sums.reshape(-1, 3)[qlin] * wt[:, None]
        N1 += cnt.reshape(-1)[qlin] * wt
    n = N1
    col = S3 / np.maximum(n, 1e-6)[:, None]
    # where: the scalp painted dark (wherever it is), and the bare neck behind
    # the ears down to the shoulders' top - not her face, ears or shoulders
    old = tex[yy, xx]
    scalp = np.clip((0.16 - old @ np.array([0.30, 0.59, 0.11])) / 0.04, 0, 1)
    x, y, z = p[:, 0], p[:, 1], p[:, 2]
    ear = np.exp(-((x + 0.014) ** 2 + (np.abs(y) - 0.071) ** 2 + (z - 0.684) ** 2) / (2 * 0.011 ** 2))  # the scan ears (ear_swap.py)
    back = -0.020 + 0.016 * np.clip((0.672 - z) / 0.012, 0, 1)  # below the lobe, up to the ear's line
    neck = np.clip((back - x) / 0.010, 0, 1) * np.clip((z - 0.600) / 0.02, 0, 1) * (1 - np.clip(ear * 1.5, 0, 1))
    w = np.maximum(scalp, neck) * np.clip(n / 40.0, 0, 1)
    sel = w > 0.02
    # in render terms: the scalp lies in the strands' shade, the neck in the
    # open, and skin is shaded brighter than strands (its sheen, the light
    # coming out of it): the open neck needs a much darker texel to read as hair
    # (the head above the ear lobes lies in their shade like the scalp)
    open_ = np.clip((0.685 - z) / 0.03, 0, 1) * (scalp < neck)
    g_in, g_open = float(os.environ.get("VF_HAIR_UNDER_GAIN", "1.25")), float(os.environ.get("VF_HAIR_NECK_GAIN", "0.45"))
    gain = g_in + (g_open - g_in) * open_
    if os.environ.get("VF_HAIR_UNDER_DEBUG"):
        for nm, mk in (("scalp", scalp > 0.5), ("neck", neck > 0.5)):
            mk = mk & sel
            print(nm, mk.sum(), "col", col[mk].mean(0).round(3), "w", w[mk].mean().round(2), "old", old[mk].mean(0).round(3))
    print(f"hair_photo: {sel.sum()} texels under her hair take the strands' colour")
    diag = os.environ.get("VF_HAIR_UNDER_DIAG") == "1"
    new = np.array([1.0, 0.0, 1.0]) * np.ones((sel.sum(), 1)) if diag else np.clip(gain[sel, None] * col[sel], 0, 1)
    ty, tx, ws = yy[sel], xx[sel], w[sel, None]  # (uv v = 0 is the image's top row)
    tex[ty, tx] += (new - tex[ty, tx]) * ws
    # and two texels out into the gutters no triangle covers (sampling at a
    # seam reaches them: thin light lines otherwise)
    for _ in range(2):
        for dy, dx in ((0, 1), (0, -1), (1, 0), (-1, 0)):
            gy, gx = np.clip(ty + dy, 0, res - 1), np.clip(tx + dx, 0, res - 1)
            free = ~m[gy, gx]
            tex[gy[free], gx[free]] += (new[free] - tex[gy[free], gx[free]]) * ws[free]
            m[gy[free], gx[free]] = True
            ty, tx, new, ws = np.concatenate([ty, gy[free]]), np.concatenate([tx, gx[free]]), \
                np.concatenate([new, new[free]]), np.concatenate([ws, ws[free]])


def main():
    src, dst, photos = sys.argv[1:4]
    # PICTURE[:CAMERA]: sfront3 is the front picture with softer shadows, seen
    # through the same camera as sfront
    # (default: Christoph's turn video "8779" - frames 0..29 resampled into the
    # frames of the cameras gnear*, the front camera turned 0..105 degrees - and,
    # for her right side it does not show, the studio profile; without those
    # files the studio pictures)
    turn = ["gif_a0:gnear0", "gif_a8:gnear8", "gif_a15:gnear15", "gif_a22:gnear22", "gif_a29:gnear29", "sright"]
    views = (sys.argv[4].split(",") if len(sys.argv) > 4 else
             turn if all(os.path.exists(os.path.join(photos, v.split(":")[0] + ".jpg")) for v in turn)
             else ["sfront3:sfront", "sleft", "sright"])
    j, binc = glb_parts(open(src, "rb").read())
    prim = j["meshes"][0]["primitives"][0]
    _, G = accessor(j, binc, prim["attributes"]["POSITION"])
    B = np.stack([G[:, 0], -G[:, 2], G[:, 1]], 1).astype(np.float64)  # glTF -> Blender
    _, N = accessor(j, binc, prim["attributes"]["NORMAL"])
    NB = np.stack([N[:, 0], -N[:, 2], N[:, 1]], 1)
    uvo, UV = accessor(j, binc, prim["attributes"]["TEXCOORD_0"])
    UV = UV.copy()
    _, HA = accessor(j, binc, prim["attributes"]["_HAIR"])
    hair = HA[:, 0] > 0.5
    _, IDX = accessor(j, binc, prim["indices"])
    tri = IDX.reshape(-1, 3).astype(np.int64)

    lab = strands(hair, tri, len(B))
    hv = np.where(hair)[0]
    ids, inv, counts = np.unique(lab[hv], return_inverse=True, return_counts=True)
    img, pil, mime = base_image(j, binc)
    tex = np.asarray(pil.convert("RGB"), np.float32) / 255
    H, W = tex.shape[:2]
    X0, Y0, SZ = free_block(UV, tri, W, H, len(ids) * 2 * L)
    per_row = SZ // 2
    print(f"hair_photo: {len(ids)} strands, their strips at {X0},{Y0} ({SZ}x{SZ})")

    ctx = dr.RasterizeCudaContext()
    P = torch.tensor(B, dtype=torch.float32, device="cuda")
    T = torch.tensor(tri.astype(np.int32), device="cuda")
    depth, pics, cams = {}, {}, {}
    names = {}
    for spec in views:
        v, _, cam = spec.partition(":")
        names[v] = cam or v
    for v in list(names):  # without the soft-light front picture, the plain one
        if not os.path.exists(os.path.join(photos, v + ".jpg")) and os.path.exists(os.path.join(photos, names[v] + ".jpg")):
            names[names[v]] = names.pop(v)
    views = list(names)
    for v in views:
        c = clip_of(FIT["cameras"][names[v]], P)[None].contiguous()
        rast, _ = dr.rasterize(ctx, c, T, (1152, 864))
        z, _ = dr.interpolate(c[..., 3:4].contiguous(), rast, T)
        depth[v] = torch.where(rast[..., 3:4] > 0, z, torch.full_like(z, 1e9))[0, ..., 0].flip(0).cpu().numpy()
        pics[v] = np.asarray(Image.open(os.path.join(photos, v + ".jpg")).convert("RGB"), np.float32) / 255
        cams[v] = fit.camera(FIT["cameras"][names[v]])

    order = np.argsort(inv, kind="stable")
    starts = np.concatenate([[0], np.cumsum(counts)])
    strip = np.zeros((SZ, SZ, 3), np.float32)
    have = np.zeros((SZ, SZ), bool)
    seen = 0
    ts = (np.arange(L) + 0.5) / L
    where, colours, slots = [], [], []
    for k in range(len(ids)):
        vs = hv[order[starts[k]:starts[k + 1]]]
        key = np.round(UV[vs, 1], 5)  # the old strip ran down the strand: its v orders it
        pts = np.unique(key)
        if len(pts) < 2:
            continue
        cen = np.array([B[vs[key == q]].mean(0) for q in pts])
        nrm = np.array([NB[vs[key == q]].mean(0) for q in pts])
        t = (pts - pts.min()) / (pts.max() - pts.min())
        Q = np.stack([np.interp(ts, t, cen[:, a]) for a in range(3)], 1)
        Nq = np.stack([np.interp(ts, t, nrm[:, a]) for a in range(3)], 1)
        acc, wsum, under, uw = np.zeros((L, 3)), np.zeros(L), np.zeros((L, 3)), np.zeros(L)
        for v in views:
            pos, right, up, fwd, f = cams[v]
            d = Q - pos
            z = d @ fwd
            x, y = 432 + f * (d @ right) / z, 576 - f * (d @ up) / z
            xi, yi = np.clip(np.round(x).astype(int), 0, 863), np.clip(np.round(y).astype(int), 0, 1151)
            col = pics[v][yi, xi]
            skin = (col[:, 0] - col[:, 2] > 0.16) & (col[:, 0] > 0.42)
            shirt = col[:, 1] > col[:, 0] * 0.92
            inside = (x >= 0) & (x < 864) & (y >= 0) & (y < 1152) & ~skin & ~shirt
            first = inside & (z <= depth[v][yi, xi] + 0.004)
            face = np.abs((Nq * (pos - Q)).sum(1)) / np.linalg.norm(pos - Q, axis=1) / np.maximum(np.linalg.norm(Nq, axis=1), 1e-9)
            w = (0.2 + face) ** 2 * first
            acc += col * w[:, None]
            wsum += w
            under += col * inside[:, None]
            uw += inside
        # unseen and not even covered in a picture: the dark brown of her roots
        # in the pictures (the strands' old colour block is no guide any more)
        own = np.array([0.19, 0.15, 0.115])
        colr = np.where(wsum[:, None] > 0, acc / np.maximum(wsum, 1e-9)[:, None],
                        np.where(uw[:, None] > 0, 0.72 * under / np.maximum(uw, 1)[:, None], own))
        seen += int((wsum > 0).sum())
        # the turn videos: her lengths lighter, caramel towards the tips (roots dark)
        colr = colr + (np.array([0.45, 0.36, 0.27]) - colr) * (0.28 * ts ** 1.5)[:, None]
        sx, sy = (k % per_row) * 2, (k // per_row) * L
        where.append(Q)
        colours.append(colr)
        slots.append((sx, sy))
        along = np.interp(key, pts, t)
        UV[vs, 0] = (X0 + sx + 1.0) / W
        UV[vs, 1] = (Y0 + sy + 0.5 + along * (L - 1)) / H
    print(f"hair_photo: {100.0 * seen / (len(ids) * L):.0f}% of the strands' texels seen by a picture")
    # neighbouring strands share their light: each texel half its own colour, half
    # the mean of the strands within ~6 mm (one strand bright beside a dark one
    # showed as blocks, the pictures' hair is finer than her strands)
    Qa, Ca = np.concatenate(where), np.concatenate(colours)
    cell = 0.004
    ijk = np.floor((Qa - Qa.min(0)) / cell).astype(int) + 1
    dims = ijk.max(0) + 2
    lin = np.ravel_multi_index(ijk.T, dims)
    sums = np.zeros((np.prod(dims), 3))
    cnt = np.zeros(np.prod(dims))
    np.add.at(sums, lin, Ca)
    np.add.at(cnt, lin, 1)
    sums, cnt = sums.reshape(*dims, 3), cnt.reshape(dims)
    for axis in range(3):  # a 3-cell box, three times over
        sums = sums + np.roll(sums, 1, axis) + np.roll(sums, -1, axis)
        cnt = cnt + np.roll(cnt, 1, axis) + np.roll(cnt, -1, axis)
    near = sums.reshape(-1, 3)[lin] / np.maximum(cnt.reshape(-1)[lin], 1)[:, None]
    Ca = 0.45 * Ca + 0.55 * near
    for k, (sx, sy) in enumerate(slots):
        strip[sy:sy + L, sx:sx + 2] = Ca[k * L:(k + 1) * L, None, :]
        have[sy:sy + L, sx:sx + 2] = True
    tex[Y0:Y0 + SZ, X0:X0 + SZ][have] = strip[have]
    under_hair(ctx, tex, B, UV, tri, hair, Qa, Ca)
    binc[uvo:uvo + UV.nbytes] = UV.astype("<f4").tobytes()
    write_glb(dst, j, binc, img, Image.fromarray((np.clip(tex, 0, 1) * 255 + 0.5).astype(np.uint8)), mime)
    print("hair_photo: wrote", dst)


if __name__ == "__main__":
    main()
