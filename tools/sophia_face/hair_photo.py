"""Colour Sophia's dry hair strands from the studio target pictures.

    python hair_photo.py in.glb out.glb PHOTOS_DIR [PICTURE:CAMERA,...]

Every strand of the dry hair (vertices with _HAIR) gets its own strip of the
texture, COLS texels wide and L long, in a block of the atlas no triangle uses.
Along the strip, each texel takes the colour the pictures show where that part
of the strand is: projected through the fitted cameras of fit.json, only where
the strand is the first surface the camera meets (depth test with nvdiffrast),
weighted by how squarely it faces the camera. A strand no picture sees (under
the outer ones) takes the colour of what covers it, darkened. Pixels of skin or
shirt (a strand passing in front of the ear) are not taken.

The default picture set is the studio stills (sfront3/sleft/sright), which are
the absolute colour and length reference. The older turn-GIF frames remain
available explicitly, but they are a different, lighter look and should not be
the default colour source. VF_HAIR_L / VF_HAIR_COLS change the strip size
(defaults 32 x 4); VF_HAIR_NEIGHBOUR sets cross-strand smoothing (default 0.25);
VF_HAIR_TIP_BLEND restores the old unconditional caramel-tip blend if set.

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
L = max(2, int(os.environ.get("VF_HAIR_L", "32")))      # texels along a strand
COLS = max(1, int(os.environ.get("VF_HAIR_COLS", "4")))  # texels across a ribbon
STUDIO_VIEWS = ["sfront3:sfront", "sleft", "sright"]
LEGACY_TURN_VIEWS = ["gif_a0:gnear0", "gif_a8:gnear8", "gif_a15:gnear15",
                     "gif_a22:gnear22", "gif_a29:gnear29", "sright"]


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


def free_strips(uv, tri, W, H, count, cols, length, cell=64):
    """Pixel top-left slots for `count` cols x length strips in unused atlas cells.

    The atlas has plenty of free AREA in connected regions, but often no one
    large square once the 8K body/head tiles are packed. The old square-only
    allocator could not fit 4x32 strips. A 64 px cell declared unused by every
    triangle bbox is safe to tile: each free cell holds several strips with a
    one-pixel margin. Falls back to erroring if the atlas is genuinely full.
    """
    if length + 2 > cell:
        cell = max(cell, length + 2)
    gw, gh = W // cell, H // cell
    used = np.zeros((gh, gw), bool)
    t = uv[tri] % 1.0
    lo = np.floor(t.min(1) * [W, H] / cell).astype(int)
    hi = np.floor(t.max(1) * [W, H] / cell).astype(int)
    small = (hi - lo).max(1) < max(2, int(40 * 64 / cell))  # wrapped seams are not real coverage
    for (x0, y0), (x1, y1) in zip(lo[small], hi[small]):
        used[max(0, y0):min(gh, y1 + 1), max(0, x0):min(gw, x1 + 1)] = True
    # One-pixel replicated gutters on all four sides of every strip: without
    # them the mip levels sampled the old free-cell texels next to a strip,
    # which showed as bright flecks on the crown and a streak behind the ear.
    stride = cols + 2
    per_cell = max(1, (cell - 2) // stride)
    slots = []
    for gy in range(1, max(1, gh - 1)):
        for gx in range(1, max(1, gw - 1)):
            if used[gy, gx]:
                continue
            for c in range(per_cell):
                if len(slots) >= count:
                    return slots
                sx = gx * cell + 1 + c * stride
                sy = gy * cell + 1
                if sx + cols >= (gx + 1) * cell - 1:
                    continue
                slots.append((sx, sy))
            if len(slots) >= count:
                return slots
    raise SystemExit(f"hair_photo: atlas has room for only {len(slots)} of {count} strips")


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
    # through the same camera as sfront. The studio stills are the default
    # absolute-colour source; pass LEGACY_TURN_VIEWS explicitly for the older
    # lighter turn-GIF look. The env var is a convenience for the build script.
    views_spec = (sys.argv[4] if len(sys.argv) > 4 else
                  os.environ.get("VF_HAIR_VIEWS") or ",".join(STUDIO_VIEWS))
    views = [v for v in views_spec.split(",") if v]
    if not views:
        raise SystemExit("hair_photo: no reference views selected")
    tip_blend = float(os.environ.get("VF_HAIR_TIP_BLEND", "0.20"))
    neighbour = float(os.environ.get("VF_HAIR_NEIGHBOUR", "0.25"))
    print("hair_photo: views =", ", ".join(views))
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
    slots = free_strips(UV, tri, W, H, len(ids), COLS, L)
    print(f"hair_photo: {len(ids)} strands, {COLS}x{L} strips packed into {len(set((x//64, y//64) for x, y in slots))} free atlas cells")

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
    seen = 0
    ts = (np.arange(L) + 0.5) / L
    where, colours, used_slots = [], [], []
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
        seen_here = wsum > 0
        colr = np.where(seen_here[:, None], acc / np.maximum(wsum, 1e-9)[:, None],
                        np.where(uw[:, None] > 0, 0.72 * under / np.maximum(uw, 1)[:, None], np.nan))
        seen += int(seen_here.sum())
        sx, sy = slots[k]
        where.append(Q)
        colours.append(colr)
        used_slots.append((sx, sy))
        along = np.interp(key, pts, t)
        # Preserve the ribbon's left/right coordinate: the two edges become
        # across = 0 and 1, so the COLS texels actually interpolate across the
        # lock instead of collapsing the whole ribbon to one column.
        uv_old = UV[vs, 0].copy()
        ulo, uhi = float(uv_old.min()), float(uv_old.max())
        across = ((uv_old - ulo) / (uhi - ulo) if uhi - ulo > 1e-7
                  else np.full(len(vs), 0.5))
        UV[vs, 0] = (sx + 0.5 + np.clip(across, 0.0, 1.0) * (COLS - 1)) / W
        UV[vs, 1] = (sy + 0.5 + along * (L - 1)) / H
    print(f"hair_photo: {100.0 * seen / (len(ids) * L):.0f}% of the strands' texels seen by a picture")
    # neighbouring strands share their light. Keep most of each strand's own
    # colour (the reference's hair is finer than the modelled ribbons); the
    # default only softens isolated bright/dark strands.
    neighbour = float(np.clip(neighbour, 0.0, 1.0))
    ash = np.array([float(v) for v in os.environ.get("VF_HAIR_ASH", "0.003,0.028,0.040").split(",")],
                   np.float32)
    Qa, Ca = np.concatenate(where), np.concatenate(colours)
    # Truly unseen texels (no picture covers them even behind another strand)
    # take the reference-derived root->tip profile in this length band, a
    # little darker because they are inside the mass. This replaces the old
    # hard-coded warm brown that biased the hidden lengths mahogany.
    finite = np.isfinite(Ca[:, 0])
    profile = np.zeros((L, 3), np.float32)
    for ri in range(L):
        vals = Ca[ri::L]
        ok = np.isfinite(vals[:, 0])
        profile[ri] = np.median(vals[ok], 0) if ok.any() else np.nan
    good = np.isfinite(profile[:, 0])
    if not good.any():
        profile[:] = np.array([0.16, 0.13, 0.10], np.float32)
    elif not good.all():
        for a in range(3):
            profile[:, a] = np.interp(np.arange(L), np.nonzero(good)[0], profile[good, a])
    for ri in range(L):
        vals = Ca[ri::L]
        miss = ~np.isfinite(vals[:, 0])
        if miss.any():
            vals[miss] = profile[ri] * 0.90
    # The studio stills supply the root/tip variation directly; the old
    # turn-GIF caramel ramp stays opt-in. Lift blue/green slightly to neutralise
    # the warm studio-lamp/red sheen and land on the reference's cool brown
    # (render median Lab [8.3, 8.0, 8.2] -> target [12.0, 5.5, 6.1]). The env
    # override is for a controlled A/B without editing the tool.
    Ca = np.clip(Ca + ash[None, :], 0.0, 1.0)
    if tip_blend > 0.0:
        tip_rep = np.tile(ts, len(where))
        tw = np.clip((tip_rep - 0.55) / 0.45, 0.0, 1.0)
        tw = tw * tw * (3.0 - 2.0 * tw)  # roots and mid-lengths untouched
        tip_rgb = np.array([0.38, 0.30, 0.23], np.float32)
        Ca = Ca + (tip_rgb - Ca) * (tip_blend * tw)[:, None]
    print("hair_photo: profile median RGB root -> tip:",
          " -> ".join(f"{profile[j].round(3).tolist()}" for j in (0, L // 3, 2 * L // 3, L - 1)))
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
    Ca = (1.0 - neighbour) * Ca + neighbour * near
    rows = np.arange(L, dtype=np.float32)
    centre = (COLS - 1) * 0.5
    across_idx = np.arange(COLS, dtype=np.float32)
    offs = ((across_idx - centre) / max(centre, 1.0))
    edge_tone = 1.0 - 0.06 * np.abs(offs)  # a lock is a little darker at its rim
    for k, (sx, sy) in enumerate(used_slots):
        base = Ca[k * L:(k + 1) * L]
        # Subtle, coherent fibre variation across the ribbon and along it.
        phase = (k * 0.61803398875) % (2.0 * np.pi)
        fibre = 1.0 + 0.028 * np.sin(rows[:, None] * 0.37
                                       + offs[None, :] * 2.2 + phase)
        tile = np.clip(base[:, None, :] * (edge_tone[None, :] * fibre)[..., None], 0.0, 1.0)
        padded = np.pad(tile, ((1, 1), (1, 1), (0, 0)), mode="edge")
        tex[sy - 1:sy + L + 1, sx - 1:sx + COLS + 1] = padded
    under_hair(ctx, tex, B, UV, tri, hair, Qa, Ca)
    binc[uvo:uvo + UV.nbytes] = UV.astype("<f4").tobytes()
    write_glb(dst, j, binc, img, Image.fromarray((np.clip(tex, 0, 1) * 255 + 0.5).astype(np.uint8)), mime)
    print("hair_photo: wrote", dst)


if __name__ == "__main__":
    main()
