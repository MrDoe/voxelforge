"""Paint Sophia's skin and clothes with the texture of a Tripo model of her.

    python tripo_bake.py in.glb out.glb TRIPO_PLAIN.glb [--region head|upper]

The Tripo model (placed by tripo_align.json) looks like the studio pictures but
has no bones and no mouth to open; Sophia's model has both. Every texel of her
atlas that belongs to her skin or clothes (not hair strands, not the eyes) is
rasterised in texture space to its spot on her surface; cameras all round her
see the Tripo model there, and where its surface lies within a few millimetres
of hers along the ray of the camera that sees the spot most squarely, the texel
takes the Tripo texture's colour. Where no camera finds the Tripo surface close
(the arms: other pose) her own texture stays, and the edge between the two is
feathered. A spot only counts from a camera that sees it on her too: her teeth,
gums and tongue sit behind her closed lips there and keep their own colours (the
side teeth used to take the Tripo lips' red).
With --composite the Tripo colour is brought to the photo texture's tone, her face
and her body separately; round her eyes the photo texture stays as it is (lids,
lash line); her top below the bust, which the bake does not reach, takes the
colour of the top above it (top_in_one_colour).

Needs torch with CUDA and nvdiffrast (~/.venvs/sophia-fit).
"""
import json
import math
import os
import sys

import numpy as np

# (the 8192^2 atlas in several float copies: fragmentation must not end a build
# when the GPU is shared)
os.environ.setdefault("PYTORCH_CUDA_ALLOC_CONF", "expandable_segments:True")
import torch  # noqa: E402
import nvdiffrast.torch as dr
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import fit  # noqa: E402
import hair_photo as hp  # noqa: E402

FIT = json.load(open(os.path.join(HERE, "fit.json")))
REACH = 0.010   # her surface and the Tripo surface this close along the ray: the same spot
BODY_REACH = 0.035  # neck, chest, her top
HIDDEN = 0.002      # her own surface this much nearer the camera hides the spot (teeth behind her lips)
RES = (2304, 1728)


def camera_ring():
    base = list(FIT["cameras"]["sfront"])
    for el in (0.05, 0.45, -0.30):
        for turn in range(0, 360, 30):
            c = list(base)
            c[0] = base[0] + math.radians(turn)
            c[1] = el
            c[7] = base[7] * RES[0] / 1152  # same view, twice the pixels
            yield c


def clip(cam, P):
    pos, right, up, fwd, f = [torch.as_tensor(np.asarray(x), dtype=P.dtype, device=P.device) if i < 4 else x
                              for i, x in enumerate(fit.camera(cam))]
    d = P - pos
    z = d @ fwd
    return torch.stack([f * (d @ right) / (RES[1] / 2), f * (d @ up) / (RES[0] / 2),
                        z * (5.05 / 4.95) - 2 * 5.0 * 0.05 / 4.95, z], 1)


TOP_BELT, TOP_SIDE = 0.105, 0.15   # her belt's top edge (z) and the top's side seams (|y|): the hip pouches sit further out


def top_in_one_colour(out, ws, ctx, B, UV, tri):
    """The bake reaches down to z 0.30 only, so her top below the bust kept the
    scan's lighter khaki: in game a hard band under the bust. Its cloth there takes
    the mean and spread of the Tripo-painted top above (z 0.30..0.40), as far as it
    did not take the Tripo colour itself, fading out at her belt and toward her
    sides; its folds and print stay, never with more contrast than they had."""
    H, W = out.shape[:2]
    zt = B[tri][:, :, 2].mean(1)
    span = (UV[tri].max(1) - UV[tri].min(1)).max(1)
    T = torch.tensor(tri[(zt > TOP_BELT - 0.01) & (zt < 0.42) & (span < 0.05)].astype(np.int32), device=out.device)
    uvc = torch.tensor(np.stack([UV[:, 0] * 2 - 1, UV[:, 1] * 2 - 1, np.zeros(len(UV)), np.ones(len(UV))], 1),
                       dtype=torch.float32, device=out.device)[None].contiguous()
    rast, _ = dr.rasterize(ctx, uvc, T, (H, W))
    pos, _ = dr.interpolate(torch.tensor(B, device=out.device)[None], rast, T)
    ys, xs = torch.nonzero(rast[0, ..., 3] > 0, as_tuple=True)
    P = pos[0, ys, xs]
    del rast, pos
    z, y = P[:, 2], P[:, 1].abs()
    c = out[ys, xs]
    w = ws[ys, xs]
    skin = (c[:, 0] > c[:, 2] + 0.10) & (c[:, 0] > 0.35) & (c[:, 1] < c[:, 0] * 0.92)
    cloth = ~skin & (y < TOP_SIDE)
    ref = cloth & (z > 0.30) & (z < 0.40) & (w > 0.5)
    src = cloth & (z > 0.12) & (z < 0.27) & (w < 0.5)
    if ref.sum() < 1000 or src.sum() < 1000:
        print("tripo_bake: top - too few texels to even out, left as it is")
        return out
    mr, sr = c[ref].mean(0), c[ref].std(0)
    ms, ss = c[src].mean(0), c[src].std(0)
    # (never more contrast than it had: the stains and print on her belly would darken)
    moved = ((c - ms) * torch.minimum(sr / ss.clamp(min=1e-4), torch.ones_like(sr)) + mr).clamp(0, 1)
    fade = (((z - TOP_BELT) / 0.015).clamp(0, 1) * ((TOP_SIDE + 0.005 - y) / 0.01).clamp(0, 1)
            * (1 - w) * cloth.float() * (z < 0.32).float())
    out = out.clone()
    out[ys, xs] = c * (1 - fade[:, None]) + moved * fade[:, None]
    print(f"tripo_bake: top below the bust {ms.cpu().numpy().round(3)} -> {mr.cpu().numpy().round(3)} "
          f"({int((fade > 0.5).sum())} texels)")
    return out


def main():
    src, dst, tripo = sys.argv[1:4]
    region = sys.argv[sys.argv.index("--region") + 1] if "--region" in sys.argv else "upper"
    # how much of her own (photo-projected) texture stays under the Tripo one, 0..1
    photo = float(sys.argv[sys.argv.index("--photo") + 1]) if "--photo" in sys.argv else 0.0
    # --composite: the Tripo texture's coarse colour and light (seamless), brought to
    # the tone of her photo texture, under the photo texture's fine detail
    composite = "--composite" in sys.argv
    zmin = {"head": 0.56, "upper": 0.30}[region]
    al = json.load(open(os.path.join(HERE, "tripo_align.json")))
    dev = "cuda"
    ctx = dr.RasterizeCudaContext()

    j, binc = hp.glb_parts(open(src, "rb").read())
    pr = j["meshes"][0]["primitives"][0]
    G = hp.accessor(j, binc, pr["attributes"]["POSITION"])[1]
    B = np.stack([G[:, 0], -G[:, 2], G[:, 1]], 1).astype(np.float32)
    N = hp.accessor(j, binc, pr["attributes"]["NORMAL"])[1]
    NB = np.stack([N[:, 0], -N[:, 2], N[:, 1]], 1).astype(np.float32)
    UV = hp.accessor(j, binc, pr["attributes"]["TEXCOORD_0"])[1].astype(np.float32)
    hair = hp.accessor(j, binc, pr["attributes"]["_HAIR"])[1][:, 0] > 0.1
    eye = hp.accessor(j, binc, pr["attributes"]["_EYE"])[1][:, 0] > 0.5
    tri = hp.accessor(j, binc, pr["indices"])[1].reshape(-1, 3).astype(np.int64)
    keep = ~(hair[tri].any(1) | eye[tri].any(1)) & (B[tri][:, :, 2].mean(1) > zmin)
    # (triangles spread over the whole atlas are wrapped seams, not surface)
    span = (UV[tri].max(1) - UV[tri].min(1)).max(1)
    keep &= span < 0.05
    sel = tri[keep].astype(np.int32)
    img, pil, mime = hp.base_image(j, binc)
    tex = np.asarray(pil.convert("RGB"), np.float32) / 255
    H, W = tex.shape[:2]

    # her surface, texel by texel: rasterised in texture space
    T = torch.tensor(sel, device=dev)
    uvc = torch.tensor(np.stack([UV[:, 0] * 2 - 1, UV[:, 1] * 2 - 1, np.zeros(len(UV)), np.ones(len(UV))], 1),
                       dtype=torch.float32, device=dev)[None].contiguous()
    rast, _ = dr.rasterize(ctx, uvc, T, (H, W))
    cover = (rast[0, ..., 3] > 0)
    pos, _ = dr.interpolate(torch.tensor(B, device=dev)[None], rast, T)
    nrm, _ = dr.interpolate(torch.tensor(NB, device=dev)[None], rast, T)
    del rast
    ys, xs = torch.nonzero(cover, as_tuple=True)
    P = pos[0, ys, xs]
    Nn = torch.nn.functional.normalize(nrm[0, ys, xs], dim=1)
    del pos, nrm
    print(f"tripo_bake: {len(P)} texels of her skin and clothes to look for")

    # the Tripo model in her space
    tj, tb = hp.glb_parts(open(tripo, "rb").read())
    tpr = tj["meshes"][0]["primitives"][0]
    TP = hp.accessor(tj, tb, tpr["attributes"]["POSITION"])[1].astype(np.float64)
    TP = al["scale"] * np.stack([TP[:, 0], -TP[:, 2], TP[:, 1]], 1) @ np.array(al["R"]).T + np.array(al["t"])
    TPt = torch.tensor(TP, dtype=torch.float32, device=dev)
    TT = torch.tensor(hp.accessor(tj, tb, tpr["indices"])[1].reshape(-1, 3).astype(np.int32), device=dev)
    tuv = torch.tensor(hp.accessor(tj, tb, tpr["attributes"]["TEXCOORD_0"])[1] % 1.0, dtype=torch.float32, device=dev)
    _, tpil, _ = hp.base_image(tj, tb)
    ttex = torch.tensor(np.asarray(tpil.convert("RGB")), dtype=torch.float32, device=dev)[None] / 255

    # her own surface (not the hair strands): what hides a spot from a camera
    HB = torch.tensor(B, device=dev)
    HT = torch.tensor(tri[~hair[tri].any(1)].astype(np.int32), device=dev)
    # only round her mouth (elsewhere her own arms, ears or chin would hide skin from
    # some cameras and change what the Tripo texture paints)
    mouth = (P[:, 0] > 0.05) & (P[:, 2] > 0.595) & (P[:, 2] < 0.665) & (P[:, 1].abs() < 0.04)
    best = torch.full((len(P),), -1.0, device=dev)
    col = torch.zeros((len(P), 3), device=dev)
    for cam in camera_ring():
        c = clip(cam, TPt)[None].contiguous()
        r, _ = dr.rasterize(ctx, c, TT, RES)
        z, _ = dr.interpolate(c[..., 3:4].contiguous(), r, TT)
        t, _ = dr.interpolate(tuv[None], r, TT)
        image = dr.texture(ttex, t, filter_mode="linear")[0].flip(0)
        depth = torch.where(r[..., 3:4] > 0, z, torch.full_like(z, 1e9))[0, ..., 0].flip(0)
        cpos, right, up, fwd, f = [torch.tensor(np.asarray(x), dtype=torch.float32, device=dev) if i < 4 else x
                                   for i, x in enumerate(fit.camera(cam))]
        d = P - cpos
        zz = d @ fwd
        x = RES[1] / 2 + f * (d @ right) / zz
        y = RES[0] / 2 - f * (d @ up) / zz
        xi = x.round().long().clamp(0, RES[1] - 1)
        yi = y.round().long().clamp(0, RES[0] - 1)
        facing = -(Nn * torch.nn.functional.normalize(d, dim=1)).sum(1)
        near = (depth[yi, xi] - zz).abs() < torch.where(P[:, 2] < 0.585, BODY_REACH, REACH)  # (her body's scan stands further off)
        hc = clip(cam, HB)[None].contiguous()
        hr, _ = dr.rasterize(ctx, hc, HT, RES)
        hz, _ = dr.interpolate(hc[..., 3:4].contiguous(), hr, HT)
        her = torch.where(hr[..., 3:4] > 0, hz, torch.full_like(hz, 1e9))[0, ..., 0].flip(0)
        seen = (her[yi, xi] > zz - HIDDEN) | ~mouth
        del hr, hz
        better = near & seen & (facing > best) & (facing > 0.15)
        best = torch.where(better, facing, best)
        col[better] = image[yi[better], xi[better]]
        del r, z, t, image, depth
    found = best > 0
    print(f"tripo_bake: {found.float().mean().item() * 100:.0f}% of them find the Tripo surface")

    # into the atlas, feathered: weight by how squarely it was seen, softened in texture space
    out = torch.tensor(tex, device=dev)
    w = torch.zeros((H, W), device=dev)
    w[ys[found], xs[found]] = ((best[found] - 0.15) / 0.35).clamp(0, 1)
    k = 9
    g = torch.ones(1, 1, k, k, device=dev) / (k * k)
    # (averaged over covered texels only: the tiles' gutters must not soften every tile's border)
    cf = cover.float()
    ws = (torch.nn.functional.conv2d((w * cf)[None, None], g, padding=k // 2)[0, 0]
          / torch.nn.functional.conv2d(cf[None, None], g, padding=k // 2)[0, 0].clamp(min=1e-6))
    ws = torch.minimum(ws, w)  # (soft at the edge of what was found, never beyond it)
    new = torch.zeros_like(out)
    new[ys[found], xs[found]] = col[found]
    # the texture's tiles have gutters no triangle covers, yet the filter reads them:
    # the baked colour grows a few texels into what nothing covers
    grown, gw = new * ws[..., None], ws.clone()
    free = ~cover
    for _ in range(20):  # (wide enough for the gutters' mip levels too)
        nb = torch.nn.functional.max_pool2d(gw[None, None], 3, 1, 1)[0, 0]
        c = torch.nn.functional.conv2d((grown * gw[..., None]).permute(2, 0, 1)[None], torch.ones(3, 1, 3, 3, device=dev),
                                       padding=1, groups=3)[0].permute(1, 2, 0)
        n = torch.nn.functional.conv2d(gw[None, None], torch.ones(1, 1, 3, 3, device=dev), padding=1)[0, 0]
        fill = free & (gw == 0) & (n > 0)
        grown[fill] = c[fill] / n[fill][:, None]
        gw[fill] = nb[fill]
    ws = torch.where(free, gw, ws)
    new = torch.where(free[..., None], grown, new)
    if composite:
        sig = 6.0
        kk = int(3 * sig) * 2 + 1
        g1 = torch.exp(-(torch.arange(kk, device=dev) - kk // 2) ** 2 / (2 * sig ** 2))
        g1 = g1 / g1.sum()

        def low(img, m):  # blurred over the texels m only (no bleeding over the tiles' gutters)
            num, den = img * m[..., None], m.clone()
            for ax in (0, 1):
                kern = g1.view(1, 1, -1, 1) if ax == 0 else g1.view(1, 1, 1, -1)
                pad = (0, 0, kk // 2, kk // 2) if ax == 0 else (kk // 2, kk // 2, 0, 0)
                num = torch.nn.functional.conv2d(torch.nn.functional.pad(num.permute(2, 0, 1)[None], pad, mode="replicate"),
                                                 kern.repeat(3, 1, 1, 1), groups=3)[0].permute(1, 2, 0)
                den = torch.nn.functional.conv2d(torch.nn.functional.pad(den[None, None], pad, mode="replicate"), kern)[0, 0]
            return num / den.clamp(min=1e-6)[..., None]
        m = ((ws > 0.05) & cover).float()  # (the gutters hold no picture of her: kept out of both blurs)
        tri_lo = low(new, m)
        pho_lo = low(out, m)
        sel_ = ws > 0.05
        inn = m > 0
        headz = torch.zeros((H, W), device=dev)
        headz[ys, xs] = (P[:, 2] > 0.585).float()
        # her face toned to the photo face's colour, her body to the photo body's: one
        # match over both gave her face a mix with the olive top (pale in game)
        # (statistics first, then each part changed in place: no full-size temporaries)
        parts = []
        for name, part in (("face", headz > 0.5), ("body", headz < 0.5)):
            r = inn & part
            parts.append((name, part, tri_lo[r].mean(0), tri_lo[r].std(0), pho_lo[r].mean(0), pho_lo[r].std(0)))
        for name, part, mt, st, mp, sp in parts:
            py, px = torch.nonzero(part & sel_, as_tuple=True)  # (only where the composite is used)
            tri_lo[py, px] = (tri_lo[py, px] - mt) / st.clamp(min=1e-4) * sp + mp
            del py, px
            print(f"tripo_bake: composite - {name}: Tripo tone {mt.cpu().numpy().round(3)} brought to the photo's {mp.cpu().numpy().round(3)}")
        # (the photo's detail only on covered texels: the gutters hold no picture of her)
        # (and on her head only: below it the photo texture's detail is the old top's
        # strap edges, in other places than the Tripo ones - doubled, ragged straps)
        detail = cover & (headz > 0.5)
        new = torch.where(sel_[..., None], torch.where(detail[..., None], tri_lo + out - pho_lo, new), new)
        # round her eyes (lids, lash line) the photo texture as it is: the Tripo
        # colour there gave pale lids and hardly a lash line
        ev = np.nonzero(eye)[0]
        for side in (1, -1):
            pts = B[ev[(B[ev, 1] * side) > 0]]
            if len(pts) < 10:
                continue
            cen = torch.tensor(pts.mean(0), device=dev)
            rad = float(np.linalg.norm(pts - pts.mean(0), axis=1).max())
            d = (P - cen).norm(dim=1)
            wl = ((rad + 0.009 - d) / 0.004).clamp(0, 1)
            k = wl > 0  # (only the texels round the eye: no full-size temporaries)
            yk, xk, wk = ys[k], xs[k], wl[k][:, None]
            new[yk, xk] = new[yk, xk] * (1 - wk) + out[yk, xk] * wk
            print(f"tripo_bake: lids ({'left' if side > 0 else 'right'}) from the photo, radius {rad * 1000:.1f} mm + 9")
    if composite:  # her body's skin in the photo texture's tan (the Tripo skin is pinker); her top as it is
        body = cover & (headz < 0.5) & (ws > 0.05)
        nb_, ob_ = new[body], out[body]
        skin_t = (nb_[:, 0] > nb_[:, 2] + 0.10) & (nb_[:, 0] > 0.35) & (nb_[:, 1] < nb_[:, 0] * 0.92)
        skin_p = (ob_[:, 0] > ob_[:, 2] + 0.10) & (ob_[:, 0] > 0.35) & (ob_[:, 1] < ob_[:, 0] * 0.92)
        if skin_t.sum() > 1000 and skin_p.sum() > 1000:
            mt_, st_ = nb_[skin_t].mean(0), nb_[skin_t].std(0)
            mp_, sp_ = ob_[skin_p].mean(0), ob_[skin_p].std(0)
            nb_[skin_t] = ((nb_[skin_t] - mt_) / st_.clamp(min=1e-4) * sp_ + mp_).clamp(0, 1)
            new[body] = nb_
            print(f"tripo_bake: body skin {mt_.cpu().numpy().round(3)} -> {mp_.cpu().numpy().round(3)}")
    ws = ws * (1.0 - photo)
    out = out * (1 - ws[..., None]) + new * ws[..., None]
    if composite:
        new = grown = tri_lo = pho_lo = None  # (8192^2 RGB each: room for the top's own raster)
        torch.cuda.empty_cache()
        out = top_in_one_colour(out, ws, ctx, B, UV, tri[~(hair[tri].any(1) | eye[tri].any(1))])
    result = Image.fromarray((out.clamp(0, 1).cpu().numpy() * 255 + 0.5).astype(np.uint8))
    hp.write_glb(dst, j, binc, img, result, mime)
    print(f"tripo_bake: wrote {dst}")


if __name__ == "__main__":
    main()
