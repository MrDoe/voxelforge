"""Bend Sophia's head so its landmarks land where the studio pictures have them.

    python studio_warp.py in.glb out.glb MODEL_MARKS.json [--rounds N]

studio_landmarks.json holds the named landmarks of the three studio target
pictures (pixels, confirmed by Christoph). MODEL_MARKS.json holds the same names
read off renders of the model through the same cameras (sfront with hair,
sleft/sright without). Each model landmark is pinned to the mesh vertex under it
(depth test with nvdiffrast, hair hidden); then a smooth bend of space (Gaussian
bumps 3 cm wide at those vertices, least bending) is solved so that every pinned
vertex, projected through every camera that names it, lands on the picture's
point. Spots far from the face (crown, back of the head, neck, body) hold still.

Needs torch with CUDA and nvdiffrast (~/.venvs/sophia-fit).
"""
import json
import os
import sys

import numpy as np
import torch
import nvdiffrast.torch as dr

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import fit  # noqa: E402
import hair_photo as hp  # noqa: E402  (GLB reading and writing)

FIT = json.load(open(os.path.join(HERE, "fit.json")))
REACH = 0.030
VIEWS = ("sfront", "sleft", "sright")
# picture names -> one landmark of her head ("_l"/"_r": her own left and right)
SIDE = {"sleft": "_l", "sright": "_r"}
SKIP = ("Scheitel", "Haaransatz")  # hair, not head
# the two profile pictures disagree about her lips by 5-7 mm, and pulled against
# the front they twisted her mouth: the lips are the front picture's alone
PROFILE_SKIP = ("Lippenlinie", "Unterlippe", "Glabella", "Nasenwurzel")  # (Glabella, Nasenwurzel: moved, they knit her brows)


def landmark_id(view, name):
    base = name.split(" (")[0].rstrip("*").strip()
    if base.startswith(SKIP):
        return None
    if view == "sfront":
        if base.startswith("Kieferwinkel"):  # MediaPipe guesses it under her hair: the profiles decide
            return None
        if base in ("Glabella", "Nasenwurzel"):  # pulled down from the front they knit her brows
            return None
        for tag, s in ((" R", "_r"), (" L", "_l")):
            if base.endswith(tag):
                return base[:-2] + s
        return base + "@sfront"
    if base.startswith(PROFILE_SKIP):
        return None
    if base == "Iris":  # the eyes: the front picture decides (in profile the lid hides the iris)
        return None
    if base in ("Ohr oben", "Tragus", "Ohrläppchen", "Kieferwinkel"):
        return base + SIDE[view]
    # an outline point is where that one picture's outline is: each view pins its own vertex
    return base + "@" + view


def project(cam, P):
    pos, right, up, fwd, f = [torch.as_tensor(np.asarray(x), dtype=P.dtype, device=P.device) if i < 4 else x
                              for i, x in enumerate(fit.camera(cam))]
    d = P - pos
    z = d @ fwd
    return torch.stack([432 + f * (d @ right) / z, 576 - f * (d @ up) / z], 1)


def main():
    src, dst, marks = sys.argv[1:4]
    rounds = int(sys.argv[sys.argv.index("--rounds") + 1]) if "--rounds" in sys.argv else 600
    target = json.load(open(os.path.join(HERE, "studio_landmarks.json")))
    model = json.load(open(marks))
    j, binc = hp.glb_parts(open(src, "rb").read())
    prim = j["meshes"][0]["primitives"][0]
    po, G = hp.accessor(j, binc, prim["attributes"]["POSITION"])
    B = np.stack([G[:, 0], -G[:, 2], G[:, 1]], 1).astype(np.float64)
    _, HA = hp.accessor(j, binc, prim["attributes"]["_HAIR"])
    hair = HA[:, 0] > 0.1
    _, IDX = hp.accessor(j, binc, prim["indices"])
    tri = IDX.reshape(-1, 3).astype(np.int64)
    skin_tri = tri[~hair[tri].any(1)]

    # pin each named model landmark to the vertex under it
    ctx = dr.RasterizeCudaContext()
    P = torch.tensor(B, dtype=torch.float32, device="cuda")
    T = torch.tensor(skin_tri.astype(np.int32), device="cuda")
    found = {}
    for v in VIEWS:
        c = hp.clip_of(FIT["cameras"][v], P)[None].contiguous()
        rast, _ = dr.rasterize(ctx, c, T, (1152, 864))
        z, _ = dr.interpolate(c[..., 3:4].contiguous(), rast, T)
        depth = torch.where(rast[..., 3:4] > 0, z, torch.full_like(z, 1e9))[0, ..., 0].flip(0).cpu().numpy()
        pos, right, up, fwd, f = fit.camera(FIT["cameras"][v])
        for name, (x, y) in model[v].items():
            lid = landmark_id(v, name)
            if lid is None:
                continue
            xi, yi = int(round(x)), int(round(y))
            dz = depth[max(yi - 4, 0):yi + 5, max(xi - 4, 0):xi + 5]  # (outline points sit on the edge)
            zz = float(dz.min())
            if zz > 1e8:
                print(f"studio_warp: {v} {name}: nothing of her under ({x:.0f},{y:.0f})")
                continue
            ray = fwd + right * ((x - 432) / f) - up * ((y - 576) / f)
            found.setdefault(lid, []).append(pos + ray * zz)
    keys = sorted(found)
    pts = np.array([np.mean(found[k], 0) for k in keys])
    skin = np.where(~hair)[0]
    vid = np.array([skin[np.argmin(((B[skin] - p) ** 2).sum(1))] for p in pts])
    print("studio_warp:", len(keys), "landmarks pinned:", ", ".join(keys))

    # what each camera wants of each landmark
    obs = []  # (landmark index, view, target pixel)
    for v in VIEWS:
        for name, xy in target[v].items():
            lid = landmark_id(v, name)
            if lid in keys:
                obs.append((keys.index(lid), v, xy))
    # still spots: crown, back of the head, neck and below
    still = [(0.0, 0.0, 0.85), (-0.11, 0.0, 0.74), (-0.08, 0.07, 0.70), (-0.08, -0.07, 0.70),
             (-0.05, 0.0, 0.58), (0.0, 0.09, 0.55), (0.0, -0.09, 0.55), (0.06, 0.0, 0.54)]
    C = torch.tensor(np.vstack([pts, still]), dtype=torch.float32, device="cuda")
    Wt = torch.zeros((len(C), 3), device="cuda", requires_grad=True)
    L0 = torch.tensor(B[vid], dtype=torch.float32, device="cuda")
    S0 = torch.tensor(np.array(still), dtype=torch.float32, device="cuda")
    bump = lambda X: torch.exp(-((X[:, None] - C[None]) ** 2).sum(2) / REACH ** 2)
    opt = torch.optim.Adam([Wt], lr=2e-4)
    tgt = {v: (torch.tensor([o[0] for o in obs if o[1] == v], device="cuda"),
               torch.tensor([o[2] for o in obs if o[1] == v], dtype=torch.float32, device="cuda")) for v in VIEWS}
    for it in range(rounds + 1):
        Lm = L0 + bump(L0) @ Wt
        err = []
        for v in VIEWS:
            ids, xy = tgt[v]
            if len(ids):
                err.append(((project(FIT["cameras"][v], Lm[ids]) - xy) ** 2).sum(1))
        e = torch.cat(err)
        hold = ((bump(S0) @ Wt) ** 2).sum() * 4e6       # still spots stay (in px^2 per m^2-ish)
        loss = e.mean() + hold + (Wt ** 2).sum() * 2e3
        opt.zero_grad()
        loss.backward()
        opt.step()
        if it % 150 == 0:
            print(f"studio_warp: round {it}: landmarks off by {e.sqrt().mean().item():.1f} px mean, "
                  f"{e.sqrt().max().item():.1f} px worst; still spots moved {(bump(S0) @ Wt).norm(dim=1).max().item() * 1000:.1f} mm")
    with torch.no_grad():
        Lm = L0 + bump(L0) @ Wt
        for k, lid in enumerate(keys):
            res = [f"{v} {(project(FIT['cameras'][v], Lm[k:k + 1])[0] - torch.tensor(xy, device='cuda')).norm().item():.0f}px"
                   for (i, v, xy) in obs if i == k]
            print(f"studio_warp:   {lid:22s} moved {(Lm[k] - L0[k]).norm().item() * 1000:5.1f} mm, left: {', '.join(res)}")
    # bend every vertex of her head and neck (the body below stays)
    with torch.no_grad():
        d = torch.cat([bump(P[i:i + 65536]) @ Wt for i in range(0, len(P), 65536)]).cpu().numpy().astype(np.float64)
    zz = B[:, 2]
    fall = np.clip((zz - 0.50) / 0.08, 0, 1)
    d *= (fall * fall * (3 - 2 * fall))[:, None]
    B2 = B + d
    G2 = np.stack([B2[:, 0], B2[:, 2], -B2[:, 1]], 1).astype("<f4")
    binc[po:po + G2.nbytes] = G2.tobytes()
    a = j["accessors"][prim["attributes"]["POSITION"]]
    a["min"], a["max"] = G2.min(0).tolist(), G2.max(0).tolist()
    img, pil, mime = hp.base_image(j, binc)
    hp.write_glb(dst, j, binc, img, pil, mime)
    moved = np.linalg.norm(d, axis=1)
    print(f"studio_warp: moved her by up to {moved.max() * 1000:.1f} mm (mean {moved[zz > 0.55].mean() * 1000:.1f} mm over head and neck); wrote {dst}")
    json.dump({"landmarks": keys, "vertices": vid.tolist()}, open(os.path.splitext(dst)[0] + ".pins.json", "w"))


if __name__ == "__main__":
    main()
