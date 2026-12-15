"""Bend Sophia's face onto the surface of a Tripo model of her.

    python tripo_shape.py in.glb out.glb TRIPO_PLAIN.glb

The Tripo model (generated from the studio pictures; meshopt-decoded) is placed
by tripo_align.json (fitted to the studio landmarks, ~3 px). Each skin vertex of
her face is moved along the ray of the camera that sees it most squarely to
where the Tripo surface is on that ray - but only where the Tripo texture shows
skin there (its hair is a painted shell). The moves are smoothed into a field
(3D grid, ~8 mm blur) that carries eyes, mouth and the roots of her hair along,
fading out away from the face.

Needs torch with CUDA and nvdiffrast (~/.venvs/sophia-fit).
"""
import json
import math
import os
import sys

import numpy as np
import torch
import nvdiffrast.torch as dr

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import fit  # noqa: E402
import hair_photo as hp  # noqa: E402

FIT = json.load(open(os.path.join(HERE, "fit.json")))
REACH = 0.012     # farther than this from the Tripo surface: not the same spot, no move
BODY_REACH = 0.050  # neck, shoulders, chest: her scan's yoke stands further from it
CELL, BLUR = 0.004, 2.0   # grid of the field (m) and its blur (cells)


def mesh(path, attrs=("POSITION",)):
    j, b = hp.glb_parts(open(path, "rb").read())
    pr = j["meshes"][0]["primitives"][0]
    out = {k: hp.accessor(j, b, pr["attributes"][k]) for k in attrs if k in pr["attributes"]}
    _, idx = hp.accessor(j, b, pr["indices"])
    return j, b, pr, out, idx.reshape(-1, 3).astype(np.int32)


def cams():
    """Cameras round her face: the fitted front one turned in steps of 30 degrees."""
    base = list(FIT["cameras"]["sfront"])
    for turn in (-90, -60, -30, 0, 30, 60, 90):
        c = list(base)
        c[0] = base[0] + math.radians(turn)
        c[1] = 0.05
        yield c


def main():
    src, dst, tripo = sys.argv[1:4]
    al = json.load(open(os.path.join(HERE, "tripo_align.json")))
    # her
    j, binc, prim, at, tri = mesh(src, ("POSITION", "NORMAL", "_HAIR", "_EYE"))
    po, G = at["POSITION"]
    B = np.stack([G[:, 0], -G[:, 2], G[:, 1]], 1).astype(np.float64)
    N = at["NORMAL"][1]
    NB = np.stack([N[:, 0], -N[:, 2], N[:, 1]], 1).astype(np.float64)
    NB /= np.maximum(np.linalg.norm(NB, axis=1), 1e-9)[:, None]
    hair = at["_HAIR"][1][:, 0] > 0.1
    # how much of each vertex is her arm (its pose differs from the Tripo model's)
    joints = hp.accessor(j, binc, prim["attributes"]["JOINTS_0"])[1].astype(int)
    weights = hp.accessor(j, binc, prim["attributes"]["WEIGHTS_0"])[1].astype(float)
    names = [j["nodes"][n].get("name", "") for n in j["skins"][0]["joints"]]
    armish = np.array([any(k in nm for k in ("upperarm", "forearm", "hand")) for nm in names])
    arm = (weights * armish[joints]).sum(1) / np.maximum(weights.sum(1), 1e-9)
    eye = at["_EYE"][1][:, 0] > 0.5 if "_EYE" in at else np.zeros(len(B), bool)
    # the Tripo model, in her space
    tj, tb, tpr, tat, ttri = mesh(tripo, ("POSITION", "TEXCOORD_0"))
    TP = tat["POSITION"][1].astype(np.float64)
    TP = al["scale"] * np.stack([TP[:, 0], -TP[:, 2], TP[:, 1]], 1) @ np.array(al["R"]).T + np.array(al["t"])
    _, tpil, _ = hp.base_image(tj, tb)
    ttex = torch.tensor(np.asarray(tpil.convert("RGB").resize((2048, 2048))), dtype=torch.float32, device="cuda")[None] / 255
    tuv = torch.tensor(tat["TEXCOORD_0"][1] % 1.0, dtype=torch.float32, device="cuda")

    ctx = dr.RasterizeCudaContext()
    TPt = torch.tensor(TP, dtype=torch.float32, device="cuda")
    TT = torch.tensor(ttri, device="cuda")
    # her face (skin of the front of the head, below the hairline's height) and,
    # with a longer reach, her neck, shoulders and chest (not the arms: other pose)
    face = (~hair) & (~eye) & (B[:, 2] > 0.585) & (B[:, 2] < 0.80) & (B[:, 0] > -0.02)
    body = (~hair) & (~eye) & (B[:, 2] > 0.36) & (B[:, 2] <= 0.585) & (np.abs(B[:, 1]) < 0.21) & (arm < 0.35)
    reach = np.where(body, BODY_REACH, REACH)
    face = face | body
    best = np.full(len(B), -1.0)
    move = np.zeros((len(B), 3))
    for cam in cams():
        c = hp.clip_of(cam, TPt)[None].contiguous()
        rast, _ = dr.rasterize(ctx, c, TT, (1152, 864))
        z, _ = dr.interpolate(c[..., 3:4].contiguous(), rast, TT)
        t, _ = dr.interpolate(tuv[None], rast, TT)
        col = dr.texture(ttex, t, filter_mode="linear")[0].flip(0).cpu().numpy()
        depth = torch.where(rast[..., 3:4] > 0, z, torch.full_like(z, 1e9))[0, ..., 0].flip(0).cpu().numpy()
        pos, right, up, fwd, f = fit.camera(cam)
        d = B - pos
        zz = d @ fwd
        x, y = 432 + f * (d @ right) / zz, 576 - f * (d @ up) / zz
        xi, yi = np.clip(np.round(x).astype(int), 0, 863), np.clip(np.round(y).astype(int), 0, 1151)
        facing = -(NB * (d / np.linalg.norm(d, axis=1)[:, None])).sum(1)
        tz = depth[yi, xi]
        cc = col[yi, xi]
        skin = ((cc[:, 0] > cc[:, 2] + 0.06) & (cc[:, 0] > 0.40)) | (cc[:, 1] >= cc[:, 0] * 0.9)  # skin or her top, not the painted hair
        ok = face & (facing > best) & (tz < 1e8) & skin
        ray = d / zz[:, None]
        to = pos + ray * tz[:, None]
        delta = to - B
        ok &= np.linalg.norm(delta, axis=1) < reach
        best[ok] = facing[ok]
        move[ok] = delta[ok]
    have = best > 0.25
    print(f"tripo_shape: {have.sum()} of {face.sum()} face vertices find the Tripo face; "
          f"move median {np.median(np.linalg.norm(move[have], axis=1)) * 1000:.1f} mm")
    # the field: splat the moves on a grid, blur, read back everywhere
    lo = B[have].min(0) - 0.03
    ijk = np.floor((B[have] - lo) / CELL).astype(int)
    dims = ijk.max(0) + int(0.06 / CELL) + 2
    lin = np.ravel_multi_index(ijk.T, dims)
    s = np.zeros((np.prod(dims), 3))
    n = np.zeros(np.prod(dims))
    np.add.at(s, lin, move[have])
    np.add.at(n, lin, 1.0)
    s, n = torch.tensor(s.reshape(*dims, 3)), torch.tensor(n.reshape(dims))
    k = int(3 * BLUR) * 2 + 1
    g = torch.exp(-(torch.arange(k) - k // 2) ** 2 / (2 * BLUR ** 2)).double()
    g /= g.sum()
    vol = torch.cat([s.permute(3, 0, 1, 2), n[None]])[None]
    for ax in range(3):
        sh = [1, 1, 1]
        sh[ax] = k
        pad = [0] * 6
        pad[2 * (2 - ax)] = pad[2 * (2 - ax) + 1] = k // 2
        vol = torch.nn.functional.conv3d(torch.nn.functional.pad(vol, pad), g.view(1, 1, *sh).repeat(4, 1, 1, 1, 1), groups=4)
    vol = vol[0].numpy()
    field, weight = vol[:3] / np.maximum(vol[3], 1e-9), vol[3]
    q = np.floor((B - lo) / CELL).astype(int)
    inside = (q >= 0).all(1) & (q < dims).all(1)
    d = np.zeros_like(B)
    qi = q[inside]
    w = weight[qi[:, 0], qi[:, 1], qi[:, 2]]
    fade = np.clip(w / 0.5, 0.0, 1.0)  # where few face vertices moved, less
    d[inside] = field[:, qi[:, 0], qi[:, 1], qi[:, 2]].T * fade[:, None]
    B2 = B + d
    G2 = np.stack([B2[:, 0], B2[:, 2], -B2[:, 1]], 1).astype("<f4")
    binc[po:po + G2.nbytes] = G2.tobytes()
    a = j["accessors"][prim["attributes"]["POSITION"]]
    a["min"], a["max"] = G2.min(0).tolist(), G2.max(0).tolist()
    img, pil, mime = hp.base_image(j, binc)
    hp.write_glb(dst, j, binc, img, pil, mime)
    print(f"tripo_shape: moved by up to {np.linalg.norm(d, axis=1).max() * 1000:.1f} mm; wrote {dst}")


if __name__ == "__main__":
    main()
